// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import java.nio.ByteBuffer
import java.nio.ByteOrder

data class AxmlPatchResult(
    val bytes: ByteArray,
    val oldTargetSdk: Int?,
    val newTargetSdk: Int?,
    val changes: List<String>,
)

/**
 * In-place Android Binary XML (AXML) patcher for AndroidManifest.xml.
 *
 * Modifies integer/boolean attribute values directly inside RES_XML_START_ELEMENT
 * chunks without altering the string pool or chunk layout, so patched manifests
 * remain 100% valid across all Android versions.
 */
object AxmlPatcher {
    private const val RES_XML_TYPE = 0x0003
    private const val RES_XML_RESOURCE_MAP_TYPE = 0x0180
    private const val RES_XML_START_ELEMENT_TYPE = 0x0102

    private const val ATTR_TARGET_SDK_VERSION = 0x01010270
    private const val ATTR_EXTRACT_NATIVE_LIBS = 0x010104ea

    private const val TYPE_INT_DEC = 0x10
    private const val TYPE_INT_HEX = 0x11
    private const val TYPE_INT_BOOLEAN = 0x12

    /**
     * Patches [axml] so legacy apps bypass Android 14+ targetSdk install blocks
     * (bumping targetSdkVersion to [minTargetSdk], default 28) and ensure
     * extractNativeLibs is enabled if present.
     */
    fun patch(axml: ByteArray, minTargetSdk: Int = 28): AxmlPatchResult {
        val out = axml.copyOf()
        val bb = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN)
        if (out.size < 8) return AxmlPatchResult(out, null, null, emptyList())
        val rootType = bb.getShort(0).toInt() and 0xffff
        if (rootType != RES_XML_TYPE) return AxmlPatchResult(out, null, null, emptyList())

        val headerSize = bb.getShort(2).toInt() and 0xffff
        val totalSize = bb.getInt(4).coerceAtMost(out.size)

        var resourceIds = IntArray(0)
        var oldTargetSdk: Int? = null
        var newTargetSdk: Int? = null
        val changes = mutableListOf<String>()

        var pos = headerSize
        while (pos + 8 <= totalSize) {
            val type = bb.getShort(pos).toInt() and 0xffff
            val chunkHdrSz = bb.getShort(pos + 2).toInt() and 0xffff
            val chunkSz = bb.getInt(pos + 4)
            if (chunkSz < 8 || pos + chunkSz > totalSize) break

            when (type) {
                RES_XML_RESOURCE_MAP_TYPE -> {
                    val count = (chunkSz - chunkHdrSz) / 4
                    resourceIds = IntArray(count) { i -> bb.getInt(pos + chunkHdrSz + i * 4) }
                }
                RES_XML_START_ELEMENT_TYPE -> {
                    // ResXMLTree_attrExt starts at pos + chunkHdrSz (size 20 bytes before attributes)
                    val extOff = pos + chunkHdrSz
                    if (extOff + 20 <= pos + chunkSz) {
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
                            }
                        }
                    }
                }
            }
            pos += chunkSz
        }
        return AxmlPatchResult(out, oldTargetSdk, newTargetSdk, changes)
    }
}
