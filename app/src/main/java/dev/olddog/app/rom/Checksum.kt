// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.rom

import java.io.File
import java.io.InputStream
import java.security.MessageDigest

object Checksum {
    /** Lowercase hex SHA-256 of a stream, reporting progress as bytes are read. */
    fun sha256(input: InputStream, onProgress: (Long) -> Unit = {}): String {
        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(1 shl 20)
        var total = 0L
        while (true) {
            val n = input.read(buf)
            if (n < 0) break
            md.update(buf, 0, n)
            total += n
            onProgress(total)
        }
        return md.digest().joinToString("") { "%02x".format(it) }
    }

    fun sha256(file: File, onProgress: (Long) -> Unit = {}): String = file.inputStream().use { sha256(it, onProgress) }
}
