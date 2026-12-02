// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.Closeable
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Random-access byte source over either a raw image or an Android sparse image. */
interface BlockSource : Closeable {
    val size: Long
    fun readAt(offset: Long, dst: ByteArray, dstOff: Int = 0, len: Int = dst.size - dstOff)
}

/** Direct random-access reader for an uncompressed raw ext4 image. */
class RawFileBlockSource(file: File) : BlockSource {
    private val raf = RandomAccessFile(file, "r")
    override val size: Long = raf.length()

    override fun readAt(offset: Long, dst: ByteArray, dstOff: Int, len: Int) {
        if (len <= 0) return
        raf.seek(offset)
        var got = 0
        while (got < len) {
            val n = raf.read(dst, dstOff + got, len - got)
            if (n < 0) {
                dst.fill(0, dstOff + got, dstOff + len)
                break
            }
            got += n
        }
    }

    override fun close() = raf.close()
}

/**
 * Random-access reader for Android sparse images (magic 0xED26FF3A).
 * Indexes chunk headers once on open so Ext4Extractor can seek arbitrarily
 * without first expanding a multi-gigabyte image to disk.
 */
class SparseFileBlockSource private constructor(
    private val raf: RandomAccessFile,
    override val size: Long,
    private val chunks: List<Chunk>,
) : BlockSource {

    private data class Chunk(
        val outStart: Long,
        val outEnd: Long,
        val type: Int,
        val fileOffset: Long,
        val fillValue: Int,
    )

    override fun readAt(offset: Long, dst: ByteArray, dstOff: Int, len: Int) {
        var cur = offset
        var pos = dstOff
        var rem = len
        while (rem > 0) {
            val c = findChunk(cur)
            if (c == null) {
                dst.fill(0, pos, pos + rem)
                break
            }
            val take = minOf(rem.toLong(), c.outEnd - cur).toInt()
            when (c.type) {
                CHUNK_RAW -> {
                    raf.seek(c.fileOffset + (cur - c.outStart))
                    raf.readFully(dst, pos, take)
                }
                CHUNK_FILL -> {
                    val b0 = (c.fillValue and 0xff).toByte()
                    val b1 = ((c.fillValue ushr 8) and 0xff).toByte()
                    val b2 = ((c.fillValue ushr 16) and 0xff).toByte()
                    val b3 = ((c.fillValue ushr 24) and 0xff).toByte()
                    val startMod = ((cur - c.outStart) and 3L).toInt()
                    for (i in 0 until take) {
                        dst[pos + i] = when ((startMod + i) and 3) {
                            0 -> b0
                            1 -> b1
                            2 -> b2
                            else -> b3
                        }
                    }
                }
                else -> dst.fill(0, pos, pos + take)
            }
            cur += take
            pos += take
            rem -= take
        }
    }

    private fun findChunk(offset: Long): Chunk? {
        var lo = 0
        var hi = chunks.size - 1
        while (lo <= hi) {
            val mid = (lo + hi) ushr 1
            val c = chunks[mid]
            when {
                offset < c.outStart -> hi = mid - 1
                offset >= c.outEnd -> lo = mid + 1
                else -> return c
            }
        }
        return null
    }

    override fun close() = raf.close()

    companion object {
        private const val SPARSE_MAGIC = 0xED26FF3A.toInt()
        private const val CHUNK_RAW = 0xCAC1
        private const val CHUNK_FILL = 0xCAC2
        private const val CHUNK_DONT_CARE = 0xCAC3
        private const val CHUNK_CRC32 = 0xCAC4

        /** Opens [file] as a sparse image if it has the sparse magic, otherwise as a raw image. */
        fun openAuto(file: File): BlockSource {
            val raf = RandomAccessFile(file, "r")
            if (raf.length() < 28) {
                raf.close()
                return RawFileBlockSource(file)
            }
            val hdrBytes = ByteArray(28)
            raf.readFully(hdrBytes)
            val bb = ByteBuffer.wrap(hdrBytes).order(ByteOrder.LITTLE_ENDIAN)
            val magic = bb.int
            if (magic != SPARSE_MAGIC) {
                raf.close()
                return RawFileBlockSource(file)
            }
            val major = bb.short.toInt() and 0xffff
            bb.short // minor
            val fileHdrSz = bb.short.toInt() and 0xffff
            val chunkHdrSz = bb.short.toInt() and 0xffff
            val blkSz = bb.int.toLong() and 0xffffffffL
            val totalBlks = bb.int.toLong() and 0xffffffffL
            val totalChunks = bb.int.toLong() and 0xffffffffL
            require(major == 1 && blkSz > 0 && chunkHdrSz >= 12) { "Unsupported sparse image header" }

            val chunks = ArrayList<Chunk>(totalChunks.toInt().coerceAtMost(65536))
            var filePos = fileHdrSz.toLong()
            var outPos = 0L
            val chBuf = ByteArray(chunkHdrSz)
            for (i in 0 until totalChunks) {
                raf.seek(filePos)
                raf.readFully(chBuf)
                val cb = ByteBuffer.wrap(chBuf).order(ByteOrder.LITTLE_ENDIAN)
                val type = cb.short.toInt() and 0xffff
                cb.short // reserved
                val chunkBlks = cb.int.toLong() and 0xffffffffL
                val totalSz = cb.int.toLong() and 0xffffffffL
                val dataOff = filePos + chunkHdrSz
                val outLen = chunkBlks * blkSz
                val fill = if (type == CHUNK_FILL) {
                    raf.seek(dataOff)
                    val fb = ByteArray(4)
                    raf.readFully(fb)
                    ByteBuffer.wrap(fb).order(ByteOrder.LITTLE_ENDIAN).int
                } else 0
                if (outLen > 0 && type != CHUNK_CRC32) {
                    chunks.add(Chunk(outPos, outPos + outLen, type, dataOff, fill))
                    outPos += outLen
                }
                filePos += totalSz
            }
            return SparseFileBlockSource(raf, totalBlks * blkSz, chunks)
        }
    }
}
