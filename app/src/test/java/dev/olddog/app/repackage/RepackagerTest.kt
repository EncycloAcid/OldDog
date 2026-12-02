// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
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
        // Root RES_XML_TYPE
        buf.putShort(0x0003); buf.putShort(8); buf.putInt(totalSz)
        // Resource map: index 0 -> android:targetSdkVersion (0x01010270)
        buf.putShort(0x0180); buf.putShort(8); buf.putInt(resMapSz)
        buf.putInt(0x01010270)
        // RES_XML_START_ELEMENT_TYPE
        buf.putShort(0x0102); buf.putShort(startElemHdrSz.toShort()); buf.putInt(startElemSz)
        buf.putInt(1); buf.putInt(-1) // lineNumber, comment
        // ResXMLTree_attrExt
        buf.putInt(-1); buf.putInt(0) // ns, name
        buf.putShort(20); buf.putShort(20); buf.putShort(1) // attrStart, attrSize, attrCount
        buf.putShort(0); buf.putShort(0); buf.putShort(0) // idIndex, classIndex, styleIndex
        // Attribute 0: targetSdkVersion = 19 (TYPE_INT_DEC = 0x10)
        buf.putInt(-1); buf.putInt(0); buf.putInt(-1) // ns, nameIdx=0, rawValue
        buf.putShort(8); buf.put(0); buf.put(0x10) // Res_value size=8, res0=0, dataType=TYPE_INT_DEC
        buf.putInt(19) // data = 19

        val res = AxmlPatcher.patch(buf.array(), minTargetSdk = 28)
        assertEquals(19, res.oldTargetSdk)
        assertEquals(28, res.newTargetSdk)
        assertEquals(1, res.changes.size)

        val patched = ByteBuffer.wrap(res.bytes).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(28, patched.getInt(totalSz - 4))
    }

    @Test
    fun apkSignerWritesValidApkSigningBlockV2() {
        val tmpDir = File.createTempFile("olddog_sign_", "").apply { delete(); mkdirs() }
        val apk = File(tmpDir, "test.apk")
        try {
            ZipOutputStream(FileOutputStream(apk)).use { zos ->
                zos.putNextEntry(ZipEntry("AndroidManifest.xml"))
                zos.write("manifest".toByteArray())
                zos.closeEntry()
                zos.putNextEntry(ZipEntry("classes.dex"))
                zos.write("dexdata".toByteArray())
                zos.closeEntry()
            }
            val id = ApkSigner.loadOrCreateIdentity(File(tmpDir, "keys"))
            ApkSigner.signV2(apk, id)

            val bytes = apk.readBytes()
            val magic = "APK Sig Block 42".toByteArray(Charsets.US_ASCII)
            val found = (0..bytes.size - magic.size).any { i ->
                magic.indices.all { j -> bytes[i + j] == magic[j] }
            }
            assertTrue("APK Signing Block v2 magic must be present", found)
        } finally {
            tmpDir.deleteRecursively()
        }
    }
}
