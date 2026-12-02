// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.ui

import android.app.Application
import android.content.pm.PackageInstaller
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import dev.olddog.app.compat.ApkInspector
import dev.olddog.app.compat.CompatReport
import dev.olddog.app.compat.CompatRules
import dev.olddog.app.compat.DeviceProfile
import dev.olddog.app.repackage.ApkRepackager
import dev.olddog.app.repackage.RepackageResult
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

sealed interface CheckState {
    data object Idle : CheckState
    data object Working : CheckState
    data class Done(
        val report: CompatReport,
        val cachedSourceApk: File,
        val repackaging: Boolean = false,
        val installing: Boolean = false,
        val repackaged: RepackageResult? = null,
        val installMessage: String? = null,
        val installSucceeded: Boolean = false,
        val repackageError: String? = null,
    ) : CheckState
    data class Failed(val message: String) : CheckState
}

class HomeViewModel(private val app: Application) : AndroidViewModel(app) {
    private val inspector = ApkInspector(app)
    val device: DeviceProfile = inspector.deviceProfile()

    private val _state = MutableStateFlow<CheckState>(CheckState.Idle)
    val state: StateFlow<CheckState> = _state.asStateFlow()

    fun check(uri: Uri) {
        _state.value = CheckState.Working
        viewModelScope.launch {
            val cached = File(app.cacheDir, "picked_source.apk")
            _state.value = runCatching { inspector.inspectAndCache(uri, cached) }
                .map { CheckState.Done(CompatRules.evaluate(it, device), cachedSourceApk = cached) }
                .getOrElse { CheckState.Failed(it.message ?: "That file couldn't be read as an APK.") }
        }
    }

    /** Patches AndroidManifest.xml, zipaligns, signs with APK v2, and commits a PackageInstaller session. */
    fun repackageAndInstall(onNeedsUnknownSourcesPermission: () -> Unit) {
        val current = _state.value as? CheckState.Done ?: return
        if (current.repackaging || current.installing) return

        if (!app.packageManager.canRequestPackageInstalls()) {
            _state.value = current.copy(
                repackageError = "Enable 'Allow from this source' for OldDog in Settings, then tap Patch & Install again.",
            )
            onNeedsUnknownSourcesPermission()
            return
        }

        _state.value = current.copy(
            repackaging = true,
            repackageError = null,
            installMessage = null,
            installSucceeded = false,
        )
        viewModelScope.launch {
            val name = current.report.facts.packageName ?: current.report.facts.label ?: "legacy_app"
            val result = runCatching {
                current.repackaged?.takeIf { it.outputApk.exists() }
                    ?: ApkRepackager.repackage(app, current.cachedSourceApk, name)
            }.getOrElse { err ->
                _state.value = current.copy(
                    repackaging = false,
                    repackageError = err.message ?: "Failed to patch APK",
                )
                return@launch
            }

            _state.value = current.copy(
                repackaging = false,
                installing = true,
                repackaged = result,
                installMessage = "Handing patched APK to Android Package Installer…",
            )
            runCatching { ApkRepackager.commitInstallSession(app, result.outputApk) }
                .onFailure { err ->
                    val latest = _state.value as? CheckState.Done ?: return@onFailure
                    _state.value = latest.copy(
                        installing = false,
                        installMessage = null,
                        repackageError = "Installer error: ${err.message ?: err.javaClass.simpleName}",
                    )
                }
        }
    }

    /** Patches the APK (if not already patched) and copies it to a user-chosen destination URI. */
    fun savePatchedApk(destUri: Uri) {
        val current = _state.value as? CheckState.Done ?: return
        if (current.repackaging) return
        _state.value = current.copy(repackaging = true, repackageError = null)
        viewModelScope.launch {
            val name = current.report.facts.packageName ?: current.report.facts.label ?: "legacy_app"
            runCatching {
                val res = current.repackaged?.takeIf { it.outputApk.exists() }
                    ?: ApkRepackager.repackage(app, current.cachedSourceApk, name)
                withContext(Dispatchers.IO) {
                    app.contentResolver.openOutputStream(destUri).use { out ->
                        requireNotNull(out) { "Couldn't open destination file" }
                        res.outputApk.inputStream().use { it.copyTo(out, 128 * 1024) }
                    }
                }
                res
            }.onSuccess { res ->
                _state.value = current.copy(
                    repackaging = false,
                    repackaged = res,
                    installMessage = "Saved patched APK.",
                )
            }.onFailure { err ->
                _state.value = current.copy(
                    repackaging = false,
                    repackageError = err.message ?: "Failed to save patched APK",
                )
            }
        }
    }

    fun onInstallResult(status: Int, rawMessage: String?) {
        val current = _state.value as? CheckState.Done ?: return
        when (status) {
            PackageInstaller.STATUS_SUCCESS -> {
                _state.value = current.copy(
                    installing = false,
                    installSucceeded = true,
                    installMessage = "Installed successfully!",
                    repackageError = null,
                )
            }
            PackageInstaller.STATUS_FAILURE_ABORTED -> {
                _state.value = current.copy(
                    installing = false,
                    installMessage = "Install cancelled.",
                    repackageError = null,
                )
            }
            else -> {
                val friendly = explainInstallFailure(status, rawMessage, current.report)
                _state.value = current.copy(
                    installing = false,
                    installSucceeded = false,
                    installMessage = null,
                    repackageError = friendly,
                )
            }
        }
    }

    private fun explainInstallFailure(status: Int, raw: String?, report: CompatReport): String {
        val msg = raw.orEmpty()
        return when {
            msg.contains("INSTALL_FAILED_NO_MATCHING_ABIS", ignoreCase = true) ->
                "Blocked by phone CPU (INSTALL_FAILED_NO_MATCHING_ABIS): this app only ships 32-bit native libraries " +
                    "(${report.facts.nativeAbis.sorted().joinToString()}), which a 64-bit-only phone cannot install natively. " +
                    "It needs 32-bit translation or a ROM container."
            msg.contains("INSTALL_FAILED_UPDATE_INCOMPATIBLE", ignoreCase = true) ||
                status == PackageInstaller.STATUS_FAILURE_CONFLICT ->
                "An older version of this app is already installed with a different signature. Uninstall it first, then tap Patch & Install again."
            msg.contains("INSTALL_FAILED_DEPRECATED_SDK_VERSION", ignoreCase = true) ->
                "Android still rejected the app's SDK version ($msg)."
            msg.contains("INSTALL_FAILED_INVALID_APK", ignoreCase = true) ||
                status == PackageInstaller.STATUS_FAILURE_INVALID ->
                "Android rejected the APK package: ${msg.ifBlank { "INSTALL_FAILED_INVALID_APK" }}"
            msg.contains("INSTALL_FAILED_INSUFFICIENT_STORAGE", ignoreCase = true) ||
                status == PackageInstaller.STATUS_FAILURE_STORAGE ->
                "Not enough free storage on this phone to install the app."
            msg.isNotBlank() -> "Install failed: $msg"
            else -> "Install failed (PackageInstaller status $status)."
        }
    }

    fun reset() {
        File(app.cacheDir, "picked_source.apk").delete()
        _state.value = CheckState.Idle
    }
}
