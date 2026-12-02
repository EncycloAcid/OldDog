// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets

/**
 * Pure-Kotlin ext2/ext3/ext4 filesystem extractor.
 *
 * Extracts an Android GSI system.img (or APEX apex_payload.img) directly to a
 * container rootfs directory on an unrooted phone without needing debugfs or
 * kernel loop mounts. Supports extent trees (EXT4_EXTENTS_FL), classic block
 * pointers, 32-bit and 64-bit block group descriptors, directories, regular
 * files (preserving executable bits), and inline + block-backed symlinks.
 */
class Ext4Extractor(
    private val src: BlockSource,
    private val createSymlink: (target: String, linkPath: File) -> Unit = ::defaultCreateSymlink,
) {
    private val blockSize: Int
    private val inodesPerGroup: Long
    private val inodeSize: Int
    private val descSize: Int
    private val is64Bit: Boolean
    private val gdtOffset: Long
    private val ioBuf = ByteArray(65536)

    init {
        val sb = ByteArray(1024)
        src.readAt(1024L, sb)
        val bb = ByteBuffer.wrap(sb).order(ByteOrder.LITTLE_ENDIAN)
        val magic = bb.getShort(0x38).toInt() and 0xffff
        require(magic == EXT4_SUPER_MAGIC) { "Not an ext4 filesystem (magic=0x${magic.toString(16)})" }

        val logBlockSize = bb.getInt(0x18)
        blockSize = 1024 shl logBlockSize
        inodesPerGroup = bb.getInt(0x28).toLong() and 0xffffffffL
        val revLevel = bb.getInt(0x4c)
        inodeSize = if (revLevel >= 1) (bb.getShort(0x58).toInt() and 0xffff) else 128
        val featureIncompat = bb.getInt(0x60)
        is64Bit = (featureIncompat and INCOMPAT_64BIT) != 0
        val rawDescSize = bb.getShort(0xfe).toInt() and 0xffff
        descSize = if (is64Bit && rawDescSize >= 64) rawDescSize else 32
        gdtOffset = if (blockSize == 1024) 2048L else blockSize.toLong()
    }

    /** Extracts the entire filesystem rooted at inode 2 into [outDir]. */
    fun extractAll(outDir: File, onFile: (extractedCount: Int) -> Unit = {}) {
        outDir.mkdirs()
        var count = 0
        fun walk(inodeNum: Int, dir: File) {
            val inode = readInode(inodeNum)
            if ((inode.mode and S_IFMT) != S_IFDIR) return
            val dirBytes = readFileBytes(inode)
            var off = 0
            while (off + 8 <= dirBytes.size) {
                val bb = ByteBuffer.wrap(dirBytes, off, dirBytes.size - off).order(ByteOrder.LITTLE_ENDIAN)
                val childIno = bb.int
                val recLen = bb.short.toInt() and 0xffff
                val nameLen = bb.get().toInt() and 0xff
                val fileType = bb.get().toInt() and 0xff
                if (recLen < 8 || off + recLen > dirBytes.size) break
                if (childIno != 0 && nameLen > 0 && off + 8 + nameLen <= dirBytes.size) {
                    val name = String(dirBytes, off + 8, nameLen, StandardCharsets.UTF_8)
                    if (name != "." && name != ".." && name != "lost+found") {
                        val target = File(dir, name)
                        val child = readInode(childIno)
                        val kind = if (fileType != 0) fileType else modeToFileType(child.mode)
                        when (kind) {
                            FT_DIR -> {
                                target.mkdirs()
                                walk(childIno, target)
                            }
                            FT_REG_FILE -> {
                                extractRegularFile(child, target)
                                if ((child.mode and 0x49) != 0) target.setExecutable(true, false)
                                count++
                                if (count % 64 == 0) onFile(count)
                            }
                            FT_SYMLINK -> {
                                val linkTarget = readSymlinkTarget(child)
                                target.delete()
                                createSymlink(linkTarget, target)
                                count++
                                if (count % 64 == 0) onFile(count)
                            }
                        }
                    }
                }
                off += recLen
            }
        }
        walk(ROOT_INODE, outDir)
        onFile(count)
    }

    private data class Inode(
        val mode: Int,
        val size: Long,
        val flags: Int,
        val iBlock: ByteArray,
    )

    private fun readInode(ino: Int): Inode {
        val idx = (ino.toLong() and 0xffffffffL) - 1L
        val group = idx / inodesPerGroup
        val indexInGroup = idx % inodesPerGroup
        val gdesc = ByteArray(descSize)
        src.readAt(gdtOffset + group * descSize, gdesc)
        val gdb = ByteBuffer.wrap(gdesc).order(ByteOrder.LITTLE_ENDIAN)
        val itableLo = gdb.getInt(8).toLong() and 0xffffffffL
        val itableHi = if (is64Bit && descSize >= 64) (gdb.getInt(40).toLong() and 0xffffffffL) else 0L
        val itableBlock = (itableHi shl 32) or itableLo

        val raw = ByteArray(inodeSize.coerceAtLeast(128))
        src.readAt(itableBlock * blockSize + indexInGroup * inodeSize, raw)
        val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
        val mode = bb.getShort(0x00).toInt() and 0xffff
        val sizeLo = bb.getInt(0x04).toLong() and 0xffffffffL
        val sizeHi = if ((mode and S_IFMT) == S_IFREG) (bb.getInt(0x6c).toLong() and 0xffffffffL) else 0L
        val flags = bb.getInt(0x20)
        val iBlock = raw.copyOfRange(0x28, 0x28 + 60)
        return Inode(mode, (sizeHi shl 32) or sizeLo, flags, iBlock)
    }

    private fun readSymlinkTarget(inode: Inode): String {
        val len = inode.size.toInt().coerceAtMost(4096)
        // Fast inline symlink stored directly in i_block[0..59] when <= 60 bytes and no blocks/extents.
        if (len <= 60 && (inode.flags and EXT4_EXTENTS_FL) == 0) {
            return String(inode.iBlock, 0, len, StandardCharsets.UTF_8)
        }
        val bytes = readFileBytes(inode)
        return String(bytes, 0, len.coerceAtMost(bytes.size), StandardCharsets.UTF_8)
    }

    private fun readFileBytes(inode: Inode): ByteArray {
        val out = ByteArray(inode.size.toInt())
        var pos = 0
        forEachDataExtent(inode) { physBlock, byteLen, zeroed ->
            val take = minOf(byteLen, out.size - pos)
            if (take <= 0) return@forEachDataExtent
            if (zeroed) {
                out.fill(0, pos, pos + take)
            } else {
                src.readAt(physBlock * blockSize, out, pos, take)
            }
            pos += take
        }
        return out
    }

    private fun extractRegularFile(inode: Inode, outFile: File) {
        outFile.parentFile?.mkdirs()
        FileOutputStream(outFile).use { fos ->
            var remaining = inode.size
            forEachDataExtent(inode) { physBlock, byteLen, zeroed ->
                var rem = minOf(byteLen.toLong(), remaining)
                var diskOff = physBlock * blockSize
                while (rem > 0) {
                    val chunk = minOf(rem, ioBuf.size.toLong()).toInt()
                    if (zeroed) {
                        ioBuf.fill(0, 0, chunk)
                    } else {
                        src.readAt(diskOff, ioBuf, 0, chunk)
                    }
                    fos.write(ioBuf, 0, chunk)
                    diskOff += chunk
                    rem -= chunk
                    remaining -= chunk
                }
            }
            // Pad sparse trailing hole if file size exceeds last extent.
            while (remaining > 0) {
                val chunk = minOf(remaining, ioBuf.size.toLong()).toInt()
                ioBuf.fill(0, 0, chunk)
                fos.write(ioBuf, 0, chunk)
                remaining -= chunk
            }
        }
    }

    private fun forEachDataExtent(
        inode: Inode,
        visitor: (physBlock: Long, byteLen: Int, zeroed: Boolean) -> Unit,
    ) {
        if ((inode.flags and EXT4_EXTENTS_FL) != 0) {
            var expectedLogical = 0L
            fun emitRun(logicalStart: Long, physStart: Long, blockCount: Int, zeroed: Boolean) {
                if (logicalStart > expectedLogical) {
                    val holeBlocks = logicalStart - expectedLogical
                    var remBytes = holeBlocks * blockSize
                    while (remBytes > 0) {
                        val step = minOf(remBytes, Int.MAX_VALUE.toLong()).toInt()
                        visitor(0L, step, true)
                        remBytes -= step
                    }
                }
                visitor(physStart, blockCount * blockSize, zeroed)
                expectedLogical = logicalStart + blockCount
            }

            fun walkExtentNode(nodeBytes: ByteArray) {
                val bb = ByteBuffer.wrap(nodeBytes).order(ByteOrder.LITTLE_ENDIAN)
                val magic = bb.getShort(0).toInt() and 0xffff
                if (magic != EXT4_EXT_MAGIC) return
                val entries = bb.getShort(2).toInt() and 0xffff
                val depth = bb.getShort(6).toInt() and 0xffff
                for (i in 0 until entries) {
                    val off = 12 + i * 12
                    if (off + 12 > nodeBytes.size) break
                    if (depth == 0) {
                        val eeBlock = bb.getInt(off).toLong() and 0xffffffffL
                        val rawLen = bb.getShort(off + 4).toInt() and 0xffff
                        val zeroed = rawLen > 32768
                        val len = if (zeroed) rawLen - 32768 else rawLen
                        val startHi = bb.getShort(off + 6).toLong() and 0xffffL
                        val startLo = bb.getInt(off + 8).toLong() and 0xffffffffL
                        val phys = (startHi shl 32) or startLo
                        if (len > 0) emitRun(eeBlock, phys, len, zeroed)
                    } else {
                        val leafLo = bb.getInt(off + 4).toLong() and 0xffffffffL
                        val leafHi = bb.getShort(off + 8).toLong() and 0xffffL
                        val childBlock = (leafHi shl 32) or leafLo
                        val childBuf = ByteArray(blockSize)
                        src.readAt(childBlock * blockSize, childBuf)
                        walkExtentNode(childBuf)
                    }
                }
            }
            walkExtentNode(inode.iBlock)
        } else {
            // Classic ext2/ext3 direct + single indirect block pointers.
            val bb = ByteBuffer.wrap(inode.iBlock).order(ByteOrder.LITTLE_ENDIAN)
            val totalBlocks = (inode.size + blockSize - 1) / blockSize
            var done = 0L
            for (i in 0 until 12) {
                if (done >= totalBlocks) return
                val blk = bb.getInt(i * 4).toLong() and 0xffffffffL
                visitor(blk, blockSize, blk == 0L)
                done++
            }
            if (done < totalBlocks) {
                val indBlk = bb.getInt(12 * 4).toLong() and 0xffffffffL
                if (indBlk != 0L) {
                    val indBuf = ByteArray(blockSize)
                    src.readAt(indBlk * blockSize, indBuf)
                    val ib = ByteBuffer.wrap(indBuf).order(ByteOrder.LITTLE_ENDIAN)
                    val ptrs = blockSize / 4
                    for (i in 0 until ptrs) {
                        if (done >= totalBlocks) return
                        val blk = ib.getInt(i * 4).toLong() and 0xffffffffL
                        visitor(blk, blockSize, blk == 0L)
                        done++
                    }
                }
            }
        }
    }

    private fun modeToFileType(mode: Int): Int = when (mode and S_IFMT) {
        S_IFREG -> FT_REG_FILE
        S_IFDIR -> FT_DIR
        S_IFLNK -> FT_SYMLINK
        else -> 0
    }

    companion object {
        private const val EXT4_SUPER_MAGIC = 0xEF53
        private const val EXT4_EXT_MAGIC = 0xF30A
        private const val EXT4_EXTENTS_FL = 0x80000
        private const val INCOMPAT_64BIT = 0x80
        private const val ROOT_INODE = 2

        private const val S_IFMT = 0xF000
        private const val S_IFREG = 0x8000
        private const val S_IFDIR = 0x4000
        private const val S_IFLNK = 0xA000

        private const val FT_REG_FILE = 1
        private const val FT_DIR = 2
        private const val FT_SYMLINK = 7

        private fun defaultCreateSymlink(target: String, linkPath: File) {
            linkPath.parentFile?.mkdirs()
            try {
                android.system.Os.symlink(target, linkPath.absolutePath)
            } catch (_: Throwable) {
                // Fallback for JVM unit tests (java.nio.file)
                java.nio.file.Files.createSymbolicLink(linkPath.toPath(), java.nio.file.Paths.get(target))
            }
        }
    }
}
