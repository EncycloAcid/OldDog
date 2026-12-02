// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets

data class AxmlPatchResult(
    val bytes: ByteArray,
    val oldTargetSdk: Int?,
    val newTargetSdk: Int?,
    val changes: List<String>,
)

/**
 * Android Binary XML (AXML) patcher for AndroidManifest.xml.
 *
 * - Bumps android:targetSdkVersion to at least [minTargetSdk] (default 28),
 *   either in-place when present or by cleanly inserting the attribute into
 *   <uses-sdk> (updating the string pool & resource map) for very old APKs
 *   that only declared minSdkVersion.
 * - Enables android:extractNativeLibs="true" if explicitly set to false.
 * - Clears android:testOnly="true" so Android PackageInstaller accepts the APK.
 */
object AxmlPatcher {
    private const val RES_STRING_POOL_TYPE = 0x0001
    private const val RES_XML_TYPE = 0x0003
    private const val RES_XML_START_NAMESPACE_TYPE = 0x0100
    private const val RES_XML_END_NAMESPACE_TYPE = 0x0101
    private const val RES_XML_START_ELEMENT_TYPE = 0x0102
    private const val RES_XML_END_ELEMENT_TYPE = 0x0103
    private const val RES_XML_CDATA_TYPE = 0x0104
    private const val RES_XML_RESOURCE_MAP_TYPE = 0x0180

    private const val ATTR_TARGET_SDK_VERSION = 0x01010270
    private const val ATTR_TEST_ONLY = 0x01010272
    private const val ATTR_EXTRACT_NATIVE_LIBS = 0x010104ea

    private const val TYPE_STRING = 0x03
    private const val TYPE_INT_DEC = 0x10
    private const val TYPE_INT_HEX = 0x11
    private const val TYPE_INT_BOOLEAN = 0x12
    private const val UTF8_FLAG = 1 shl 8

    private const val ANDROID_NS = "http://schemas.android.com/apk/res/android"

    fun patch(axml: ByteArray, minTargetSdk: Int = 28): AxmlPatchResult {
        val out = axml.copyOf()
        val bb = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN)
        if (out.size < 8) return AxmlPatchResult(out, null, null, emptyList())
        if ((bb.getShort(0).toInt() and 0xffff) != RES_XML_TYPE) {
            return AxmlPatchResult(out, null, null, emptyList())
        }

        val headerSize = bb.getShort(2).toInt() and 0xffff
        val totalSize = bb.getInt(4).coerceAtMost(out.size)

        var resourceIds = IntArray(0)
        var oldTargetSdk: Int? = null
        var newTargetSdk: Int? = null
        var hasTargetSdkAttr = false
        var hasUsesSdkElement = false
        var strings = emptyList<String>()
        val changes = mutableListOf<String>()

        var pos = headerSize
        while (pos + 8 <= totalSize) {
            val type = bb.getShort(pos).toInt() and 0xffff
            val chunkHdrSz = bb.getShort(pos + 2).toInt() and 0xffff
            val chunkSz = bb.getInt(pos + 4)
            if (chunkSz < 8 || pos + chunkSz > totalSize) break

            when (type) {
                RES_STRING_POOL_TYPE -> {
                    strings = parseStrings(out, pos, chunkSz)
                }
                RES_XML_RESOURCE_MAP_TYPE -> {
                    val count = (chunkSz - chunkHdrSz) / 4
                    resourceIds = IntArray(count) { i -> bb.getInt(pos + chunkHdrSz + i * 4) }
                }
                RES_XML_START_ELEMENT_TYPE -> {
                    val extOff = pos + chunkHdrSz
                    if (extOff + 20 <= pos + chunkSz) {
                        val elemNameIdx = bb.getInt(extOff + 4)
                        val elemName = strings.getOrNull(elemNameIdx)
                        if (elemName == "uses-sdk") hasUsesSdkElement = true

                        val attrStart = bb.getShort(extOff + 8).toInt() and 0xffff
                        val attrSize = bb.getShort(extOff + 10).toInt() and 0xffff
                        val attrCount = bb.getShort(extOff + 12).toInt() and 0xffff
                        val firstAttr = extOff + attrStart
                        for (i in 0 until attrCount) {
                            val aOff = firstAttr + i * attrSize
                            if (aOff + 20 > pos + chunkSz) break
                            val nameIdx = bb.getInt(aOff + 4)
                            val resId = if (nameIdx in resourceIds.indices) resourceIds[nameIdx] else 0
                            val valType = bb.get(aOff + 15).toInt() and 0xff
                            val dataOff = aOff + 16
                            val curVal = bb.getInt(dataOff)

                            if (resId == ATTR_TARGET_SDK_VERSION &&
                                (valType == TYPE_INT_DEC || valType == TYPE_INT_HEX)
                            ) {
                                hasTargetSdkAttr = true
                                oldTargetSdk = curVal
                                if (curVal < minTargetSdk) {
                                    bb.putInt(dataOff, minTargetSdk)
                                    newTargetSdk = minTargetSdk
                                    changes.add("Bumped targetSdkVersion $curVal → $minTargetSdk")
                                } else {
                                    newTargetSdk = curVal
                                }
                            } else if (resId == ATTR_EXTRACT_NATIVE_LIBS &&
                                valType == TYPE_INT_BOOLEAN && curVal == 0
                            ) {
                                bb.putInt(dataOff, -1)
                                changes.add("Enabled android:extractNativeLibs=true")
                            } else if (resId == ATTR_TEST_ONLY &&
                                valType == TYPE_INT_BOOLEAN && curVal != 0
                            ) {
                                bb.putInt(dataOff, 0)
                                changes.add("Cleared android:testOnly=true")
                            }
                        }
                    }
                }
            }
            pos += chunkSz
        }

        // Legacy APKs (Android 2.x-4.x) often declare <uses-sdk android:minSdkVersion="..."/>
        // without android:targetSdkVersion. Insert targetSdkVersion so Android 14+ allows install.
        if (!hasTargetSdkAttr && hasUsesSdkElement) {
            val inserted = insertTargetSdkIntoUsesSdk(out, minTargetSdk)
            if (inserted != null) {
                changes.add("Inserted missing android:targetSdkVersion=$minTargetSdk")
                return AxmlPatchResult(inserted, null, minTargetSdk, changes)
            }
        }

        return AxmlPatchResult(out, oldTargetSdk, newTargetSdk, changes)
    }

    /**
     * Inserts `android:targetSdkVersion=[targetSdk]` into `<uses-sdk>` by:
     *  1. Inserting `"targetSdkVersion"` into the string pool right at `insertIdx = resourceIds.size`
     *     (so it participates in the resource ID map).
     *  2. Appending `ATTR_TARGET_SDK_VERSION` (`0x01010270`) to the resource map.
     *  3. Remapping all string indices >= `insertIdx` by +1 across all XML chunks.
     *  4. Adding the 20-byte `ResXMLTree_attribute` to `<uses-sdk>`.
     */
    private fun insertTargetSdkIntoUsesSdk(axml: ByteArray, targetSdk: Int): ByteArray? {
        val bb = ByteBuffer.wrap(axml).order(ByteOrder.LITTLE_ENDIAN)
        val headerSize = bb.getShort(2).toInt() and 0xffff
        val totalSize = bb.getInt(4).coerceAtMost(axml.size)

        var spPos = -1
        var spSize = 0
        var rmPos = -1
        var rmSize = 0

        var p = headerSize
        while (p + 8 <= totalSize) {
            val type = bb.getShort(p).toInt() and 0xffff
            val sz = bb.getInt(p + 4)
            if (sz < 8 || p + sz > totalSize) break
            if (type == RES_STRING_POOL_TYPE && spPos < 0) { spPos = p; spSize = sz }
            if (type == RES_XML_RESOURCE_MAP_TYPE && rmPos < 0) { rmPos = p; rmSize = sz }
            p += sz
        }
        if (spPos < 0 || rmPos < 0) return null

        val rmHdrSz = bb.getShort(rmPos + 2).toInt() and 0xffff
        val existingResCount = (rmSize - rmHdrSz) / 4
        val origStrings = parseStrings(axml, spPos, spSize)
        if (existingResCount > origStrings.size) return null

        val spFlags = bb.getInt(spPos + 16)
        val isUtf8 = (spFlags and UTF8_FLAG) != 0
        val styleCount = bb.getInt(spPos + 12)
        // Keep styles intact; abort cleanly if an unusual manifest has styled strings.
        if (styleCount != 0) return null

        // Check if ATTR_TARGET_SDK_VERSION already exists in the resource map.
        var existingAttrIdx = -1
        for (i in 0 until existingResCount) {
            if (bb.getInt(rmPos + rmHdrSz + i * 4) == ATTR_TARGET_SDK_VERSION) {
                existingAttrIdx = i
                break
            }
        }

        val insertIdx = if (existingAttrIdx >= 0) -1 else existingResCount
        val targetAttrNameIdx = if (existingAttrIdx >= 0) existingAttrIdx else insertIdx
        val newStrings = origStrings.toMutableList()
        if (insertIdx >= 0) newStrings.add(insertIdx, "targetSdkVersion")

        fun remap(idx: Int): Int = if (insertIdx >= 0 && idx >= insertIdx) idx + 1 else idx

        val androidNsIdx = newStrings.indexOf(ANDROID_NS)
        if (androidNsIdx < 0) return null
        val usesSdkNameIdx = newStrings.indexOf("uses-sdk")
        if (usesSdkNameIdx < 0) return null

        val newResIds = IntArray(existingResCount + if (insertIdx >= 0) 1 else 0) { i ->
            if (i < existingResCount) bb.getInt(rmPos + rmHdrSz + i * 4) else ATTR_TARGET_SDK_VERSION
        }

        val body = ByteArrayOutputStream()
        var insertedAttr = false

        p = headerSize
        while (p + 8 <= totalSize) {
            val type = bb.getShort(p).toInt() and 0xffff
            val chunkHdrSz = bb.getShort(p + 2).toInt() and 0xffff
            val chunkSz = bb.getInt(p + 4)
            if (chunkSz < 8 || p + chunkSz > totalSize) break

            when (type) {
                RES_STRING_POOL_TYPE -> {
                    if (insertIdx >= 0) {
                        body.write(buildStringPool(newStrings, isUtf8, spFlags))
                    } else {
                        body.write(axml, p, chunkSz)
                    }
                }
                RES_XML_RESOURCE_MAP_TYPE -> {
                    val rmOut = ByteBuffer.allocate(8 + newResIds.size * 4).order(ByteOrder.LITTLE_ENDIAN)
                    rmOut.putShort(RES_XML_RESOURCE_MAP_TYPE.toShort())
                    rmOut.putShort(8)
                    rmOut.putInt(8 + newResIds.size * 4)
                    for (id in newResIds) rmOut.putInt(id)
                    body.write(rmOut.array())
                }
                RES_XML_START_NAMESPACE_TYPE, RES_XML_END_NAMESPACE_TYPE, RES_XML_END_ELEMENT_TYPE -> {
                    val chunk = axml.copyOfRange(p, p + chunkSz)
                    val cb = ByteBuffer.wrap(chunk).order(ByteOrder.LITTLE_ENDIAN)
                    if (chunkHdrSz >= 16) cb.putInt(12, remap(cb.getInt(12))) // comment
                    if (chunkHdrSz + 8 <= chunkSz) {
                        cb.putInt(chunkHdrSz, remap(cb.getInt(chunkHdrSz)))
                        cb.putInt(chunkHdrSz + 4, remap(cb.getInt(chunkHdrSz + 4)))
                    }
                    body.write(chunk)
                }
                RES_XML_CDATA_TYPE -> {
                    val chunk = axml.copyOfRange(p, p + chunkSz)
                    val cb = ByteBuffer.wrap(chunk).order(ByteOrder.LITTLE_ENDIAN)
                    if (chunkHdrSz >= 16) cb.putInt(12, remap(cb.getInt(12)))
                    if (chunkHdrSz + 12 <= chunkSz) {
                        cb.putInt(chunkHdrSz, remap(cb.getInt(chunkHdrSz)))
                        val dt = cb.get(chunkHdrSz + 7).toInt() and 0xff
                        if (dt == TYPE_STRING) cb.putInt(chunkHdrSz + 8, remap(cb.getInt(chunkHdrSz + 8)))
                    }
                    body.write(chunk)
                }
                RES_XML_START_ELEMENT_TYPE -> {
                    val chunk = axml.copyOfRange(p, p + chunkSz)
                    val cb = ByteBuffer.wrap(chunk).order(ByteOrder.LITTLE_ENDIAN)
                    if (chunkHdrSz >= 16) cb.putInt(12, remap(cb.getInt(12))) // comment
                    val extOff = chunkHdrSz
                    val ns = remap(cb.getInt(extOff))
                    val name = remap(cb.getInt(extOff + 4))
                    cb.putInt(extOff, ns)
                    cb.putInt(extOff + 4, name)
                    val attrStart = cb.getShort(extOff + 8).toInt() and 0xffff
                    val attrSize = cb.getShort(extOff + 10).toInt() and 0xffff
                    val attrCount = cb.getShort(extOff + 12).toInt() and 0xffff
                    val firstAttr = extOff + attrStart
                    for (i in 0 until attrCount) {
                        val aOff = firstAttr + i * attrSize
                        if (aOff + 20 > chunk.size) break
                        cb.putInt(aOff, remap(cb.getInt(aOff)))           // ns
                        cb.putInt(aOff + 4, remap(cb.getInt(aOff + 4)))   // name
                        cb.putInt(aOff + 8, remap(cb.getInt(aOff + 8)))   // rawValue
                        val dt = cb.get(aOff + 15).toInt() and 0xff
                        if (dt == TYPE_STRING) cb.putInt(aOff + 16, remap(cb.getInt(aOff + 16)))
                    }

                    if (!insertedAttr && name == usesSdkNameIdx && attrSize == 20) {
                        // Insert the new 20-byte attribute in sorted resId order.
                        var insertPos = attrCount
                        for (i in 0 until attrCount) {
                            val aOff = firstAttr + i * attrSize
                            val aName = cb.getInt(aOff + 4)
                            val aResId = if (aName in newResIds.indices) newResIds[aName] else Int.MAX_VALUE
                            if (ATTR_TARGET_SDK_VERSION < aResId) {
                                insertPos = i
                                break
                            }
                        }
                        val newChunk = ByteArray(chunk.size + 20)
                        val splitOff = firstAttr + insertPos * 20
                        chunk.copyInto(newChunk, 0, 0, splitOff)
                        chunk.copyInto(newChunk, splitOff + 20, splitOff, chunk.size)
                        val ncb = ByteBuffer.wrap(newChunk).order(ByteOrder.LITTLE_ENDIAN)
                        ncb.putInt(4, newChunk.size)
                        ncb.putShort(extOff + 12, (attrCount + 1).toShort())
                        // Adjust 1-based idIndex/classIndex/styleIndex if shifted.
                        for (idxOff in intArrayOf(extOff + 14, extOff + 16, extOff + 18)) {
                            val v = ncb.getShort(idxOff).toInt() and 0xffff
                            if (v > 0 && v - 1 >= insertPos) ncb.putShort(idxOff, (v + 1).toShort())
                        }
                        ncb.putInt(splitOff, androidNsIdx)
                        ncb.putInt(splitOff + 4, targetAttrNameIdx)
                        ncb.putInt(splitOff + 8, -1)
                        ncb.putShort(splitOff + 12, 8)
                        ncb.put(splitOff + 14, 0)
                        ncb.put(splitOff + 15, TYPE_INT_DEC.toByte())
                        ncb.putInt(splitOff + 16, targetSdk)
                        body.write(newChunk)
                        insertedAttr = true
                    } else {
                        body.write(chunk)
                    }
                }
                else -> body.write(axml, p, chunkSz)
            }
            p += chunkSz
        }

        if (!insertedAttr) return null

        val bodyBytes = body.toByteArray()
        val result = ByteArray(headerSize + bodyBytes.size)
        axml.copyInto(result, 0, 0, headerSize)
        bodyBytes.copyInto(result, headerSize)
        ByteBuffer.wrap(result).order(ByteOrder.LITTLE_ENDIAN).putInt(4, result.size)
        return result
    }

    private fun parseStrings(data: ByteArray, pos: Int, chunkSz: Int): List<String> {
        val bb = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        if (chunkSz < 28) return emptyList()
        val hdrSz = bb.getShort(pos + 2).toInt() and 0xffff
        val count = bb.getInt(pos + 8)
        val flags = bb.getInt(pos + 16)
        val stringsStart = bb.getInt(pos + 20)
        val isUtf8 = (flags and UTF8_FLAG) != 0
        val out = ArrayList<String>(count.coerceIn(0, 65536))
        for (i in 0 until count) {
            val strOff = pos + stringsStart + bb.getInt(pos + hdrSz + i * 4)
            if (strOff < pos || strOff >= pos + chunkSz) {
                out.add("")
                continue
            }
            if (isUtf8) {
                var o = strOff
                // Skip UTF-16 char length (1 or 2 bytes)
                if ((data[o].toInt() and 0x80) != 0) o += 2 else o += 1
                // Read UTF-8 byte length (1 or 2 bytes)
                val byteLen = if ((data[o].toInt() and 0x80) != 0) {
                    val v = ((data[o].toInt() and 0x7f) shl 8) or (data[o + 1].toInt() and 0xff)
                    o += 2
                    v
                } else {
                    val v = data[o].toInt() and 0x7f
                    o += 1
                    v
                }
                val safeLen = byteLen.coerceAtMost((pos + chunkSz - o).coerceAtLeast(0))
                out.add(String(data, o, safeLen, StandardCharsets.UTF_8))
            } else {
                var o = strOff
                val first = bb.getShort(o).toInt() and 0xffff
                val charLen = if ((first and 0x8000) != 0) {
                    val second = bb.getShort(o + 2).toInt() and 0xffff
                    o += 4
                    ((first and 0x7fff) shl 16) or second
                } else {
                    o += 2
                    first
                }
                val byteLen = (charLen * 2).coerceAtMost((pos + chunkSz - o).coerceAtLeast(0))
                out.add(String(data, o, byteLen, StandardCharsets.UTF_16LE))
            }
        }
        return out
    }

    private fun buildStringPool(strings: List<String>, isUtf8: Boolean, origFlags: Int): ByteArray {
        val strData = ByteArrayOutputStream()
        val offsets = IntArray(strings.size)
        for ((i, s) in strings.withIndex()) {
            offsets[i] = strData.size()
            if (isUtf8) {
                val utf8 = s.toByteArray(StandardCharsets.UTF_8)
                writeLen8(strData, s.length)
                writeLen8(strData, utf8.size)
                strData.write(utf8)
                strData.write(0)
            } else {
                val utf16 = s.toByteArray(StandardCharsets.UTF_16LE)
                writeLen16(strData, s.length)
                strData.write(utf16)
                strData.write(0)
                strData.write(0)
            }
        }
        while (strData.size() % 4 != 0) strData.write(0)
        val rawStrs = strData.toByteArray()
        val hdrSz = 28
        val stringsStart = hdrSz + strings.size * 4
        val totalSz = stringsStart + rawStrs.size
        // Clear SORTED_FLAG (bit 0) since inserting a new string may not be lexicographically sorted.
        val flags = origFlags and 1.inv()

        val out = ByteBuffer.allocate(totalSz).order(ByteOrder.LITTLE_ENDIAN)
        out.putShort(RES_STRING_POOL_TYPE.toShort())
        out.putShort(hdrSz.toShort())
        out.putInt(totalSz)
        out.putInt(strings.size)
        out.putInt(0) // styleCount
        out.putInt(flags)
        out.putInt(stringsStart)
        out.putInt(0) // stylesStart
        for (o in offsets) out.putInt(o)
        out.put(rawStrs)
        return out.array()
    }

    private fun writeLen8(out: ByteArrayOutputStream, len: Int) {
        if (len >= 0x80) {
            out.write(((len ushr 8) and 0x7f) or 0x80)
            out.write(len and 0xff)
        } else {
            out.write(len)
        }
    }

    private fun writeLen16(out: ByteArrayOutputStream, len: Int) {
        if (len >= 0x8000) {
            val hi = ((len ushr 16) and 0x7fff) or 0x8000
            val lo = len and 0xffff
            out.write(hi and 0xff); out.write((hi ushr 8) and 0xff)
            out.write(lo and 0xff); out.write((lo ushr 8) and 0xff)
        } else {
            out.write(len and 0xff); out.write((len ushr 8) and 0xff)
        }
    }
}
