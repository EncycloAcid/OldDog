// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.File
import java.io.FileOutputStream
import java.util.zip.ZipFile
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/**
 * Unpacks a downloaded Android GSI (.zip containing system.img, or raw/sparse .img)
 * into a ready-to-boot container rootfs directory on the phone, mirroring
 * container/tools/gsi-to-rootfs.sh in pure Kotlin without root or debugfs.
 */
object RomUnpacker {
    private val APEX_NAME_REGEX = Regex(""""name"\s*:\s*"([^"]+)"""")

    suspend fun unpack(
        romFile: File,
        rootfsDir: File,
        onProgress: (stage: String, done: Long, total: Long) -> Unit,
    ) = withContext(Dispatchers.IO) {
        if (rootfsDir.exists()) rootfsDir.deleteRecursively()
        rootfsDir.mkdirs()

        var tempImg: File? = null
        try {
            val systemImg = if (romFile.name.endsWith(".zip", ignoreCase = true)) {
                onProgress("Extracting system.img from archive…", 0, 100)
                extractSystemImgFromZip(romFile, rootfsDir.parentFile ?: rootfsDir) { done, total ->
                    onProgress("Extracting system.img…", done, total)
                }.also { tempImg = it }
            } else {
                romFile
            }

            onProgress("Unpacking Android system image…", 0, 0)
            SparseFileBlockSource.openAuto(systemImg).use { src ->
                Ext4Extractor(src).extractAll(rootfsDir) { count ->
                    onProgress("Unpacking system files ($count)…", count.toLong(), 0)
                }
            }

            onProgress("Setting up APEX modules…", 0, 0)
            setupApexes(rootfsDir)

            onProgress("Preparing writable directories…", 0, 0)
            createRuntimeDirs(rootfsDir)
        } finally {
            tempImg?.delete()
        }
    }

    private fun extractSystemImgFromZip(
        zipFile: File,
        workDir: File,
        onProgress: (Long, Long) -> Unit,
    ): File {
        ZipFile(zipFile).use { zf ->
            val entry = zf.entries().asSequence().firstOrNull {
                val n = it.name.lowercase()
                n == "system.img" || n.endsWith("/system.img") || n.endsWith(".img")
            } ?: error("Archive does not contain a system.img")

            val out = File(workDir, "tmp_system_${System.currentTimeMillis()}.img")
            val total = entry.size.coerceAtLeast(0L)
            var done = 0L
            val buf = ByteArray(128 * 1024)
            zf.getInputStream(entry).use { input ->
                FileOutputStream(out).use { fos ->
                    while (true) {
                        val n = input.read(buf)
                        if (n <= 0) break
                        fos.write(buf, 0, n)
                        done += n
                        onProgress(done, total)
                    }
                }
            }
            return out
        }
    }

    private fun setupApexes(rootfsDir: File) {
        val sysApex = File(rootfsDir, "system/apex")
        if (!sysApex.isDirectory) return
        val apexRoot = File(rootfsDir, "apex").apply { mkdirs() }

        sysApex.listFiles()?.forEach { pkg ->
            if (pkg.isFile && pkg.name.endsWith(".apex", ignoreCase = true)) {
                unpackApexZip(pkg, apexRoot)
            } else if (pkg.isDirectory) {
                val manifest = File(pkg, "apex_manifest.json")
                val name = manifest.takeIf { it.isFile }?.let {
                    APEX_NAME_REGEX.find(it.readText())?.groupValues?.getOrNull(1)
                } ?: pkg.name.removeSuffix(".release")
                val link = File(apexRoot, name)
                link.delete()
                createSymlink("/system/apex/${pkg.name}", link)
            }
        }
    }

    private fun unpackApexZip(apexFile: File, apexRoot: File) {
        runCatching {
            ZipFile(apexFile).use { zf ->
                val manifestEntry = zf.getEntry("apex_manifest.json") ?: return
                val payloadEntry = zf.getEntry("apex_payload.img") ?: return
                val manifestText = zf.getInputStream(manifestEntry).bufferedReader().use { it.readText() }
                val name = APEX_NAME_REGEX.find(manifestText)?.groupValues?.getOrNull(1) ?: return

                val tmpPayload = File.createTempFile("apex_", ".img", apexRoot)
                try {
                    zf.getInputStream(payloadEntry).use { input ->
                        FileOutputStream(tmpPayload).use { output -> input.copyTo(output) }
                    }
                    val targetDir = File(apexRoot, name).apply { mkdirs() }
                    SparseFileBlockSource.openAuto(tmpPayload).use { src ->
                        Ext4Extractor(src).extractAll(targetDir)
                    }
                } finally {
                    tmpPayload.delete()
                }
            }
        }
    }

    private fun createRuntimeDirs(rootfsDir: File) {
        listOf(
            "data/local/tmp", "data/system", "data/misc", "data/app", "data/data", "data/dalvik-cache",
            "dev/socket", "dev/__properties__", "dev/input", "dev/graphics",
            "cache", "mnt", "tmp",
        ).forEach { File(rootfsDir, it).mkdirs() }
    }

    private fun createSymlink(target: String, link: File) {
        try {
            android.system.Os.symlink(target, link.absolutePath)
        } catch (_: Throwable) {
            java.nio.file.Files.createSymbolicLink(link.toPath(), java.nio.file.Paths.get(target))
        }
    }
}
