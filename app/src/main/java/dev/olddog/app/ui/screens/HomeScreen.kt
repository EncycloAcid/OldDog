package dev.olddog.app.ui.screens

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageInstaller
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedContent
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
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
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExperimentalMaterial3ExpressiveApi
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.LargeFlexibleTopAppBar
import androidx.compose.material3.LoadingIndicator
import androidx.compose.material3.MaterialShapes
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.material3.toShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dev.olddog.app.compat.CompatReport
import dev.olddog.app.compat.DeviceProfile
import dev.olddog.app.compat.Finding
import dev.olddog.app.compat.Severity
import dev.olddog.app.compat.Verdict
import dev.olddog.app.engine.EngineRoadmap
import dev.olddog.app.repackage.ApkRepackager
import dev.olddog.app.ui.CheckState
import dev.olddog.app.ui.HomeViewModel

@OptIn(ExperimentalMaterial3Api::class, ExperimentalMaterial3ExpressiveApi::class)
@Composable
fun HomeScreen(vm: HomeViewModel) {
    val context = LocalContext.current
    val state by vm.state.collectAsStateWithLifecycle()
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(vm::check)
    }

    // Receive Android PackageInstaller session callbacks (user confirmation, success, exact failure reason).
    DisposableEffect(context) {
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(ctx: Context, intent: Intent) {
                val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
                if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                    val confirmIntent = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        intent.getParcelableExtra(Intent.EXTRA_INTENT, Intent::class.java)
                    } else {
                        @Suppress("DEPRECATION")
                        intent.getParcelableExtra(Intent.EXTRA_INTENT)
                    }
                    if (confirmIntent != null) {
                        confirmIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        runCatching { ctx.startActivity(confirmIntent) }
                            .onFailure { vm.onInstallResult(PackageInstaller.STATUS_FAILURE, it.message) }
                    }
                } else {
                    val message = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE)
                    vm.onInstallResult(status, message)
                }
            }
        }
        val filter = IntentFilter(ApkRepackager.ACTION_INSTALL_RESULT)
        ContextCompat.registerReceiver(context, receiver, filter, ContextCompat.RECEIVER_NOT_EXPORTED)
        onDispose { runCatching { context.unregisterReceiver(receiver) } }
    }

    val scroll = TopAppBarDefaults.exitUntilCollapsedScrollBehavior()

    Scaffold(
        modifier = Modifier.nestedScroll(scroll.nestedScrollConnection),
        topBar = {
            LargeFlexibleTopAppBar(
                title = { Text("OldDog") },
                subtitle = { Text("New tricks for old apps") },
                scrollBehavior = scroll,
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = { picker.launch(arrayOf("application/vnd.android.package-archive", "application/octet-stream")) },
                icon = { Icon(Icons.Filled.Add, contentDescription = null) },
                text = { Text("Check an APK") },
            )
        },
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
                AnimatedContent(targetState = state, label = "check") { s ->
                    when (s) {
                        CheckState.Idle -> IntroCard()
                        CheckState.Working -> Box(Modifier.fillMaxWidth().padding(32.dp), Alignment.Center) {
                            LoadingIndicator(Modifier.size(72.dp))
                        }
                        is CheckState.Done -> ReportCard(s, vm)
                        is CheckState.Failed -> MessageCard("Couldn't read that file", s.message)
                    }
                }
            }
            item { DeviceCard(vm.device) }
            item {
                Text(
                    "Engine roadmap",
                    style = MaterialTheme.typography.titleMedium,
                    modifier = Modifier.padding(top = 8.dp, start = 4.dp),
                )
            }
            items(EngineRoadmap.engines, key = { it.id }) { engine ->
                Card(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp)) {
                        Text(engine.displayName, style = MaterialTheme.typography.bodyLarge)
                        Text(
                            "${engine.status.name.lowercase().replace('_', ' ').replaceFirstChar(Char::uppercase)} · guest API ${engine.guestSdk}",
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3ExpressiveApi::class)
@Composable
private fun IntroCard() {
    Card(
        Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.primaryContainer),
        shape = MaterialTheme.shapes.extraLarge,
    ) {
        Row(Modifier.padding(20.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(
                Modifier.size(56.dp),
                contentAlignment = Alignment.Center,
            ) {
                Card(
                    shape = MaterialShapes.Cookie9Sided.toShape(),
                    colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.primary),
                    modifier = Modifier.size(56.dp),
                ) {}
                Text("🐕", style = MaterialTheme.typography.headlineSmall)
            }
            Spacer(Modifier.size(16.dp))
            Column {
                Text("Got an app that stopped working?", style = MaterialTheme.typography.titleMedium)
                Text(
                    "Pick its APK and OldDog will tell you exactly why — and whether it can run it.",
                    style = MaterialTheme.typography.bodyMedium,
                )
            }
        }
    }
}

@Composable
private fun ReportCard(state: CheckState.Done, vm: HomeViewModel) {
    val context = LocalContext.current
    val report = state.report
    val saveLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/vnd.android.package-archive"),
    ) { uri -> uri?.let(vm::savePatchedApk) }

    val (title, container) = when (report.verdict) {
        Verdict.RUNS_NATIVELY -> "Should run on this phone" to MaterialTheme.colorScheme.tertiaryContainer
        Verdict.NEEDS_ENGINE -> "Needs OldDog's engine" to MaterialTheme.colorScheme.secondaryContainer
        Verdict.UNSUPPORTED -> "Can't run this" to MaterialTheme.colorScheme.errorContainer
    }
    Card(
        Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = container),
        shape = MaterialTheme.shapes.extraLarge,
    ) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            val f = report.facts
            Text(f.label ?: f.packageName ?: "Unknown app", style = MaterialTheme.typography.headlineSmall)
            Text(
                listOfNotNull(
                    f.packageName, f.versionName?.let { "v$it" },
                    f.minSdk?.let { "min API $it" }, f.targetSdk?.let { "target API $it" },
                ).joinToString(" · "),
                style = MaterialTheme.typography.labelMedium,
            )
            Text(title, style = MaterialTheme.typography.titleLarge)
            report.findings.forEach { FindingRow(it) }

            state.repackaged?.let { res ->
                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text("Patched APK ready:", style = MaterialTheme.typography.titleSmall)
                    res.changes.forEach { change ->
                        Text("• $change", style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
            state.installMessage?.let { msg ->
                Text(
                    msg,
                    color = if (state.installSucceeded) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
                    style = MaterialTheme.typography.bodyMedium,
                )
            }
            state.repackageError?.let { err ->
                Text(err, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
            }

            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                if (state.installSucceeded && f.packageName != null) {
                    Button(
                        onClick = {
                            context.packageManager.getLaunchIntentForPackage(f.packageName)?.let {
                                it.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                                context.startActivity(it)
                            }
                        },
                    ) {
                        Text("Open app")
                    }
                } else {
                    Button(
                        enabled = !state.repackaging && !state.installing && !f.isSplitOnly,
                        onClick = {
                            vm.repackageAndInstall {
                                val settingsIntent = Intent(
                                    Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                                    Uri.parse("package:${context.packageName}"),
                                ).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                                runCatching { context.startActivity(settingsIntent) }
                            }
                        },
                    ) {
                        Text(
                            when {
                                state.repackaging -> "Patching…"
                                state.installing -> "Installing…"
                                else -> "Patch & Install"
                            },
                        )
                    }
                }
                OutlinedButton(
                    enabled = !state.repackaging && !f.isSplitOnly,
                    onClick = {
                        val base = (f.packageName ?: f.label ?: "app").replace(Regex("[^a-zA-Z0-9._-]"), "_")
                        saveLauncher.launch("${base}-olddog.apk")
                    },
                ) {
                    Text("Save APK")
                }
                Spacer(Modifier.weight(1f))
                TextButton(onClick = vm::reset) { Text("Done") }
            }
        }
    }
}

@Composable
private fun FindingRow(finding: Finding) {
    val (icon, tint) = when (finding.severity) {
        Severity.INFO -> Icons.Filled.CheckCircle to MaterialTheme.colorScheme.primary
        Severity.WARNING -> Icons.Filled.Info to MaterialTheme.colorScheme.tertiary
        Severity.BLOCKER -> Icons.Filled.Warning to MaterialTheme.colorScheme.error
    }
    Row(verticalAlignment = Alignment.Top) {
        FindingIcon(icon, tint)
        Spacer(Modifier.size(12.dp))
        Column {
            Text(finding.title, style = MaterialTheme.typography.titleSmall)
            Text(finding.detail, style = MaterialTheme.typography.bodyMedium)
        }
    }
}

@Composable
private fun FindingIcon(icon: ImageVector, tint: Color) =
    Icon(icon, contentDescription = null, tint = tint, modifier = Modifier.size(20.dp))

@Composable
private fun DeviceCard(device: DeviceProfile) {
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("This phone", style = MaterialTheme.typography.titleMedium)
            Text("Android API ${device.sdkInt}", style = MaterialTheme.typography.bodyMedium)
            Text("CPU: ${device.supportedAbis.joinToString()}", style = MaterialTheme.typography.bodyMedium)
            Text(
                if (device.has32BitSupport) "Can still run 32-bit apps"
                else "64-bit only — old 32-bit apps need translation",
                style = MaterialTheme.typography.bodyMedium,
                color = if (device.has32BitSupport) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.error,
            )
        }
    }
}

@Composable
private fun MessageCard(title: String, body: String) {
    Card(
        Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer),
    ) {
        Column(Modifier.padding(20.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium)
            Text(body, style = MaterialTheme.typography.bodyMedium)
        }
    }
}
