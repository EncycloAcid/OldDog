// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.repackage

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.math.BigInteger
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.PrivateKey
import java.security.Signature
import java.security.spec.PKCS8EncodedKeySpec
import java.text.SimpleDateFormat
import java.util.Calendar
import java.util.Date
import java.util.Locale
import java.util.TimeZone

/**
 * Pure-Kotlin streaming APK Signature Scheme v2 signer (no BouncyCastle or apksig dependency).
 *
 * Generates and persists a local 2048-bit RSA keypair + RFC 5280-compliant self-signed X.509v3
 * certificate, computes 1 MiB chunked SHA-256 ZIP digests by streaming from disk (safe for
 * multi-hundred-MB APKs), and inserts the APK Signing Block right before the ZIP Central Directory.
 */
object ApkSigner {
    private const val APK_SIG_BLOCK_ID_V2 = 0x7109871a
    private const val SIG_ALG_RSA_PKCS1_V1_5_SHA256 = 0x0103
    private const val CHUNK_SIZE = 1024 * 1024
    private val APK_SIG_BLOCK_MAGIC = "APK Sig Block 42".toByteArray(Charsets.US_ASCII)

    data class SigningIdentity(
        val privateKey: PrivateKey,
        val publicKeyDer: ByteArray,
        val certDer: ByteArray,
    )

    /** Loads or creates a persistent local RSA-2048 signing identity in [storeDir]. */
    fun loadOrCreateIdentity(storeDir: File): SigningIdentity {
        storeDir.mkdirs()
        val privFile = File(storeDir, "olddog_key_v2.pk8")
        val pubFile = File(storeDir, "olddog_key_v2.spki")
        val certFile = File(storeDir, "olddog_cert_v2.der")

        if (privFile.exists() && pubFile.exists() && certFile.exists()) {
            val kf = KeyFactory.getInstance("RSA")
            val priv = kf.generatePrivate(PKCS8EncodedKeySpec(privFile.readBytes()))
            return SigningIdentity(priv, pubFile.readBytes(), certFile.readBytes())
        }

        val kpg = KeyPairGenerator.getInstance("RSA").apply { initialize(2048) }
        val kp = kpg.generateKeyPair()
        val certDer = buildSelfSignedCertDer(kp)
        val pubDer = kp.public.encoded
        privFile.writeBytes(kp.private.encoded)
        pubFile.writeBytes(pubDer)
        certFile.writeBytes(certDer)
        return SigningIdentity(kp.private, pubDer, certDer)
    }

    /** Applies an APK Signature Scheme v2 block to [apkFile] using streaming I/O. */
    fun signV2(apkFile: File, id: SigningIdentity) {
        val fileLen = apkFile.length()
        require(fileLen >= 22) { "Invalid ZIP: file too small ($fileLen bytes)" }

        val tailLen = minOf(fileLen, 65557L).toInt()
        val tailStart = fileLen - tailLen
        val tail = ByteArray(tailLen)

        val eocdOff: Long
        val cdOff: Long
        val cdSize: Long
        val eocdBytes: ByteArray
        val digest: ByteArray

        RandomAccessFile(apkFile, "r").use { raf ->
            raf.seek(tailStart)
            raf.readFully(tail)
            val relEocd = findEocdOffset(tail)
            require(relEocd >= 0) { "Invalid ZIP: EOCD not found" }
            eocdOff = tailStart + relEocd
            eocdBytes = tail.copyOfRange(relEocd, tailLen)

            val eocdBb = ByteBuffer.wrap(eocdBytes).order(ByteOrder.LITTLE_ENDIAN)
            cdSize = eocdBb.getInt(12).toLong() and 0xffffffffL
            cdOff = eocdBb.getInt(16).toLong() and 0xffffffffL
            require(cdOff >= 0 && cdOff + cdSize <= eocdOff) { "Invalid ZIP Central Directory bounds" }

            // Per APK Signature Scheme v2, EOCD's CD offset equals section 1 size (cdOff) during digest.
            digest = computeV2DigestStreaming(raf, cdOff, eocdOff, eocdBytes)
        }

        val signedData = buildSignedData(digest, id.certDer)
        val signatureBytes = Signature.getInstance("SHA256withRSA").run {
            initSign(id.privateKey)
            update(signedData)
            sign()
        }
        val signerBlock = buildSignerBlock(signedData, signatureBytes, id.publicKeyDer)
        val v2Value = lengthPrefixed(lengthPrefixed(signerBlock))
        val signingBlock = buildApkSigningBlock(v2Value)

        // Update EOCD Central Directory offset to account for inserted signing block.
        val newEocd = eocdBytes.copyOf()
        ByteBuffer.wrap(newEocd).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(16, (cdOff + signingBlock.size).toInt())

        val tmpFile = File(apkFile.parentFile ?: File("."), "${apkFile.name}.signing")
        try {
            RandomAccessFile(apkFile, "r").use { raf ->
                FileOutputStream(tmpFile).use { fos ->
                    copyRange(raf, 0L, cdOff, fos)
                    fos.write(signingBlock)
                    copyRange(raf, cdOff, eocdOff - cdOff, fos)
                    fos.write(newEocd)
                }
            }
            if (!tmpFile.renameTo(apkFile)) {
                tmpFile.copyTo(apkFile, overwrite = true)
                tmpFile.delete()
            }
        } catch (t: Throwable) {
            tmpFile.delete()
            throw t
        }
    }

    private fun computeV2DigestStreaming(
        raf: RandomAccessFile,
        cdOff: Long,
        eocdOff: Long,
        eocdBytes: ByteArray,
    ): ByteArray {
        val chunkDigests = mutableListOf<ByteArray>()
        val ioBuf = ByteArray(128 * 1024)

        fun hashRange(start: Long, length: Long) {
            var remaining = length
            raf.seek(start)
            while (remaining > 0L) {
                val chunkLen = minOf(CHUNK_SIZE.toLong(), remaining).toInt()
                val md = MessageDigest.getInstance("SHA-256")
                val prefix = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                    .put(0xa5.toByte())
                    .putInt(chunkLen)
                    .array()
                md.update(prefix)
                var leftInChunk = chunkLen
                while (leftInChunk > 0) {
                    val n = raf.read(ioBuf, 0, minOf(ioBuf.size, leftInChunk))
                    require(n > 0) { "Unexpected EOF while hashing APK" }
                    md.update(ioBuf, 0, n)
                    leftInChunk -= n
                }
                chunkDigests.add(md.digest())
                remaining -= chunkLen
            }
        }

        fun hashBytes(data: ByteArray) {
            var off = 0
            while (off < data.size) {
                val len = minOf(CHUNK_SIZE, data.size - off)
                val md = MessageDigest.getInstance("SHA-256")
                val prefix = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                    .put(0xa5.toByte())
                    .putInt(len)
                    .array()
                md.update(prefix)
                md.update(data, off, len)
                chunkDigests.add(md.digest())
                off += len
            }
        }

        hashRange(0L, cdOff)
        hashRange(cdOff, eocdOff - cdOff)
        hashBytes(eocdBytes)

        val topMd = MessageDigest.getInstance("SHA-256")
        val topPrefix = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
            .put(0x5a.toByte())
            .putInt(chunkDigests.size)
            .array()
        topMd.update(topPrefix)
        for (d in chunkDigests) topMd.update(d)
        return topMd.digest()
    }

    private fun copyRange(raf: RandomAccessFile, start: Long, length: Long, fos: FileOutputStream) {
        val buf = ByteArray(128 * 1024)
        var remaining = length
        raf.seek(start)
        while (remaining > 0L) {
            val n = raf.read(buf, 0, minOf(buf.size.toLong(), remaining).toInt())
            require(n > 0) { "Unexpected EOF while writing signed APK" }
            fos.write(buf, 0, n)
            remaining -= n
        }
    }

    private fun buildSignedData(digest: ByteArray, certDer: ByteArray): ByteArray {
        val digestEntry = ByteArrayOutputStream().apply {
            write(u32le(SIG_ALG_RSA_PKCS1_V1_5_SHA256))
            write(lengthPrefixed(digest))
        }.toByteArray()
        val digests = lengthPrefixed(lengthPrefixed(digestEntry))
        val certs = lengthPrefixed(lengthPrefixed(certDer))
        val attrs = lengthPrefixed(ByteArray(0))
        return ByteArrayOutputStream().apply {
            write(digests)
            write(certs)
            write(attrs)
        }.toByteArray()
    }

    private fun buildSignerBlock(signedData: ByteArray, sigBytes: ByteArray, pubKeyDer: ByteArray): ByteArray {
        val sigEntry = ByteArrayOutputStream().apply {
            write(u32le(SIG_ALG_RSA_PKCS1_V1_5_SHA256))
            write(lengthPrefixed(sigBytes))
        }.toByteArray()
        return ByteArrayOutputStream().apply {
            write(lengthPrefixed(signedData))
            write(lengthPrefixed(lengthPrefixed(sigEntry)))
            write(lengthPrefixed(pubKeyDer))
        }.toByteArray()
    }

    private fun buildApkSigningBlock(v2Value: ByteArray): ByteArray {
        val pairLen = 4L + v2Value.size.toLong()
        val blockSizeField = 8L + pairLen + 8L + 16L
        return ByteArrayOutputStream().apply {
            write(u64le(blockSizeField))
            write(u64le(pairLen))
            write(u32le(APK_SIG_BLOCK_ID_V2))
            write(v2Value)
            write(u64le(blockSizeField))
            write(APK_SIG_BLOCK_MAGIC)
        }.toByteArray()
    }

    private fun findEocdOffset(bytes: ByteArray): Int {
        val min = (bytes.size - 65557).coerceAtLeast(0)
        for (i in bytes.size - 22 downTo min) {
            if (bytes[i] == 0x50.toByte() && bytes[i + 1] == 0x4b.toByte() &&
                bytes[i + 2] == 0x05.toByte() && bytes[i + 3] == 0x06.toByte()
            ) {
                val commentLen = ((bytes[i + 20].toInt() and 0xff) or ((bytes[i + 21].toInt() and 0xff) shl 8))
                if (i + 22 + commentLen == bytes.size) return i
            }
        }
        return -1
    }

    private fun u32le(v: Int): ByteArray = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
    private fun u64le(v: Long): ByteArray = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(v).array()
    private fun lengthPrefixed(data: ByteArray): ByteArray =
        ByteArrayOutputStream(4 + data.size).apply { write(u32le(data.size)); write(data) }.toByteArray()

    // ---- Minimal RFC 5280 ASN.1 DER X.509v3 self-signed certificate builder --

    private fun buildSelfSignedCertDer(kp: KeyPair): ByteArray {
        val sha256WithRsaOid = derSeq(
            derOid(intArrayOf(1, 2, 840, 113549, 1, 1, 11)),
            byteArrayOf(0x05, 0x00), // NULL
        )
        val cnAttr = derSeq(
            derOid(intArrayOf(2, 5, 4, 3)),
            derUtf8("OldDog Local Signer"),
        )
        val name = derSeq(derSet(cnAttr))
        val now = System.currentTimeMillis()
        val notBefore = derTime(Date(now - 86_400_000L))
        // 20-year validity; uses GeneralizedTime automatically if year >= 2050 per RFC 5280.
        val notAfter = derTime(Date(now + 20L * 365 * 86_400_000L))
        val validity = derSeq(notBefore, notAfter)

        val tbs = derSeq(
            derExplicit(0, derInt(BigInteger.valueOf(2))), // v3
            derInt(BigInteger.valueOf(now and 0x7fffffffL).max(BigInteger.ONE)),
            sha256WithRsaOid,
            name,
            validity,
            name,
            kp.public.encoded,
        )
        val sig = Signature.getInstance("SHA256withRSA").run {
            initSign(kp.private)
            update(tbs)
            sign()
        }
        return derSeq(tbs, sha256WithRsaOid, derBitString(sig))
    }

    private fun derTlv(tag: Int, content: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(tag)
        val len = content.size
        when {
            len < 128 -> out.write(len)
            len < 256 -> { out.write(0x81); out.write(len) }
            else -> { out.write(0x82); out.write((len ushr 8) and 0xff); out.write(len and 0xff) }
        }
        out.write(content)
        return out.toByteArray()
    }

    private fun derSeq(vararg parts: ByteArray): ByteArray {
        val body = ByteArrayOutputStream().apply { for (p in parts) write(p) }.toByteArray()
        return derTlv(0x30, body)
    }

    private fun derSet(vararg parts: ByteArray): ByteArray {
        val body = ByteArrayOutputStream().apply { for (p in parts) write(p) }.toByteArray()
        return derTlv(0x31, body)
    }

    private fun derExplicit(tagNum: Int, inner: ByteArray): ByteArray = derTlv(0xa0 or tagNum, inner)
    private fun derInt(v: BigInteger): ByteArray = derTlv(0x02, v.toByteArray())
    private fun derUtf8(s: String): ByteArray = derTlv(0x0c, s.toByteArray(Charsets.UTF_8))

    private fun derBitString(bytes: ByteArray): ByteArray =
        derTlv(0x03, ByteArray(bytes.size + 1).also { bytes.copyInto(it, 1) })

    /** Emits ASN.1 UTCTime (0x17) for 1950-2049 and GeneralizedTime (0x18) for >= 2050 per RFC 5280. */
    private fun derTime(d: Date): ByteArray {
        val tz = TimeZone.getTimeZone("UTC")
        val cal = Calendar.getInstance(tz).apply { time = d }
        val year = cal.get(Calendar.YEAR)
        return if (year in 1950..2049) {
            val fmt = SimpleDateFormat("yyMMddHHmmss'Z'", Locale.US).apply { timeZone = tz }
            derTlv(0x17, fmt.format(d).toByteArray(Charsets.US_ASCII))
        } else {
            val fmt = SimpleDateFormat("yyyyMMddHHmmss'Z'", Locale.US).apply { timeZone = tz }
            derTlv(0x18, fmt.format(d).toByteArray(Charsets.US_ASCII))
        }
    }

    private fun derOid(nodes: IntArray): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(nodes[0] * 40 + nodes[1])
        for (i in 2 until nodes.size) {
            var v = nodes[i]
            val enc = ByteArrayOutputStream()
            enc.write(v and 0x7f)
            v = v ushr 7
            while (v > 0) {
                enc.write((v and 0x7f) or 0x80)
                v = v ushr 7
            }
            val b = enc.toByteArray()
            for (j in b.size - 1 downTo 0) out.write(b[j].toInt())
        }
        return derTlv(0x06, out.toByteArray())
    }
}
