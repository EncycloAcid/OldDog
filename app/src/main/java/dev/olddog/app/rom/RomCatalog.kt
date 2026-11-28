// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import org.json.JSONArray
import org.json.JSONObject

/** A system image OldDog can download and, once the container engine lands, boot. */
data class RomEntry(
    val id: String,
    val name: String,
    val android: String,
    val api: Int?,
    val build: String,
    val arch: String,
    val kind: String,          // "gsi", "custom", ...
    val source: String,
    val url: String,
    val sha256: String?,       // lowercase hex; null when the user didn't give one
    val size: Long?,
    val custom: Boolean = false,
) {
    /** File name the download is stored under. */
    val fileName: String
        get() = id.replace(Regex("[^A-Za-z0-9._-]"), "_") + ".zip"

    fun toJson(): JSONObject = JSONObject()
        .put("id", id).put("name", name).put("android", android).put("api", api ?: JSONObject.NULL)
        .put("build", build).put("arch", arch).put("kind", kind).put("source", source)
        .put("url", url).put("sha256", sha256 ?: JSONObject.NULL).put("size", size ?: JSONObject.NULL)
        .put("custom", custom)

    companion object {
        fun fromJson(o: JSONObject) = RomEntry(
            id = o.getString("id"),
            name = o.getString("name"),
            android = o.optString("android", "?"),
            api = if (o.isNull("api")) null else o.optInt("api"),
            build = o.optString("build", ""),
            arch = o.optString("arch", "arm64"),
            kind = o.optString("kind", "custom"),
            source = o.optString("source", ""),
            url = o.getString("url"),
            sha256 = if (o.isNull("sha256")) null else o.optString("sha256").lowercase().ifBlank { null },
            size = if (o.isNull("size")) null else o.optLong("size"),
            custom = o.optBoolean("custom", false),
        )
    }
}

object RomCatalog {
    /** Parses the bundled catalog (assets/rom_catalog.json) or a saved custom list. */
    fun parse(json: String): List<RomEntry> {
        val root = JSONObject(json)
        val arr = root.getJSONArray("roms")
        return (0 until arr.length()).map { RomEntry.fromJson(arr.getJSONObject(it)) }
    }

    fun serialize(roms: List<RomEntry>): String =
        JSONObject().put("version", 1).put("roms", JSONArray(roms.map { it.toJson() })).toString(1)

    /** Checks a user-entered custom ROM. Returns an error message, or null if it's fine. */
    fun validateCustom(name: String, url: String, sha256: String): String? = when {
        name.isBlank() -> "Give the ROM a name."
        !(url.startsWith("https://") || url.startsWith("http://")) -> "The link must start with https://."
        url.startsWith("http://") -> "Use an https:// link so the download can't be tampered with on the way."
        sha256.isNotBlank() && !Regex("^[0-9a-fA-F]{64}$").matches(sha256.trim()) ->
            "A SHA-256 checksum is 64 hexadecimal characters."
        else -> null
    }

    fun custom(name: String, url: String, sha256: String, android: String): RomEntry = RomEntry(
        id = "custom-" + Integer.toHexString((name + url).hashCode()),
        name = name.trim(),
        android = android.trim().ifBlank { "?" },
        api = null,
        build = "",
        arch = "arm64",
        kind = "custom",
        source = Regex("^https?://([^/]+)").find(url)?.groupValues?.get(1) ?: "custom",
        url = url.trim(),
        sha256 = sha256.trim().lowercase().ifBlank { null },
        size = null,
        custom = true,
    )
}
