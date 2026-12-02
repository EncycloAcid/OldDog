// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExperimentalMaterial3ExpressiveApi
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LargeFlexibleTopAppBar
import androidx.compose.material3.LinearWavyProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dev.olddog.app.RomBootActivity
import dev.olddog.app.rom.RomEntry
import dev.olddog.app.rom.RomState
import dev.olddog.app.rom.formatBytes
import dev.olddog.app.ui.RomViewModel

@OptIn(ExperimentalMaterial3Api::class, ExperimentalMaterial3ExpressiveApi::class)
@Composable
fun RomScreen(vm: RomViewModel) {
    val s by vm.state.collectAsStateWithLifecycle()
    val scroll = TopAppBarDefaults.exitUntilCollapsedScrollBehavior()
    val snackbar = remember { SnackbarHostState() }
    var adding by remember { mutableStateOf(false) }

    LaunchedEffect(s.message) {
        s.message?.let {
            snackbar.showSnackbar(it)
            vm.clearMessage()
        }
    }

    Scaffold(
        modifier = Modifier.nestedScroll(scroll.nestedScrollConnection),
        topBar = {
            LargeFlexibleTopAppBar(
                title = { Text("ROMs") },
                subtitle = { Text("Try Android systems without flashing your phone") },
                scrollBehavior = scroll,
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = { adding = true },
                icon = { Icon(Icons.Filled.Add, contentDescription = null) },
                text = { Text("Add ROM by link") },
            )
        },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        LazyColumn(
            contentPadding = PaddingValues(
                start = 16.dp, end = 16.dp,
                top = padding.calculateTopPadding() + 8.dp,
                bottom = padding.calculateBottomPadding() + 96.dp,
            ),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            item {
                Card(
                    Modifier.fillMaxWidth(),
                    colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer),
                    shape = MaterialTheme.shapes.extraLarge,
                ) {
                    Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text("Rootless Android container", style = MaterialTheme.typography.titleMedium)
                        Text(
                            "OldDog runs generic system images in an unprivileged container on your phone " +
                                "with user-space Binder, system properties, and bridged display/input, so " +
                                "your own system is never touched. Download a ROM and tap Boot to unpack and run it.",
                            style = MaterialTheme.typography.bodyMedium,
                        )
                        Text("${formatBytes(s.bytesFree)} free for ROMs", style = MaterialTheme.typography.labelMedium)
                    }
                }
            }
            if (s.custom.isNotEmpty()) {
                item { SectionTitle("Your ROMs") }
                items(s.custom, key = { it.id }) { rom ->
                    RomCard(rom, s.states[rom.id] ?: RomState.NotDownloaded, vm, onRemove = { vm.removeCustom(rom) })
                }
            }
            item { SectionTitle("Official AOSP system images (Google)") }
            items(s.official, key = { it.id }) { rom ->
                RomCard(rom, s.states[rom.id] ?: RomState.NotDownloaded, vm, onRemove = null)
            }
        }
    }

    if (adding) AddRomDialog(onDismiss = { adding = false }, onAdd = vm::addCustom)
}

@Composable
private fun SectionTitle(text: String) =
    Text(text, style = MaterialTheme.typography.titleMedium, modifier = Modifier.padding(top = 8.dp, start = 4.dp))

@OptIn(ExperimentalMaterial3ExpressiveApi::class)
@Composable
private fun RomCard(rom: RomEntry, state: RomState, vm: RomViewModel, onRemove: (() -> Unit)?) {
    val context = LocalContext.current
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(rom.name, style = MaterialTheme.typography.titleSmall)
                    Text(
                        listOfNotNull(
                            "Android ${rom.android}".takeIf { rom.android != "?" },
                            rom.build.ifBlank { null },
                            rom.arch,
                            rom.size?.let(::formatBytes),
                            rom.source,
                        ).joinToString(" · "),
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                if (onRemove != null) {
                    IconButton(onClick = onRemove) { Icon(Icons.Filled.Delete, contentDescription = "Remove ${rom.name}") }
                }
            }
            when (state) {
                RomState.NotDownloaded -> Button(onClick = { vm.download(rom) }) { Text("Download") }
                RomState.Queued -> Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Waiting to start…", Modifier.weight(1f))
                    TextButton(onClick = { vm.cancel(rom) }) { Text("Cancel") }
                }
                is RomState.Downloading -> {
                    val total = state.total
                    if (total != null && total > 0) {
                        LinearWavyProgressIndicator(progress = { state.downloaded.toFloat() / total }, modifier = Modifier.fillMaxWidth())
                    } else {
                        LinearWavyProgressIndicator(modifier = Modifier.fillMaxWidth())
                    }
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            formatBytes(state.downloaded) + (total?.let { " of " + formatBytes(it) } ?: ""),
                            style = MaterialTheme.typography.bodySmall,
                            modifier = Modifier.weight(1f),
                        )
                        TextButton(onClick = { vm.cancel(rom) }) { Text("Cancel") }
                    }
                }
                is RomState.Verifying -> {
                    LinearWavyProgressIndicator(
                        progress = { if (state.total > 0) state.done.toFloat() / state.total else 0f },
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Text("Checking SHA-256…", style = MaterialTheme.typography.bodySmall)
                }
                is RomState.Unpacking -> {
                    if (state.total > 0) {
                        LinearWavyProgressIndicator(
                            progress = { state.done.toFloat() / state.total },
                            modifier = Modifier.fillMaxWidth(),
                        )
                    } else {
                        LinearWavyProgressIndicator(modifier = Modifier.fillMaxWidth())
                    }
                    Text(state.stage, style = MaterialTheme.typography.bodySmall)
                }
                RomState.Ready -> StatusRow(
                    Icons.Filled.CheckCircle, "Downloaded and verified", ok = true,
                    onBoot = { vm.boot(rom) { rootfs -> context.startActivity(RomBootActivity.intent(context, rom.name, rootfs)) } },
                    onDelete = { vm.delete(rom) },
                )
                RomState.ReadyUnverified -> StatusRow(
                    Icons.Filled.Warning, "Downloaded (unverified)", ok = false,
                    onBoot = { vm.boot(rom) { rootfs -> context.startActivity(RomBootActivity.intent(context, rom.name, rootfs)) } },
                    onDelete = { vm.delete(rom) },
                )
                is RomState.Failed -> Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(state.reason, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                    FilledTonalButton(onClick = { vm.download(rom) }) { Text("Try again") }
                }
            }
        }
    }
}

@Composable
private fun StatusRow(
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    text: String,
    ok: Boolean,
    onBoot: () -> Unit,
    onDelete: () -> Unit,
) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(
                icon, contentDescription = null, modifier = Modifier.size(20.dp),
                tint = if (ok) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.tertiary,
            )
            Spacer(Modifier.size(8.dp))
            Text(text, style = MaterialTheme.typography.bodyMedium, modifier = Modifier.weight(1f))
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            Button(onClick = onBoot) {
                Icon(Icons.Filled.PlayArrow, contentDescription = null, modifier = Modifier.size(18.dp))
                Spacer(Modifier.size(6.dp))
                Text("Boot")
            }
            TextButton(onClick = onDelete) { Text("Delete") }
        }
    }
}

@Composable
private fun AddRomDialog(onDismiss: () -> Unit, onAdd: (String, String, String, String) -> String?) {
    var name by remember { mutableStateOf("") }
    var url by remember { mutableStateOf("") }
    var sha by remember { mutableStateOf("") }
    var android by remember { mutableStateOf("") }
    var error by remember { mutableStateOf<String?>(null) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Add a ROM by link") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    "Use a generic system image (GSI) for arm64. ROMs built for one specific phone " +
                        "include that phone's drivers and won't run in a container.",
                    style = MaterialTheme.typography.bodySmall,
                )
                OutlinedTextField(name, { name = it }, label = { Text("Name") }, singleLine = true)
                OutlinedTextField(url, { url = it }, label = { Text("Download link (https://)") }, singleLine = true)
                OutlinedTextField(android, { android = it }, label = { Text("Android version (optional)") }, singleLine = true)
                OutlinedTextField(sha, { sha = it }, label = { Text("SHA-256 (optional, recommended)") }, singleLine = true)
                error?.let { Text(it, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall) }
            }
        },
        confirmButton = {
            TextButton(onClick = {
                error = onAdd(name, url, sha, android)
                if (error == null) onDismiss()
            }) { Text("Add") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}
