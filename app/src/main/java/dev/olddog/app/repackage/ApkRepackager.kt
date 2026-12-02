// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import android.content.Context
import android.content.Intent
import android.net.Uri
import androidx.core.content.FileProvider
import java.io.File
import java.io.FileOutputStream
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

data class RepackageResult(
    val outputApk: File,
    val changes: List<String>,
)

/**
 * Repackages a legacy APK so it can be installed directly on modern 64-bit
 * Android phones outside the container:
 *  1. Patches binary AndroidManifest.xml (bumps targetSdkVersion >= 28 to
 *     bypass Android 14+ install blocks; enables extractNativeLibs).
 *  2. Strips legacy META-INF signatures and preserves uncompressed alignment
 *     for resources.arsc and .so libraries.
 *  3. Signs the APK with APK Signature Scheme v2 using OldDog's local key.
 *  4. Builds an ACTION_VIEW FileProvider intent for Android's Package Installer.
 */
object ApkRepackager {
    suspend fun repackage(
        context: Context,
        sourceUri: Uri,
        suggestedName: String,
    ): RepackageResult = withContext(Dispatchers.IO) {
        val workDir = File(context.cacheDir, "patched").apply { mkdirs() }
        val inFile = File(workDir, "input.apk")
        context.contentResolver.openInputStream(sourceUri).use { input ->
            requireNotNull(input) { "Couldn't read source APK" }
            inFile.outputStream().use { input.copyTo(it) }
        }
        val safeName = suggestedName.replace(Regex("[^a-zA-Z0-9._-]"), "_").ifBlank { "app" }
        val outFile = File(workDir, "${safeName}-olddog.apk")
        try {
            val changes = repackageFile(inFile, outFile, File(context.filesDir, "signing"))
            RepackageResult(outFile, changes)
        } finally {
            inFile.delete()
        }
    }

    fun repackageFile(inFile: File, outFile: File, keyStoreDir: File): List<String> {
        val changes = mutableListOf<String>()
        ZipFile(inFile).use { zin ->
            ZipOutputStream(FileOutputStream(outFile)).use { zout ->
                val entries = zin.entries()
                while (entries.hasMoreElements()) {
                    val entry = entries.nextElement()
                    val name = entry.name
                    // Strip previous signatures
                    if (name.startsWith("META-INF/") && (
                            name.endsWith(".SF") || name.endsWith(".RSA") ||
                                name.endsWith(".DSA") || name.endsWith(".EC") ||
                                name == "META-INF/MANIFEST.MF"
                            )
                    ) {
                        continue
                    }

                    val rawBytes = zin.getInputStream(entry).use { it.readBytes() }
                    val data = if (name == "AndroidManifest.xml") {
                        val res = AxmlPatcher.patch(rawBytes)
                        changes.addAll(res.changes)
                        res.bytes
                    } else {
                        rawBytes
                    }

                    val outEntry = ZipEntry(name)
                    if (entry.method == ZipEntry.STORED || name == "resources.arsc") {
                        outEntry.method = ZipEntry.STORED
                        outEntry.size = data.size.toLong()
                        outEntry.compressedSize = data.size.toLong()
                        outEntry.crc = CRC32().apply { update(data) }.value
                    } else {
                        outEntry.method = ZipEntry.DEFLATED
                    }
                    zout.putNextEntry(outEntry)
                    zout.write(data)
                    zout.closeEntry()
                }
            }
        }

        val identity = ApkSigner.loadOrCreateIdentity(keyStoreDir)
        ApkSigner.signV2(outFile, identity)
        changes.add("Signed with OldDog local APK Signature Scheme v2 key")
        return changes
    }

    fun installIntent(context: Context, apkFile: File): Intent {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.fileprovider", apkFile)
        return Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
    }
}
