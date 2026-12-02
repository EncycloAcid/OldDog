// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.container

import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.SurfaceHolder
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.MappedByteBuffer
import java.nio.channels.FileChannel
import java.util.concurrent.atomic.AtomicBoolean
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Renders the container's shared-memory double-buffered RGBA8888 framebuffer
 * (<rootfs>/dev/socket/olddog_fb.raw) onto an Android SurfaceView at up to 60Hz.
 */
class DisplayBridge(private val rootfsDir: File) {
    private val running = AtomicBoolean(false)
    private var thread: Thread? = null

    private val _compositorActive = MutableStateFlow(false)
    val compositorActive: StateFlow<Boolean> = _compositorActive.asStateFlow()

    @Volatile var fbWidth: Int = 540
        private set
    @Volatile var fbHeight: Int = 960
        private set

    fun start(holder: SurfaceHolder) {
        if (!running.compareAndSet(false, true)) return
        thread = Thread({ loop(holder) }, "olddog-display-bridge").apply {
            isDaemon = true
            start()
        }
    }

    fun stop() {
        running.set(false)
        thread?.interrupt()
        thread = null
    }

    private fun loop(holder: SurfaceHolder) {
        val fbFile = File(rootfsDir, "dev/socket/olddog_fb.raw")
        // Wait for olddog-display inside the container to create & initialize the framebuffer.
        while (running.get() && (!fbFile.exists() || fbFile.length() < HEADER_SIZE)) {
            try { Thread.sleep(30) } catch (_: InterruptedException) { return }
        }
        if (!running.get()) return

        var raf: RandomAccessFile? = null
        var bitmap: Bitmap? = null
        val paint = Paint(Paint.FILTER_BITMAP_FLAG)
        try {
            raf = RandomAccessFile(fbFile, "r")
            val channel = raf.channel
            var mapped: MappedByteBuffer = channel.map(FileChannel.MapMode.READ_ONLY, 0, raf.length())
            mapped.order(ByteOrder.LITTLE_ENDIAN)

            var lastSeq = -1L
            var idleTicks = 0
            while (running.get()) {
                val magic = mapped.getInt(0)
                if (magic != FB_MAGIC) {
                    Thread.sleep(20)
                    continue
                }
                val w = mapped.getInt(8)
                val h = mapped.getInt(12)
                val stride = mapped.getInt(16)
                val activeBuf = mapped.getInt(28)
                val seq = mapped.getLong(32)
                val compActive = mapped.getInt(64) != 0
                if (compActive && !_compositorActive.value) {
                    _compositorActive.value = true
                }

                if (w <= 0 || h <= 0 || stride < w * 4) {
                    Thread.sleep(20)
                    continue
                }
                val neededSize = HEADER_SIZE.toLong() + stride.toLong() * h.toLong() * 2L
                if (mapped.capacity() < neededSize && raf.length() >= neededSize) {
                    mapped = channel.map(FileChannel.MapMode.READ_ONLY, 0, raf.length())
                    mapped.order(ByteOrder.LITTLE_ENDIAN)
                }
                fbWidth = w
                fbHeight = h

                if (seq != lastSeq) {
                    lastSeq = seq
                    idleTicks = 0
                    val bmp = bitmap?.takeIf { it.width == w && it.height == h }
                        ?: Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888).also {
                            bitmap?.recycle()
                            bitmap = it
                        }
                    val bufOff = HEADER_SIZE + (activeBuf and 1) * stride * h
                    val slice: ByteBuffer = mapped.duplicate().apply {
                        position(bufOff)
                        limit(bufOff + stride * h)
                    }.slice()
                    bmp.copyPixelsFromBuffer(slice)

                    val canvas = runCatching { holder.lockHardwareCanvas() }.getOrNull() ?: holder.lockCanvas()
                    if (canvas != null) {
                        try {
                            canvas.drawColor(Color.BLACK)
                            val dst = fitRect(w, h, canvas.width, canvas.height)
                            canvas.drawBitmap(bmp, Rect(0, 0, w, h), dst, paint)
                        } finally {
                            holder.unlockCanvasAndPost(canvas)
                        }
                    }
                } else {
                    idleTicks++
                }
                // Adaptive frame pacing: 4ms when animating (up to 120Hz), 14ms when idle.
                Thread.sleep(if (idleTicks < 10) 4L else 14L)
            }
        } catch (_: InterruptedException) {
            // Normal shutdown
        } catch (_: Throwable) {
            // Surface or file closed during teardown
        } finally {
            bitmap?.recycle()
            runCatching { raf?.close() }
        }
    }

    private fun fitRect(srcW: Int, srcH: Int, dstW: Int, dstH: Int): RectF {
        val scale = minOf(dstW.toFloat() / srcW, dstH.toFloat() / srcH)
        val outW = srcW * scale
        val outH = srcH * scale
        val left = (dstW - outW) / 2f
        val top = (dstH - outH) / 2f
        return RectF(left, top, left + outW, top + outH)
    }

    companion object {
        private const val FB_MAGIC = 0x4F444642
        private const val HEADER_SIZE = 4096
    }
}
