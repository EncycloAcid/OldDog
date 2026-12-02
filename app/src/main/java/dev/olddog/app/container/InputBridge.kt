// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.container

import android.net.LocalSocket
import android.net.LocalSocketAddress
import android.view.MotionEvent
import java.io.File
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Sends touch (multi-touch MotionEvent) and hardware/navigation key events
 * from the Android app's window into the container over
 * <rootfs>/dev/socket/olddog_input using the 16-byte od_input_event wire format.
 */
class InputBridge(private val rootfsDir: File) {
    private val running = AtomicBoolean(false)
    private val queue = LinkedBlockingQueue<ByteArray>(512)
    private var thread: Thread? = null

    fun start() {
        if (!running.compareAndSet(false, true)) return
        thread = Thread(::writerLoop, "olddog-input-bridge").apply {
            isDaemon = true
            start()
        }
    }

    fun stop() {
        running.set(false)
        thread?.interrupt()
        thread = null
        queue.clear()
    }

    /** Translates an Android MotionEvent into container EV_ABS/EV_KEY/EV_SYN packets. */
    fun onTouch(ev: MotionEvent, viewW: Int, viewH: Int, fbW: Int, fbH: Int) {
        if (viewW <= 0 || viewH <= 0 || fbW <= 0 || fbH <= 0) return
        val ts = System.nanoTime()

        // Match DisplayBridge's aspect-ratio-preserving fitRect mapping.
        val scale = minOf(viewW.toFloat() / fbW, viewH.toFloat() / fbH)
        val outW = fbW * scale
        val outH = fbH * scale
        val left = (viewW - outW) / 2f
        val top = (viewH - outH) / 2f

        fun mapX(rawX: Float): Int = (((rawX - left) / scale).toInt()).coerceIn(0, fbW - 1)
        fun mapY(rawY: Float): Int = (((rawY - top) / scale).toInt()).coerceIn(0, fbH - 1)

        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val idx = ev.actionIndex
                val id = ev.getPointerId(idx)
                enqueue(ts, EV_ABS, ABS_MT_SLOT, id)
                enqueue(ts, EV_ABS, ABS_MT_TRACKING_ID, id)
                enqueue(ts, EV_ABS, ABS_MT_POSITION_X, mapX(ev.getX(idx)))
                enqueue(ts, EV_ABS, ABS_MT_POSITION_Y, mapY(ev.getY(idx)))
                if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
                    enqueue(ts, EV_KEY, BTN_TOUCH, 1)
                }
                enqueue(ts, EV_SYN, SYN_REPORT, 0)
            }
            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until ev.pointerCount) {
                    val id = ev.getPointerId(i)
                    enqueue(ts, EV_ABS, ABS_MT_SLOT, id)
                    enqueue(ts, EV_ABS, ABS_MT_POSITION_X, mapX(ev.getX(i)))
                    enqueue(ts, EV_ABS, ABS_MT_POSITION_Y, mapY(ev.getY(i)))
                }
                enqueue(ts, EV_SYN, SYN_REPORT, 0)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                val idx = ev.actionIndex
                val id = ev.getPointerId(idx)
                enqueue(ts, EV_ABS, ABS_MT_SLOT, id)
                enqueue(ts, EV_ABS, ABS_MT_TRACKING_ID, -1)
                if (ev.actionMasked == MotionEvent.ACTION_UP || ev.actionMasked == MotionEvent.ACTION_CANCEL) {
                    enqueue(ts, EV_KEY, BTN_TOUCH, 0)
                }
                enqueue(ts, EV_SYN, SYN_REPORT, 0)
            }
        }
    }

    /** Sends a press + release key event (e.g., Back, Home, Recents, Power). */
    fun sendKey(linuxKeyCode: Int) {
        val ts = System.nanoTime()
        enqueue(ts, EV_KEY, linuxKeyCode, 1)
        enqueue(ts, EV_SYN, SYN_REPORT, 0)
        enqueue(ts, EV_KEY, linuxKeyCode, 0)
        enqueue(ts, EV_SYN, SYN_REPORT, 0)
    }

    private fun enqueue(tsNs: Long, type: Int, code: Int, value: Int) {
        val packet = ByteArray(16)
        ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN)
            .putLong(tsNs)
            .putShort(type.toShort())
            .putShort(code.toShort())
            .putInt(value)
        if (!queue.offer(packet)) {
            queue.poll()
            queue.offer(packet)
        }
    }

    private fun writerLoop() {
        val sockPath = File(rootfsDir, "dev/socket/olddog_input").absolutePath
        var socket: LocalSocket? = null
        var out: OutputStream? = null

        try {
            while (running.get()) {
                val packet = queue.take()
                if (out == null) {
                    try {
                        val s = LocalSocket(LocalSocket.SOCKET_STREAM)
                        s.connect(LocalSocketAddress(sockPath, LocalSocketAddress.Namespace.FILESYSTEM))
                        socket = s
                        out = s.outputStream
                    } catch (_: Throwable) {
                        continue
                    }
                }
                try {
                    out?.write(packet)
                } catch (_: Throwable) {
                    runCatching { socket?.close() }
                    socket = null
                    out = null
                }
            }
        } catch (_: InterruptedException) {
            // Normal shutdown
        } finally {
            runCatching { socket?.close() }
        }
    }

    companion object {
        const val EV_SYN = 0x00
        const val EV_KEY = 0x01
        const val EV_ABS = 0x03

        const val SYN_REPORT = 0
        const val BTN_TOUCH = 0x14a

        const val KEY_HOME = 102
        const val KEY_POWER = 116
        const val KEY_BACK = 158
        const val KEY_APPSELECT = 580

        const val ABS_MT_SLOT = 0x2f
        const val ABS_MT_POSITION_X = 0x35
        const val ABS_MT_POSITION_Y = 0x36
        const val ABS_MT_TRACKING_ID = 0x39
    }
}
