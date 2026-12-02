// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.ui

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import dev.olddog.app.rom.RomCatalog
import dev.olddog.app.rom.RomEntry
import dev.olddog.app.rom.RomState
import dev.olddog.app.rom.RomStore
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

data class RomListState(
    val official: List<RomEntry> = emptyList(),
    val custom: List<RomEntry> = emptyList(),
    val states: Map<String, RomState> = emptyMap(),
    val bytesFree: Long = 0,
    val message: String? = null,
)

class RomViewModel(app: Application) : AndroidViewModel(app) {
    private val store = RomStore(app)
    private val verifying = mutableSetOf<String>()
    private val unpacking = mutableSetOf<String>()

    private val _state = MutableStateFlow(RomListState())
    val state: StateFlow<RomListState> = _state.asStateFlow()

    init {
        _state.value = RomListState(official = store.catalog().sortedByDescending { it.api ?: 0 })
        viewModelScope.launch {
            while (isActive) {
                refresh()
                delay(1000)
            }
        }
    }

    private fun all() = _state.value.official + _state.value.custom

    private fun refresh() {
        val custom = store.customRoms()
        val states = (all().filter { !it.custom } + custom).associate { rom ->
            val s = store.state(rom)
            // A finished download with a checksum gets hashed once, in the background.
            if (s is RomState.Verifying && s.done == 0L && verifying.add(rom.id)) startVerify(rom)
            val prev = _state.value.states[rom.id]
            val active = when {
                prev is RomState.Verifying && rom.id in verifying -> prev
                prev is RomState.Unpacking && rom.id in unpacking -> prev
                else -> s
            }
            rom.id to active
        }
        _state.update { it.copy(custom = custom, states = states, bytesFree = store.bytesFree()) }
    }

    private fun startVerify(rom: RomEntry) = viewModelScope.launch {
        val result = store.verify(rom) { done, total ->
            _state.update { it.copy(states = it.states + (rom.id to RomState.Verifying(done, total))) }
        }
        verifying.remove(rom.id)
        _state.update { it.copy(states = it.states + (rom.id to result)) }
    }

    /** Unpacks the ROM into a container rootfs if needed, then invokes [onLaunch] with the rootfs dir. */
    fun boot(rom: RomEntry, onLaunch: (java.io.File) -> Unit) {
        if (!unpacking.add(rom.id)) return
        viewModelScope.launch {
            try {
                val rootfs = store.unpack(rom) { stage, done, total ->
                    _state.update { it.copy(states = it.states + (rom.id to RomState.Unpacking(stage, done, total))) }
                }
                unpacking.remove(rom.id)
                refresh()
                onLaunch(rootfs)
            } catch (t: Throwable) {
                unpacking.remove(rom.id)
                _state.update {
                    it.copy(
                        message = "Failed to unpack ${rom.name}: ${t.message}",
                        states = it.states + (rom.id to store.state(rom)),
                    )
                }
            }
        }
    }

    fun download(rom: RomEntry) {
        store.start(rom)?.let { msg -> _state.update { it.copy(message = msg) } }
        refresh()
    }

    fun cancel(rom: RomEntry) { store.cancel(rom); refresh() }
    fun delete(rom: RomEntry) { store.delete(rom); refresh() }
    fun removeCustom(rom: RomEntry) { store.removeCustom(rom); refresh() }

    /** Returns an error message, or null when the ROM was added. */
    fun addCustom(name: String, url: String, sha256: String, android: String): String? {
        RomCatalog.validateCustom(name, url, sha256)?.let { return it }
        store.addCustom(RomCatalog.custom(name, url, sha256, android))
        refresh()
        return null
    }

    fun clearMessage() = _state.update { it.copy(message = null) }
}
