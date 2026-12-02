// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.File
import java.io.FileOutputStream
import java.nio.charset.StandardCharsets
import java.util.zip.ZipFile
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/**
 * Unpacks a downloaded Android GSI (.zip containing system.img, or raw/sparse .img)
 * into a ready-to-boot container rootfs directory on the phone, mirroring
 * container/tools/gsi-to-rootfs.sh in pure Kotlin without root or debugfs.
 *
 * Supports Android 10 flattened APEX directories (apex_manifest.json),
 * Android 11+ .apex packages (apex_manifest.pb binary protobuf), and
 * Android 12+ .capex compressed APEX packages.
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

            onProgress("Unpacking APEX modules…", 0, 0)
            setupApexes(rootfsDir)

            onProgress("Preparing writable directories…", 0, 0)
            createRuntimeDirs(rootfsDir)
        } finally {
            tempImg?.delete()
        }
    }

    /**
     * Repairs or populates /apex/ modules inside an already-unpacked rootfs
     * (e.g., after upgrading OldDog to add Android 11+ apex_manifest.pb / .capex support).
     */
    suspend fun ensureApexes(
        rootfsDir: File,
        onProgress: (stage: String, done: Long, total: Long) -> Unit = { _, _, _ -> },
    ) = withContext(Dispatchers.IO) {
        val runtimeApexDir = File(rootfsDir, "apex/com.android.runtime")
        val runtimeLinker = File(runtimeApexDir, "bin/linker64")
        val isSymlink = runCatching { java.nio.file.Files.isSymbolicLink(runtimeApexDir.toPath()) }.getOrDefault(false)
        if (!runtimeLinker.exists() || isSymlink) {
            onProgress("Unpacking APEX modules…", 0, 0)
            setupApexes(rootfsDir)
            createRuntimeDirs(rootfsDir)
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

    internal fun setupApexes(rootfsDir: File) {
        val apexRoot = File(rootfsDir, "apex").apply { mkdirs() }
        val apexSources = listOf(
            "system/apex",
            "system/system_ext/apex",
            "system_ext/apex",
            "vendor/apex",
        )

        for (relSrc in apexSources) {
            val srcDir = File(rootfsDir, relSrc)
            if (!srcDir.isDirectory) continue
            srcDir.listFiles()?.forEach { pkg ->
                val lower = pkg.name.lowercase()
                when {
                    pkg.isFile && lower.endsWith(".capex") -> unpackCapexZip(pkg, apexRoot)
                    pkg.isFile && lower.endsWith(".apex") -> unpackApexZip(pkg, apexRoot)
                    pkg.isDirectory -> {
                        // Android's linker64 namespace checks realpath(/proc/self/fd/N) against
                        // /apex/<name>/..., so flattened APEXes MUST be real directories (not symlinks
                        // to /system/apex/...). Hardlink files to avoid duplicating disk space.
                        val name = readApexNameFromDir(pkg)
                        val targetDir = File(apexRoot, name)
                        if (java.nio.file.Files.isSymbolicLink(targetDir.toPath())) {
                            targetDir.delete()
                        } else if (targetDir.exists()) {
                            targetDir.deleteRecursively()
                        }
                        materializeDirTree(pkg, targetDir)
                    }
                }
            }
        }

        // Fallback: if /apex/com.android.runtime/bin/linker64 is still missing but
        // /system/bin/bootstrap/linker64 exists, populate runtime/bin/linker64 from bootstrap.
        val runtimeLinker = File(rootfsDir, "apex/com.android.runtime/bin/linker64")
        val bootstrapLinker = File(rootfsDir, "system/bin/bootstrap/linker64")
        if (!runtimeLinker.exists() && bootstrapLinker.isFile) {
            runtimeLinker.parentFile?.mkdirs()
            bootstrapLinker.copyTo(runtimeLinker, overwrite = true)
            runtimeLinker.setExecutable(true, false)
        }
    }

    private fun materializeDirTree(src: File, dst: File) {
        dst.mkdirs()
        src.listFiles()?.forEach { child ->
            val out = File(dst, child.name)
            val srcPath = child.toPath()
            when {
                java.nio.file.Files.isSymbolicLink(srcPath) -> {
                    val target = java.nio.file.Files.readSymbolicLink(srcPath).toString()
                    createSymlink(target, out)
                }
                child.isDirectory -> materializeDirTree(child, out)
                child.isFile -> {
                    val linked = runCatching {
                        java.nio.file.Files.createLink(out.toPath(), srcPath)
                        true
                    }.getOrDefault(false)
                    if (!linked) {
                        child.copyTo(out, overwrite = true)
                        if (child.canExecute()) out.setExecutable(true, false)
                    }
                }
            }
        }
    }

    private fun unpackCapexZip(capexFile: File, apexRoot: File) {
        runCatching {
            ZipFile(capexFile).use { zf ->
                val origEntry = zf.getEntry("original_apex") ?: return
                val tmpApex = File.createTempFile("capex_", ".apex", apexRoot)
                try {
                    zf.getInputStream(origEntry).use { input ->
                        FileOutputStream(tmpApex).use { output -> input.copyTo(output) }
                    }
                    unpackApexZip(tmpApex, apexRoot, fallbackFileName = capexFile.name)
                } finally {
                    tmpApex.delete()
                }
            }
        }
    }

    internal fun unpackApexZip(apexFile: File, apexRoot: File, fallbackFileName: String = apexFile.name) {
        runCatching {
            ZipFile(apexFile).use { zf ->
                val payloadEntry = zf.getEntry("apex_payload.img") ?: return
                val name = readApexNameFromZip(zf) ?: canonicalApexNameFromFilename(fallbackFileName)

                val tmpPayload = File.createTempFile("apex_", ".img", apexRoot)
                try {
                    zf.getInputStream(payloadEntry).use { input ->
                        FileOutputStream(tmpPayload).use { output -> input.copyTo(output) }
                    }
                    val targetDir = File(apexRoot, name)
                    if (java.nio.file.Files.isSymbolicLink(targetDir.toPath())) targetDir.delete()
                    targetDir.mkdirs()
                    SparseFileBlockSource.openAuto(tmpPayload).use { src ->
                        Ext4Extractor(src).extractAll(targetDir)
                    }
                } finally {
                    tmpPayload.delete()
                }
            }
        }
    }

    private fun readApexNameFromDir(dir: File): String {
        val pb = File(dir, "apex_manifest.pb")
        if (pb.isFile) parseApexManifestPbName(pb.readBytes())?.let { return it }
        val json = File(dir, "apex_manifest.json")
        if (json.isFile) APEX_NAME_REGEX.find(json.readText())?.groupValues?.getOrNull(1)?.let { return it }
        return canonicalApexNameFromFilename(dir.name)
    }

    private fun readApexNameFromZip(zf: ZipFile): String? {
        zf.getEntry("apex_manifest.pb")?.let { entry ->
            val bytes = zf.getInputStream(entry).use { it.readBytes() }
            parseApexManifestPbName(bytes)?.let { return it }
        }
        zf.getEntry("apex_manifest.json")?.let { entry ->
            val text = zf.getInputStream(entry).bufferedReader().use { it.readText() }
            APEX_NAME_REGEX.find(text)?.groupValues?.getOrNull(1)?.let { return it }
        }
        return null
    }

    /**
     * Parses `string name = 1;` from an AOSP binary protobuf `apex_manifest.pb`.
     * Walks top-level protobuf fields cleanly (handles varint, 64-bit, length-delimited, 32-bit).
     */
    internal fun parseApexManifestPbName(data: ByteArray): String? {
        var pos = 0
        fun readVarint(): Long {
            var res = 0L
            var shift = 0
            while (pos < data.size && shift < 64) {
                val b = data[pos++].toInt() and 0xff
                res = res or ((b and 0x7f).toLong() shl shift)
                if ((b and 0x80) == 0) return res
                shift += 7
            }
            return -1L
        }

        while (pos < data.size) {
            val tag = readVarint()
            if (tag <= 0) break
            val fieldNum = (tag ushr 3).toInt()
            val wireType = (tag and 7L).toInt()
            when (wireType) {
                0 -> if (readVarint() < 0) break
                1 -> pos += 8
                2 -> {
                    val len = readVarint().toInt()
                    if (len < 0 || pos + len > data.size) break
                    if (fieldNum == 1 && len > 0) {
                        return String(data, pos, len, StandardCharsets.UTF_8)
                    }
                    pos += len
                }
                5 -> pos += 4
                else -> break
            }
        }
        return null
    }

    internal fun canonicalApexNameFromFilename(filename: String): String {
        var n = filename
        for (suffix in listOf(".capex", ".apex", "_compressed", ".release", ".debug")) {
            if (n.endsWith(suffix, ignoreCase = true)) {
                n = n.substring(0, n.length - suffix.length)
            }
        }
        return n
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
