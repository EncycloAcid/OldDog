// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Menu
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3ExpressiveApi
import androidx.compose.material3.FilledTonalIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.material3.LinearWavyProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dev.olddog.app.container.BootServicesState
import dev.olddog.app.container.ContainerRunner
import dev.olddog.app.container.DisplayBridge
import dev.olddog.app.container.InputBridge
import dev.olddog.app.ui.theme.OldDogTheme
import java.io.File

/**
 * True edge-to-edge immersive full-screen display & input host for a booted
 * Android ROM. Runs the container framebuffer at the phone's exact aspect ratio
 * with a collapsible floating control pill so the guest feels almost native.
 */
class RomBootActivity : ComponentActivity() {
    private lateinit var runner: ContainerRunner
    private lateinit var displayBridge: DisplayBridge
    private lateinit var inputBridge: InputBridge

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        WindowCompat.getInsetsController(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }

        val romName = intent.getStringExtra(EXTRA_ROM_NAME) ?: "Android ROM"
        val rootfsPath = intent.getStringExtra(EXTRA_ROOTFS_PATH)
        if (rootfsPath.isNullOrBlank()) {
            finish()
            return
        }
        val rootfsDir = File(rootfsPath)
        runner = ContainerRunner(this, rootfsDir)
        displayBridge = DisplayBridge(rootfsDir)
        inputBridge = InputBridge(rootfsDir)

        runner.start()
        inputBridge.start()

        setContent {
            OldDogTheme {
                BootScreen(
                    romName = romName,
                    runner = runner,
                    displayBridge = displayBridge,
                    inputBridge = inputBridge,
                    onStop = { finish() },
                )
            }
        }
    }

    override fun onDestroy() {
        displayBridge.stop()
        inputBridge.stop()
        runner.stop()
        super.onDestroy()
    }

    companion object {
        private const val EXTRA_ROM_NAME = "rom_name"
        private const val EXTRA_ROOTFS_PATH = "rootfs_path"

        fun intent(context: Context, romName: String, rootfsDir: File): Intent =
            Intent(context, RomBootActivity::class.java)
                .putExtra(EXTRA_ROM_NAME, romName)
                .putExtra(EXTRA_ROOTFS_PATH, rootfsDir.absolutePath)
    }
}

@OptIn(ExperimentalMaterial3ExpressiveApi::class, ExperimentalLayoutApi::class)
@Composable
private fun BootScreen(
    romName: String,
    runner: ContainerRunner,
    displayBridge: DisplayBridge,
    inputBridge: InputBridge,
    onStop: () -> Unit,
) {
    val context = LocalContext.current
    val logs by runner.logs.collectAsStateWithLifecycle()
    val status by runner.status.collectAsStateWithLifecycle()
    val services by runner.services.collectAsStateWithLifecycle()
    val compositorActive by displayBridge.compositorActive.collectAsStateWithLifecycle()
    var showConsole by remember { mutableStateOf(false) }
    var showControls by remember { mutableStateOf(false) }

    Box(
        Modifier
            .fillMaxSize()
            .background(Color.Black),
    ) {
        // Edge-to-edge full-screen container framebuffer (zero black bars at native aspect ratio)
        AndroidView(
            modifier = Modifier.fillMaxSize(),
            factory = { ctx ->
                SurfaceView(ctx).apply {
                    holder.addCallback(object : SurfaceHolder.Callback {
                        override fun surfaceCreated(h: SurfaceHolder) = displayBridge.start(h)
                        override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, ht: Int) {}
                        override fun surfaceDestroyed(h: SurfaceHolder) = displayBridge.stop()
                    })
                    setOnTouchListener { v, ev ->
                        inputBridge.onTouch(ev, v.width, v.height, displayBridge.fbWidth, displayBridge.fbHeight)
                        true
                    }
                }
            },
        )

        // Centered Material 3 Expressive boot status card (auto-hides once SurfaceFlinger draws)
        AnimatedVisibility(
            visible = !showConsole && !compositorActive,
            enter = fadeIn(),
            exit = fadeOut(),
            modifier = Modifier
                .align(Alignment.Center)
                .padding(horizontal = 24.dp),
        ) {
            Card(
                shape = MaterialTheme.shapes.extraLarge,
                colors = CardDefaults.cardColors(
                    containerColor = MaterialTheme.colorScheme.surfaceContainerHigh.copy(alpha = 0.92f),
                ),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(
                    Modifier.padding(24.dp),
                    verticalArrangement = Arrangement.spacedBy(14.dp),
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Box(
                            Modifier
                                .size(10.dp)
                                .clip(CircleShape)
                                .background(
                                    if (services.androidInit) Color(0xFF4ADE80)
                                    else MaterialTheme.colorScheme.primary,
                                ),
                        )
                        Text(
                            romName,
                            style = MaterialTheme.typography.titleMedium,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    Text(
                        status,
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    LinearWavyProgressIndicator(modifier = Modifier.fillMaxWidth())
                    ServicePills(services)
                    Row(
                        Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        TextButton(onClick = onStop) { Text("Stop") }
                        TextButton(onClick = { showConsole = true }) {
                            Text("View boot log (${logs.size})")
                        }
                    }
                }
            }
        }

        // Minimal translucent corner trigger pill (keeps 100% of screen free for native feel)
        Surface(
            modifier = Modifier
                .align(Alignment.TopEnd)
                .statusBarsPadding()
                .padding(12.dp)
                .clip(RoundedCornerShape(20.dp))
                .clickable { showControls = !showControls },
            shape = RoundedCornerShape(20.dp),
            color = MaterialTheme.colorScheme.surfaceContainerHighest.copy(alpha = 0.72f),
        ) {
            Row(
                Modifier.padding(horizontal = 12.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Box(
                    Modifier
                        .size(8.dp)
                        .clip(CircleShape)
                        .background(if (compositorActive) Color(0xFF4ADE80) else MaterialTheme.colorScheme.primary),
                )
                Text("OldDog", style = MaterialTheme.typography.labelSmall)
            }
        }

        // Expandable floating quick-controls overlay (Back / Home / Recents / Log / Stop)
        AnimatedVisibility(
            visible = showControls,
            enter = fadeIn() + slideInVertically { -it / 2 },
            exit = fadeOut() + slideOutVertically { -it / 2 },
            modifier = Modifier
                .align(Alignment.TopCenter)
                .statusBarsPadding()
                .padding(top = 52.dp, start = 16.dp, end = 16.dp),
        ) {
            Surface(
                shape = RoundedCornerShape(28.dp),
                color = MaterialTheme.colorScheme.surfaceContainerHighest.copy(alpha = 0.94f),
                tonalElevation = 6.dp,
            ) {
                Row(
                    Modifier.padding(horizontal = 12.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                ) {
                    IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_BACK) }) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                    }
                    IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_HOME) }) {
                        Icon(Icons.Filled.Home, contentDescription = "Home")
                    }
                    IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_APPSELECT) }) {
                        Icon(Icons.Filled.Menu, contentDescription = "Recents")
                    }
                    FilledTonalIconButton(
                        onClick = {
                            showConsole = !showConsole
                            showControls = false
                        },
                    ) {
                        Icon(Icons.Filled.Info, contentDescription = "Boot console")
                    }
                    FilledTonalIconButton(
                        onClick = onStop,
                        colors = IconButtonDefaults.filledTonalIconButtonColors(
                            containerColor = MaterialTheme.colorScheme.errorContainer,
                            contentColor = MaterialTheme.colorScheme.onErrorContainer,
                        ),
                    ) {
                        Icon(Icons.Filled.Close, contentDescription = "Stop ROM")
                    }
                }
            }
        }

        // Collapsible rounded boot console sheet
        AnimatedVisibility(
            visible = showConsole,
            enter = slideInVertically { it } + fadeIn(),
            exit = slideOutVertically { it } + fadeOut(),
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .navigationBarsPadding()
                .padding(12.dp),
        ) {
            Surface(
                shape = RoundedCornerShape(24.dp),
                color = Color(0xF0111318),
                tonalElevation = 8.dp,
                modifier = Modifier
                    .fillMaxWidth()
                    .height(340.dp),
            ) {
                Column(Modifier.fillMaxSize().padding(14.dp)) {
                    Row(
                        Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            "Container Boot Console",
                            style = MaterialTheme.typography.labelLarge,
                            color = Color.White,
                            modifier = Modifier.weight(1f),
                        )
                        TextButton(
                            onClick = {
                                val cm = context.getSystemService(ClipboardManager::class.java)
                                cm?.setPrimaryClip(ClipData.newPlainText("OldDog Boot Log", logs.joinToString("\n")))
                                Toast.makeText(context, "Boot log copied", Toast.LENGTH_SHORT).show()
                            },
                        ) {
                            Text("Copy")
                        }
                        TextButton(onClick = { showConsole = false }) {
                            Text("Hide")
                        }
                    }
                    val listState = rememberLazyListState()
                    val hScroll = rememberScrollState()
                    LaunchedEffect(logs.size) {
                        if (logs.isNotEmpty()) listState.animateScrollToItem(logs.lastIndex)
                    }
                    LazyColumn(
                        state = listState,
                        modifier = Modifier
                            .fillMaxSize()
                            .horizontalScroll(hScroll),
                    ) {
                        items(logs) { line ->
                            Text(
                                line,
                                color = when {
                                    line.contains("exited:") || line.contains("failed") || line.contains("Error") ->
                                        Color(0xFFFCA5A5)
                                    line.contains("ready") || line.contains("started") ->
                                        Color(0xFF86EFAC)
                                    else -> Color(0xFFE2E8F0)
                                },
                                fontSize = 11.sp,
                                lineHeight = 16.sp,
                                fontFamily = FontFamily.Monospace,
                                softWrap = false,
                            )
                        }
                    }
                }
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ServicePills(s: BootServicesState) {
    val items = listOf(
        "Properties" to s.properties,
        "Binder" to s.binder,
        "Display" to s.display,
        "ServiceManager" to s.serviceManager,
        "SurfaceFlinger" to s.surfaceFlinger,
        "Android Init" to s.androidInit,
    )
    FlowRow(
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        items.forEach { (label, ready) ->
            Surface(
                shape = RoundedCornerShape(12.dp),
                color = if (ready) MaterialTheme.colorScheme.primaryContainer
                else MaterialTheme.colorScheme.surfaceContainerLow,
            ) {
                Row(
                    Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    if (ready) {
                        Icon(
                            Icons.Filled.CheckCircle,
                            contentDescription = null,
                            modifier = Modifier.size(14.dp),
                            tint = MaterialTheme.colorScheme.primary,
                        )
                    }
                    Text(
                        label,
                        style = MaterialTheme.typography.labelSmall,
                        color = if (ready) MaterialTheme.colorScheme.onPrimaryContainer
                        else MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }
    }
}
