package dev.olddog.app.ui

import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import dev.olddog.app.compat.ApkInspector
import dev.olddog.app.compat.CompatReport
import dev.olddog.app.compat.CompatRules
import dev.olddog.app.compat.DeviceProfile
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

sealed interface CheckState {
    data object Idle : CheckState
    data object Working : CheckState
    data class Done(val report: CompatReport) : CheckState
    data class Failed(val message: String) : CheckState
}

class HomeViewModel(app: Application) : AndroidViewModel(app) {
    private val inspector = ApkInspector(app)
    val device: DeviceProfile = inspector.deviceProfile()

    private val _state = MutableStateFlow<CheckState>(CheckState.Idle)
    val state: StateFlow<CheckState> = _state.asStateFlow()

    fun check(uri: Uri) {
        _state.value = CheckState.Working
        viewModelScope.launch {
            _state.value = runCatching { inspector.inspect(uri) }
                .map { CheckState.Done(CompatRules.evaluate(it, device)) }
                .getOrElse { CheckState.Failed(it.message ?: "That file couldn't be read as an APK.") }
        }
    }

    fun reset() { _state.value = CheckState.Idle }
}
