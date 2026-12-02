// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class RepackagerTest {

    @Test
    fun axmlPatcherBumpsTargetSdkVersionInPlace() {
        // Minimal valid AXML: ResXMLTree header + ResourceMap + StartElement with targetSdkVersion=19
        val resMapSz = 8 + 4
        val startElemHdrSz = 16
        val attrExtSz = 20
        val attrSz = 20
        val startElemSz = startElemHdrSz + attrExtSz + attrSz
        val totalSz = 8 + resMapSz + startElemSz

        val buf = ByteBuffer.allocate(totalSz).order(ByteOrder.LITTLE_ENDIAN)
        buf.putShort(0x0003); buf.putShort(8); buf.putInt(totalSz)
        buf.putShort(0x0180); buf.putShort(8); buf.putInt(resMapSz)
        buf.putInt(0x01010270)
        buf.putShort(0x0102); buf.putShort(startElemHdrSz.toShort()); buf.putInt(startElemSz)
        buf.putInt(1); buf.putInt(-1)
        buf.putInt(-1); buf.putInt(0)
        buf.putShort(20); buf.putShort(20); buf.putShort(1)
        buf.putShort(0); buf.putShort(0); buf.putShort(0)
        buf.putInt(-1); buf.putInt(0); buf.putInt(-1)
        buf.putShort(8); buf.put(0); buf.put(0x10)
        buf.putInt(19)

        val res = AxmlPatcher.patch(buf.array(), minTargetSdk = 28)
        assertEquals(19, res.oldTargetSdk)
        assertEquals(28, res.newTargetSdk)
        assertEquals(1, res.changes.size)

        val patched = ByteBuffer.wrap(res.bytes).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(28, patched.getInt(totalSz - 4))
    }

    @Test
    fun axmlPatcherInsertsMissingTargetSdkVersionIntoUsesSdk() {
        // Build a minimal AXML with <uses-sdk android:minSdkVersion="8"/> (no targetSdkVersion)
        val strings = listOf("minSdkVersion", "http://schemas.android.com/apk/res/android", "uses-sdk")
        val strData = ByteArrayOutputStream()
        val offsets = IntArray(strings.size)
        for ((i, s) in strings.withIndex()) {
            offsets[i] = strData.size()
            val utf8 = s.toByteArray(StandardCharsets.UTF_8)
            strData.write(s.length)
            strData.write(utf8.size)
            strData.write(utf8)
            strData.write(0)
        }
        while (strData.size() % 4 != 0) strData.write(0)
        val spRaw = strData.toByteArray()
        val spSz = 28 + strings.size * 4 + spRaw.size
        val sp = ByteBuffer.allocate(spSz).order(ByteOrder.LITTLE_ENDIAN).apply {
            putShort(0x0001); putShort(28); putInt(spSz)
            putInt(strings.size); putInt(0); putInt(1 shl 8) // UTF8_FLAG
            putInt(28 + strings.size * 4); putInt(0)
            for (o in offsets) putInt(o)
            put(spRaw)
        }.array()

        val rm = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN).apply {
            putShort(0x0180); putShort(8); putInt(12)
            putInt(0x0101020c) // minSdkVersion
        }.array()

        val elem = ByteBuffer.allocate(16 + 20 + 20).order(ByteOrder.LITTLE_ENDIAN).apply {
            putShort(0x0102); putShort(16); putInt(56)
            putInt(2); putInt(-1)
            putInt(-1); putInt(2) // name = "uses-sdk" (index 2)
            putShort(20); putShort(20); putShort(1)
            putShort(0); putShort(0); putShort(0)
            putInt(1); putInt(0); putInt(-1) // ns=android(1), name=minSdkVersion(0)
            putShort(8); put(0); put(0x10); putInt(8)
        }.array()

        val total = 8 + sp.size + rm.size + elem.size
        val axml = ByteBuffer.allocate(total).order(ByteOrder.LITTLE_ENDIAN).apply {
            putShort(0x0003); putShort(8); putInt(total)
            put(sp); put(rm); put(elem)
        }.array()

        val res = AxmlPatcher.patch(axml, minTargetSdk = 28)
        assertEquals(28, res.newTargetSdk)
        assertTrue(res.changes.any { it.contains("Inserted missing android:targetSdkVersion=28") })

        // Re-running patch() on the output should now find targetSdkVersion == 28 in place!
        val res2 = AxmlPatcher.patch(res.bytes, minTargetSdk = 28)
        assertEquals(28, res2.oldTargetSdk)
        assertEquals(28, res2.newTargetSdk)
    }

    @Test
    fun apkSignerProducesValidX509CertAndSigningBlock() {
        val tmpDir = File.createTempFile("olddog_sign_", "").apply { delete(); mkdirs() }
        val inApk = File(tmpDir, "in.apk")
        val outApk = File(tmpDir, "out.apk")
        try {
            ZipOutputStream(FileOutputStream(inApk)).use { zos ->
                zos.putNextEntry(ZipEntry("AndroidManifest.xml"))
                zos.write("manifest".toByteArray())
                zos.closeEntry()
                zos.putNextEntry(ZipEntry("resources.arsc"))
                zos.write(ByteArray(123) { 0x42 })
                zos.closeEntry()
                val soData = ByteArray(512) { 0x7f }
                val soEntry = ZipEntry("lib/arm64-v8a/libtest.so").apply {
                    method = ZipEntry.STORED
                    size = soData.size.toLong()
                    compressedSize = soData.size.toLong()
                    crc = CRC32().apply { update(soData) }.value
                }
                zos.putNextEntry(soEntry)
                zos.write(soData)
                zos.closeEntry()
            }
            val keyDir = File(tmpDir, "keys")
            ApkRepackager.repackageFile(inApk, outApk, keyDir)

            // Verify generated X.509 certificate is valid today (RFC 5280 UTCTime/GeneralizedTime).
            val id = ApkSigner.loadOrCreateIdentity(keyDir)
            val cert = CertificateFactory.getInstance("X.509")
                .generateCertificate(ByteArrayInputStream(id.certDer)) as X509Certificate
            cert.checkValidity()

            val bytes = outApk.readBytes()
            val magic = "APK Sig Block 42".toByteArray(Charsets.US_ASCII)
            val found = (0..bytes.size - magic.size).any { i ->
                magic.indices.all { j -> bytes[i + j] == magic[j] }
            }
            assertTrue("APK Signing Block v2 magic must be present", found)

            // Verify resources.arsc is 4-byte aligned and libtest.so is 16384-byte aligned via ZIP Central Directory.
            val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            var eocd = bytes.size - 22
            while (eocd >= 0 && bb.getInt(eocd) != 0x06054b50) eocd--
            assertTrue("EOCD must exist", eocd >= 0)
            var cdPos = bb.getInt(eocd + 16)
            val cdEnd = cdPos + bb.getInt(eocd + 12)
            var checkedArsc = false
            var checkedSo = false
            while (cdPos + 46 <= cdEnd && bb.getInt(cdPos) == 0x02014b50) {
                val method = bb.getShort(cdPos + 10).toInt() and 0xffff
                val nameLen = bb.getShort(cdPos + 28).toInt() and 0xffff
                val extraLen = bb.getShort(cdPos + 30).toInt() and 0xffff
                val commentLen = bb.getShort(cdPos + 32).toInt() and 0xffff
                val lfhOff = bb.getInt(cdPos + 42)
                val name = String(bytes, cdPos + 46, nameLen, StandardCharsets.UTF_8)
                val lfhNameLen = bb.getShort(lfhOff + 26).toInt() and 0xffff
                val lfhExtraLen = bb.getShort(lfhOff + 28).toInt() and 0xffff
                val dataOff = lfhOff + 30 + lfhNameLen + lfhExtraLen
                if (name == "resources.arsc") {
                    assertEquals(ZipEntry.STORED, method)
                    assertEquals("resources.arsc must be 4-byte aligned", 0, dataOff % 4)
                    checkedArsc = true
                }
                if (name == "lib/arm64-v8a/libtest.so") {
                    assertEquals(ZipEntry.STORED, method)
                    assertEquals("uncompressed .so must be 16KiB aligned", 0, dataOff % 16384)
                    checkedSo = true
                }
                cdPos += 46 + nameLen + extraLen + commentLen
            }
            assertTrue("resources.arsc must be verified", checkedArsc)
            assertTrue("lib/arm64-v8a/libtest.so must be verified", checkedSo)
        } finally {
            tmpDir.deleteRecursively()
        }
    }
}
