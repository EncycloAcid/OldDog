// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class Ext4AndSparseTest {

    @Test
    fun sparseImageReadsRawFillAndDontCareChunks() {
        val blockSize = 4096
        val rawData = ByteArray(blockSize) { (it and 0xff).toByte() }
        val tmp = File.createTempFile("sparse_test_", ".img")
        try {
            val out = ByteArrayOutputStream()
            fun putHeader(totalBlks: Int, totalChunks: Int) {
                val bb = ByteBuffer.allocate(28).order(ByteOrder.LITTLE_ENDIAN)
                bb.putInt(0xED26FF3A.toInt()) // magic
                bb.putShort(1)                // major
                bb.putShort(0)                // minor
                bb.putShort(28)               // file_hdr_sz
                bb.putShort(12)               // chunk_hdr_sz
                bb.putInt(blockSize)          // blk_sz
                bb.putInt(totalBlks)
                bb.putInt(totalChunks)
                bb.putInt(0)                  // image_checksum
                out.write(bb.array())
            }
            fun putChunk(type: Int, blks: Int, data: ByteArray = ByteArray(0)) {
                val bb = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
                bb.putShort(type.toShort())
                bb.putShort(0)
                bb.putInt(blks)
                bb.putInt(12 + data.size)
                out.write(bb.array())
                out.write(data)
            }

            // Block 0: RAW, Block 1: FILL 0x11223344, Block 2: DONT_CARE (zeroes)
            putHeader(totalBlks = 3, totalChunks = 3)
            putChunk(0xCAC1, 1, rawData)
            putChunk(0xCAC2, 1, ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(0x11223344).array())
            putChunk(0xCAC3, 1)
            tmp.writeBytes(out.toByteArray())

            SparseFileBlockSource.openAuto(tmp).use { src ->
                assertEquals(3L * blockSize, src.size)
                val b0 = ByteArray(blockSize)
                src.readAt(0, b0)
                assertArrayEquals(rawData, b0)

                val b1 = ByteArray(8)
                src.readAt(blockSize.toLong(), b1)
                assertEquals(0x44.toByte(), b1[0])
                assertEquals(0x33.toByte(), b1[1])
                assertEquals(0x22.toByte(), b1[2])
                assertEquals(0x11.toByte(), b1[3])

                val b2 = ByteArray(16) { 0x7f }
                src.readAt(2L * blockSize, b2)
                assertTrue(b2.all { it == 0.toByte() })
            }
        } finally {
            tmp.delete()
        }
    }

    @Test
    fun ext4ExtractorExtractsRealExt4ImageWhenMke2fsAvailable() {
        val mke2fs = File("/sbin/mke2fs").takeIf { it.canExecute() }
            ?: File("/usr/sbin/mke2fs").takeIf { it.canExecute() }
            ?: return

        val srcDir = Files.createTempDirectory("ext4_src_").toFile()
        val outDir = Files.createTempDirectory("ext4_out_").toFile()
        val imgFile = File.createTempFile("ext4_test_", ".img")
        try {
            File(srcDir, "system/bin").mkdirs()
            File(srcDir, "system/build.prop").writeText("ro.build.version.release=10\n")
            val bin = File(srcDir, "system/bin/hello").apply {
                writeText("#!/system/bin/sh\necho hi\n")
                setExecutable(true, false)
            }
            Files.createSymbolicLink(
                File(srcDir, "system/bin/linker64").toPath(),
                java.nio.file.Paths.get("/apex/com.android.runtime/bin/linker64"),
            )

            // Create a 2 MiB ext4 image populated from srcDir
            val proc = ProcessBuilder(
                mke2fs.absolutePath, "-t", "ext4", "-d", srcDir.absolutePath, "-F", imgFile.absolutePath, "2M",
            ).redirectErrorStream(true).start()
            assertEquals(0, proc.waitFor())

            SparseFileBlockSource.openAuto(imgFile).use { bs ->
                Ext4Extractor(bs).extractAll(outDir)
            }

            assertEquals("ro.build.version.release=10\n", File(outDir, "system/build.prop").readText())
            assertEquals(bin.readText(), File(outDir, "system/bin/hello").readText())
            assertTrue(File(outDir, "system/bin/hello").canExecute())
            val linkTarget = Files.readSymbolicLink(File(outDir, "system/bin/linker64").toPath()).toString()
            assertEquals("/apex/com.android.runtime/bin/linker64", linkTarget)
        } finally {
            srcDir.deleteRecursively()
            outDir.deleteRecursively()
            imgFile.delete()
        }
    }

    @Test
    fun apexManifestPbNameParsingAndApexFilenameCanonicalization() {
        // Protobuf: field 2 (version=1, varint) followed by field 1 (name="com.android.runtime", string)
        val nameBytes = "com.android.runtime".toByteArray(Charsets.UTF_8)
        val pb = ByteArrayOutputStream().apply {
            write(0x10); write(0x01) // field 2, varint 1
            write(0x0a); write(nameBytes.size); write(nameBytes) // field 1, string
        }.toByteArray()
        assertEquals("com.android.runtime", RomUnpacker.parseApexManifestPbName(pb))
        assertEquals("com.android.art", RomUnpacker.canonicalApexNameFromFilename("com.android.art.release.apex"))
        assertEquals("com.android.runtime", RomUnpacker.canonicalApexNameFromFilename("com.android.runtime_compressed.capex"))
    }
}
