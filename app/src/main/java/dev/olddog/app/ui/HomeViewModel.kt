// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.ui

import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import dev.olddog.app.compat.ApkInspector
import dev.olddog.app.compat.CompatReport
import dev.olddog.app.compat.CompatRules
import dev.olddog.app.compat.DeviceProfile
import dev.olddog.app.repackage.ApkRepackager
import dev.olddog.app.repackage.RepackageResult
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

sealed interface CheckState {
    data object Idle : CheckState
    data object Working : CheckState
    data class Done(
        val report: CompatReport,
        val sourceUri: Uri,
        val repackaging: Boolean = false,
        val repackaged: RepackageResult? = null,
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
            _state.value = runCatching { inspector.inspect(uri) }
                .map { CheckState.Done(CompatRules.evaluate(it, device), sourceUri = uri) }
                .getOrElse { CheckState.Failed(it.message ?: "That file couldn't be read as an APK.") }
        }
    }

    /** Patches AndroidManifest.xml, re-signs with APK v2, and invokes [onInstall] with the ready APK. */
    fun repackageAndInstall(onInstall: (RepackageResult) -> Unit) {
        val current = _state.value as? CheckState.Done ?: return
        if (current.repackaging) return
        _state.value = current.copy(repackaging = true, repackageError = null)
        viewModelScope.launch {
            val name = current.report.facts.packageName ?: current.report.facts.label ?: "legacy_app"
            runCatching { ApkRepackager.repackage(app, current.sourceUri, name) }
                .onSuccess { result ->
                    _state.value = current.copy(repackaging = false, repackaged = result)
                    onInstall(result)
                }
                .onFailure { err ->
                    _state.value = current.copy(
                        repackaging = false,
                        repackageError = err.message ?: "Failed to patch APK",
                    )
                }
        }
    }

    fun reset() { _state.value = CheckState.Idle }
}
