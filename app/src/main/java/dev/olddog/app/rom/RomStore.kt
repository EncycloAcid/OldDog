// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import android.app.DownloadManager
import android.content.Context
import android.net.Uri
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** Where a ROM is in its download → verify → ready life cycle. */
sealed interface RomState {
    data object NotDownloaded : RomState
    data class Downloading(val downloaded: Long, val total: Long?) : RomState
    data object Queued : RomState
    data class Verifying(val done: Long, val total: Long) : RomState
    data class Unpacking(val stage: String, val done: Long, val total: Long) : RomState
    data object Ready : RomState                 // checksum matched
    data object ReadyUnverified : RomState       // custom ROM without a checksum
    data class Failed(val reason: String) : RomState
}

/**
 * Stores ROM images in the app's own external files directory (no storage
 * permission needed; removed with the app) and downloads them with the
 * system DownloadManager, so downloads survive the app being closed.
 */
class RomStore(private val context: Context) {
    private val dm = context.getSystemService(DownloadManager::class.java)
    private val dir: File = File(context.getExternalFilesDir(null) ?: context.filesDir, "roms").apply { mkdirs() }
    // Unpacked container rootfs must live on internal storage (ext4/f2fs) for symlinks and Unix sockets.
    private val rootfsRoot: File = File(context.filesDir, "rootfs").apply { mkdirs() }
    private val customFile = File(context.filesDir, "custom_roms.json")
    private val prefs = context.getSharedPreferences("rom_downloads", Context.MODE_PRIVATE)

    fun catalog(): List<RomEntry> =
        RomCatalog.parse(context.assets.open("rom_catalog.json").bufferedReader().use { it.readText() })

    fun customRoms(): List<RomEntry> =
        if (customFile.exists()) runCatching { RomCatalog.parse(customFile.readText()) }.getOrDefault(emptyList())
        else emptyList()

    fun addCustom(rom: RomEntry) {
        customFile.writeText(RomCatalog.serialize(customRoms().filter { it.id != rom.id } + rom))
    }

    fun removeCustom(rom: RomEntry) {
        delete(rom)
        customFile.writeText(RomCatalog.serialize(customRoms().filter { it.id != rom.id }))
    }

    fun file(rom: RomEntry) = File(dir, rom.fileName)
    private fun verifiedMarker(rom: RomEntry) = File(dir, rom.fileName + ".verified")
    fun rootfsDir(rom: RomEntry) = File(rootfsRoot, rom.id.replace(Regex("[^a-zA-Z0-9._-]"), "_"))
    private fun unpackedMarker(rom: RomEntry) = File(rootfsDir(rom), ".olddog_unpacked")
    fun isUnpacked(rom: RomEntry): Boolean = unpackedMarker(rom).exists()

    fun bytesFree(): Long = dir.usableSpace

    fun start(rom: RomEntry): String? {
        rom.size?.let { if (it > bytesFree()) return "Not enough free space: this image needs ${formatBytes(it)}." }
        file(rom).delete()
        verifiedMarker(rom).delete()
        val req = DownloadManager.Request(Uri.parse(rom.url))
            .setTitle(rom.name)
            .setDescription("OldDog ROM download")
            .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED)
            .setDestinationUri(Uri.fromFile(file(rom)))
            .setAllowedOverMetered(true)
        prefs.edit().putLong(rom.id, dm.enqueue(req)).apply()
        return null
    }

    fun cancel(rom: RomEntry) {
        val id = prefs.getLong(rom.id, -1)
        if (id >= 0) dm.remove(id)
        prefs.edit().remove(rom.id).apply()
        file(rom).delete()
    }

    fun delete(rom: RomEntry) {
        cancel(rom)
        verifiedMarker(rom).delete()
        rootfsDir(rom).deleteRecursively()
    }

    /** Unpacks a downloaded ROM into its container rootfs directory if not already unpacked. */
    suspend fun unpack(rom: RomEntry, onProgress: (String, Long, Long) -> Unit): File {
        val target = rootfsDir(rom)
        if (!isUnpacked(rom)) {
            RomUnpacker.unpack(file(rom), target, onProgress)
            unpackedMarker(rom).writeText("v2")
        } else {
            RomUnpacker.ensureApexes(target, onProgress)
        }
        return target
    }

    /** Current state from the DownloadManager and the files on disk. */
    fun state(rom: RomEntry): RomState {
        val id = prefs.getLong(rom.id, -1)
        if (id >= 0) {
            dm.query(DownloadManager.Query().setFilterById(id))?.use { c ->
                if (c.moveToFirst()) {
                    val status = c.getInt(c.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS))
                    val done = c.getLong(c.getColumnIndexOrThrow(DownloadManager.COLUMN_BYTES_DOWNLOADED_SO_FAR))
                    val total = c.getLong(c.getColumnIndexOrThrow(DownloadManager.COLUMN_TOTAL_SIZE_BYTES))
                    when (status) {
                        DownloadManager.STATUS_PENDING -> return RomState.Queued
                        DownloadManager.STATUS_RUNNING, DownloadManager.STATUS_PAUSED ->
                            return RomState.Downloading(done, total.takeIf { it > 0 } ?: rom.size)
                        DownloadManager.STATUS_FAILED -> {
                            val reason = c.getInt(c.getColumnIndexOrThrow(DownloadManager.COLUMN_REASON))
                            return RomState.Failed("Download failed (code $reason).")
                        }
                        // STATUS_SUCCESSFUL falls through to the file checks
                    }
                }
            }
        }
        val f = file(rom)
        if (!f.exists()) return RomState.NotDownloaded
        if (verifiedMarker(rom).exists()) return RomState.Ready
        return if (rom.sha256 == null) RomState.ReadyUnverified else RomState.Verifying(0, f.length())
    }

    /** Hashes a finished download. Deletes it if the checksum doesn't match. */
    suspend fun verify(rom: RomEntry, onProgress: (Long, Long) -> Unit): RomState = withContext(Dispatchers.IO) {
        val f = file(rom)
        val expected = rom.sha256 ?: return@withContext RomState.ReadyUnverified
        val total = f.length()
        val actual = Checksum.sha256(f) { onProgress(it, total) }
        if (actual == expected) {
            verifiedMarker(rom).writeText(actual)
            prefs.edit().remove(rom.id).apply()
            RomState.Ready
        } else {
            f.delete()
            prefs.edit().remove(rom.id).apply()
            RomState.Failed("Checksum mismatch: the download was corrupted or altered, so it was deleted.")
        }
    }
}

fun formatBytes(b: Long): String = when {
    b >= 1L shl 30 -> "%.2f GB".format(b / (1L shl 30).toDouble())
    b >= 1L shl 20 -> "%.0f MB".format(b / (1L shl 20).toDouble())
    else -> "%d KB".format(b / 1024)
}
