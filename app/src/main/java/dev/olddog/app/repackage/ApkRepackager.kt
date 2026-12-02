// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInstaller
import android.net.Uri
import android.os.Build
import androidx.core.content.FileProvider
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.FilterOutputStream
import java.io.OutputStream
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
 * Repackages a legacy APK so it can be installed directly on modern Android phones:
 *  1. Patches binary AndroidManifest.xml (bumps or inserts targetSdkVersion >= 28 to
 *     bypass Android 14+ install blocks; enables extractNativeLibs; clears testOnly).
 *  2. Strips legacy META-INF signatures and Google Play SourceStamp files.
 *  3. Writes a properly zipaligned APK (4-byte aligned resources.arsc & STORED assets,
 *     16 KiB-aligned uncompressed .so libraries for Android 15/16+ 16KB-page devices)
 *     using streaming I/O so large game APKs never run out of memory.
 *  4. Signs the APK with APK Signature Scheme v2 using OldDog's local RSA-2048 key.
 */
object ApkRepackager {
    const val ACTION_INSTALL_RESULT = "dev.olddog.app.ACTION_INSTALL_RESULT"

    private class CountingOutputStream(out: OutputStream) : FilterOutputStream(out) {
        var bytesWritten: Long = 0L
            private set

        override fun write(b: Int) {
            out.write(b)
            bytesWritten += 1
        }

        override fun write(b: ByteArray, off: Int, len: Int) {
            out.write(b, off, len)
            bytesWritten += len
        }
    }

    suspend fun repackage(
        context: Context,
        sourceFile: File,
        suggestedName: String,
    ): RepackageResult = withContext(Dispatchers.IO) {
        require(sourceFile.isFile && sourceFile.length() > 0) { "Source APK is missing or empty" }
        val workDir = File(context.cacheDir, "patched").apply { mkdirs() }
        val safeName = suggestedName.replace(Regex("[^a-zA-Z0-9._-]"), "_").ifBlank { "app" }
        val outFile = File(workDir, "${safeName}-olddog.apk")
        val changes = repackageFile(sourceFile, outFile, File(context.filesDir, "signing"))
        RepackageResult(outFile, changes)
    }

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
        try {
            repackage(context, inFile, suggestedName)
        } finally {
            inFile.delete()
        }
    }

    fun repackageFile(inFile: File, outFile: File, keyStoreDir: File): List<String> {
        val changes = mutableListOf<String>()
        val ioBuf = ByteArray(128 * 1024)

        ZipFile(inFile).use { zin ->
            val counting = CountingOutputStream(BufferedOutputStream(FileOutputStream(outFile), 128 * 1024))
            ZipOutputStream(counting).use { zout ->
                val entries = zin.entries()
                while (entries.hasMoreElements()) {
                    val entry = entries.nextElement()
                    val name = entry.name
                    if (shouldStripSignatureFile(name)) continue

                    if (name == "AndroidManifest.xml") {
                        val rawBytes = zin.getInputStream(entry).use { it.readBytes() }
                        val res = AxmlPatcher.patch(rawBytes)
                        changes.addAll(res.changes)
                        val outEntry = ZipEntry(name).apply { method = ZipEntry.DEFLATED }
                        zout.putNextEntry(outEntry)
                        zout.write(res.bytes)
                        zout.closeEntry()
                        continue
                    }

                    val storeUncompressed = !entry.isDirectory &&
                        (entry.method == ZipEntry.STORED || name == "resources.arsc")

                    val outEntry = ZipEntry(name)
                    if (entry.isDirectory) {
                        outEntry.method = ZipEntry.STORED
                        outEntry.size = 0L
                        outEntry.compressedSize = 0L
                        outEntry.crc = 0L
                        zout.putNextEntry(outEntry)
                        zout.closeEntry()
                        continue
                    }

                    if (storeUncompressed) {
                        outEntry.method = ZipEntry.STORED
                        val (size, crc) = if (entry.method == ZipEntry.STORED && entry.size >= 0 && entry.crc >= 0) {
                            entry.size to entry.crc
                        } else {
                            computeSizeAndCrc(zin, entry, ioBuf)
                        }
                        outEntry.size = size
                        outEntry.compressedSize = size
                        outEntry.crc = crc

                        // Zipalign STORED data start: 16 KiB for .so (satisfies 4B, 4KB, and 16KB pages),
                        // 4 bytes for resources.arsc and all other uncompressed files.
                        zout.flush()
                        val align = if (name.endsWith(".so", ignoreCase = true)) 16384 else 4
                        val nameLen = name.toByteArray(Charsets.UTF_8).size
                        val dataStart = counting.bytesWritten + 30L + nameLen
                        val rem = (dataStart % align).toInt()
                        if (rem != 0) {
                            outEntry.extra = ByteArray(align - rem)
                        }
                    } else {
                        outEntry.method = ZipEntry.DEFLATED
                    }

                    zout.putNextEntry(outEntry)
                    zin.getInputStream(entry).use { input ->
                        while (true) {
                            val n = input.read(ioBuf)
                            if (n <= 0) break
                            zout.write(ioBuf, 0, n)
                        }
                    }
                    zout.closeEntry()
                }
            }
        }

        val identity = ApkSigner.loadOrCreateIdentity(keyStoreDir)
        ApkSigner.signV2(outFile, identity)
        changes.add("Zipaligned (4B resources / 16KB native libs) & signed with APK Signature Scheme v2")
        return changes
    }

    private fun shouldStripSignatureFile(name: String): Boolean {
        if (name == "stamp-cert-sha256") return true
        if (!name.startsWith("META-INF/")) return false
        val upper = name.uppercase()
        return upper == "META-INF/MANIFEST.MF" ||
            upper.endsWith(".SF") ||
            upper.endsWith(".RSA") ||
            upper.endsWith(".DSA") ||
            upper.endsWith(".EC") ||
            upper.endsWith(".MF")
    }

    private fun computeSizeAndCrc(zin: ZipFile, entry: ZipEntry, buf: ByteArray): Pair<Long, Long> {
        val crc = CRC32()
        var total = 0L
        zin.getInputStream(entry).use { input ->
            while (true) {
                val n = input.read(buf)
                if (n <= 0) break
                crc.update(buf, 0, n)
                total += n
            }
        }
        return total to crc.value
    }

    /**
     * Commits [apkFile] into Android's [PackageInstaller] so the system displays
     * the native install confirmation sheet and delivers the exact result status
     * (including detailed failure reasons) back via [ACTION_INSTALL_RESULT].
     */
    suspend fun commitInstallSession(context: Context, apkFile: File): Int = withContext(Dispatchers.IO) {
        val installer = context.packageManager.packageInstaller
        val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL).apply {
            setSize(apkFile.length())
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED)
            }
        }
        val sessionId = installer.createSession(params)
        val session = installer.openSession(sessionId)
        try {
            session.openWrite("base.apk", 0L, apkFile.length()).use { out ->
                FileInputStream(apkFile).use { input ->
                    input.copyTo(out, 128 * 1024)
                }
                session.fsync(out)
            }
            val callbackIntent = Intent(ACTION_INSTALL_RESULT).apply {
                setPackage(context.packageName)
            }
            val flags = PendingIntent.FLAG_UPDATE_CURRENT or
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) PendingIntent.FLAG_MUTABLE else 0
            val pending = PendingIntent.getBroadcast(context, sessionId, callbackIntent, flags)
            session.commit(pending.intentSender)
            sessionId
        } catch (t: Throwable) {
            runCatching { session.abandon() }
            throw t
        } finally {
            session.close()
        }
    }

    fun installIntent(context: Context, apkFile: File): Intent {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.fileprovider", apkFile)
        return Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
    }
}
