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

        val cmd = listOf(
            initBin.absolutePath,
            "--root", rootfsDir.absolutePath,
            "--box", boxBin.absolutePath,
            "--binderd", binderdBin.absolutePath,
            "--display", displayBin.absolutePath,
        )
        appendLog("Launching container in ${rootfsDir.name}…")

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
            line.contains("property service listening") -> {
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
            line.contains("started: /system/bin/servicemanager") -> {
                _services.update { it.copy(serviceManager = true) }
            }
            line.contains("started: /system/bin/surfaceflinger") -> {
                _services.update { it.copy(surfaceFlinger = true) }
                _status.value = "Starting SurfaceFlinger…"
            }
            line.contains("starting Android init") -> {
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
        val targets = listOf(File(rootfsDir, "vendor/lib64/hw"), File(rootfsDir, "system/lib64/hw"))
        for ((srcName, dstName) in hals) {
            val src = File(libDir, srcName)
            if (!src.exists()) continue
            for (dir in targets) {
                dir.mkdirs()
                val dst = File(dir, dstName)
                runCatching { src.copyTo(dst, overwrite = true) }
            }
        }
    }

    private fun appendLog(line: String) {
        _logs.update { prev ->
            if (prev.size >= 500) prev.drop(prev.size - 499) + line else prev + line
        }
    }
}
