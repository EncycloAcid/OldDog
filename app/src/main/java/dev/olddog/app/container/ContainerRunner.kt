// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.container

import android.content.Context
import java.io.File
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update

data class BootServicesState(
    val properties: Boolean = false,
    val binder: Boolean = false,
    val display: Boolean = false,
    val serviceManager: Boolean = false,
    val surfaceFlinger: Boolean = false,
    val androidInit: Boolean = false,
)

/**
 * Launches and supervises the OldDog native container engine (olddog-init,
 * olddog-box, olddog-binderd, olddog-display, gralloc/hwcomposer HALs)
 * packaged in nativeLibraryDir.
 */
class ContainerRunner(
    private val context: Context,
    private val rootfsDir: File,
) {
    private val _logs = MutableStateFlow<List<String>>(emptyList())
    val logs: StateFlow<List<String>> = _logs.asStateFlow()

    private val _status = MutableStateFlow("Starting container…")
    val status: StateFlow<String> = _status.asStateFlow()

    private val _services = MutableStateFlow(BootServicesState())
    val services: StateFlow<BootServicesState> = _services.asStateFlow()

    private var process: Process? = null
    private var readerThread: Thread? = null

    fun start() {
        val libDir = File(context.applicationInfo.nativeLibraryDir)
        val initBin = File(libDir, "libolddog_init.so")
        val boxBin = File(libDir, "libolddog_box.so")
        val binderdBin = File(libDir, "libolddog_binderd.so")
        val displayBin = File(libDir, "libolddog_display.so")

        val missing = listOf(initBin, boxBin, binderdBin, displayBin).filter { !it.exists() }
        if (missing.isNotEmpty()) {
            val msg = "Missing container binaries in ${libDir.absolutePath}: ${missing.joinToString { it.name }}"
            appendLog(msg)
            _status.value = "Error: ARM64 device required"
            return
        }

        installGraphicsHals(libDir)

        // Match the phone's exact aspect ratio (clamped to 720px short edge for crisp, fast compositing).
        val dm = context.resources.displayMetrics
        val rawW = dm.widthPixels.coerceAtLeast(360)
        val rawH = dm.heightPixels.coerceAtLeast(640)
        val scale = if (minOf(rawW, rawH) > 720) 720f / minOf(rawW, rawH) else 1f
        val fbW = ((rawW * scale).toInt() and 0x7ffffff0).coerceAtLeast(360)
        val fbH = ((rawH * scale).toInt() and 0x7ffffff0).coerceAtLeast(640)
        val fbDpi = (dm.densityDpi * scale).toInt().coerceIn(160, 480)

        val cmd = listOf(
            initBin.absolutePath,
            "--root", rootfsDir.absolutePath,
            "--box", boxBin.absolutePath,
            "--binderd", binderdBin.absolutePath,
            "--display", displayBin.absolutePath,
            "--width", fbW.toString(),
            "--height", fbH.toString(),
            "--dpi", fbDpi.toString(),
        )
        appendLog("Launching container in ${rootfsDir.name} (${fbW}x${fbH} @ ${fbDpi}dpi)…")

        try {
            val proc = ProcessBuilder(cmd)
                .directory(rootfsDir)
                .redirectErrorStream(true)
                .start()
            process = proc
            _status.value = "Booting container…"

            readerThread = Thread({
                try {
                    proc.inputStream.bufferedReader().forEachLine { line ->
                        appendLog(line)
                        updateServiceState(line)
                    }
                    val code = proc.waitFor()
                    appendLog("[olddog] container exited with code $code")
                    _status.value = "Stopped (exit $code)"
                } catch (_: Throwable) {
                    _status.value = "Stopped"
                }
            }, "olddog-container-log").apply {
                isDaemon = true
                start()
            }
        } catch (t: Throwable) {
            appendLog("Failed to start container: ${t.message}")
            _status.value = "Failed to start"
        }
    }

    private fun updateServiceState(line: String) {
        when {
            line.contains("property service listening") ||
                line.contains("Created socket '/dev/socket/property_service'") -> {
                _services.update { it.copy(properties = true) }
                _status.value = "Properties ready"
            }
            line.contains("binder daemons ready") -> {
                _services.update { it.copy(binder = true) }
                _status.value = "Binder ready"
            }
            line.contains("display/input bridge started") -> {
                _services.update { it.copy(display = true) }
                _status.value = "Display & Input ready"
            }
            line.contains("started: /system/bin/servicemanager") ||
                line.contains("starting service 'servicemanager'") -> {
                _services.update { it.copy(serviceManager = true) }
                _status.value = "ServiceManager online"
            }
            line.contains("starting service 'vold'") -> {
                _status.value = "Starting storage & APEX services…"
            }
            line.contains("starting service 'netd'") -> {
                _status.value = "Starting networking & runtime…"
            }
            line.contains("starting service 'zygote'") -> {
                _status.value = "Booting Android runtime (Zygote)…"
            }
            line.contains("started: /system/bin/surfaceflinger") ||
                line.contains("starting service 'surfaceflinger'") -> {
                _services.update { it.copy(surfaceFlinger = true) }
                _status.value = "Starting SurfaceFlinger & SystemServer…"
            }
            line.contains("starting service 'bootanim'") -> {
                _status.value = "Starting Android UI…"
            }
            line.contains("starting Android init") ||
                line.contains("init second stage started") -> {
                _services.update { it.copy(androidInit = true) }
                _status.value = "Android init running"
            }
        }
    }

    fun stop() {
        process?.destroy()
        process = null
        readerThread?.interrupt()
        readerThread = null
        _status.value = "Stopped"
    }

    private fun installGraphicsHals(libDir: File) {
        val hals = listOf(
            "libgralloc_olddog.so" to "gralloc.olddog.so",
            "libhwcomposer_olddog.so" to "hwcomposer.olddog.so",
        )
        val hwTargets = listOf(File(rootfsDir, "vendor/lib64/hw"), File(rootfsDir, "system/lib64/hw"))
        for ((srcName, dstName) in hals) {
            val src = File(libDir, srcName)
            if (!src.exists()) continue
            for (dir in hwTargets) {
                dir.mkdirs()
                runCatching { src.copyTo(File(dir, dstName), overwrite = true) }
            }
        }

        // Install OldDog freestanding EGL/GLESv2 driver so SurfaceFlinger & ZygoteInit preloadOpenGL work.
        val glesSrc = File(libDir, "libGLES_olddog.so")
        if (glesSrc.exists()) {
            val eglTargets = listOf(File(rootfsDir, "system/lib64/egl"), File(rootfsDir, "vendor/lib64/egl"))
            for (dir in eglTargets) {
                dir.mkdirs()
                runCatching { glesSrc.copyTo(File(dir, "libGLES_olddog.so"), overwrite = true) }
            }
        }
    }

    private fun appendLog(line: String) {
        _logs.update { prev ->
            if (prev.size >= 500) prev.drop(prev.size - 499) + line else prev + line
        }
    }
}
