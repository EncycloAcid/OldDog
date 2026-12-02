// SPDX-License-Identifier: Apache-2.0
package dev.olddog.app

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Menu
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dev.olddog.app.container.ContainerRunner
import dev.olddog.app.container.DisplayBridge
import dev.olddog.app.container.InputBridge
import dev.olddog.app.ui.theme.OldDogTheme
import java.io.File

/**
 * Full-screen container display & input host for a booted Android ROM.
 * Connects the container's shared-memory framebuffer (DisplayBridge) to a
 * SurfaceView, forwards touches & navigation keys (InputBridge), and provides
 * a collapsible live boot console for olddog-init / Android init logs.
 */
class RomBootActivity : ComponentActivity() {
    private lateinit var runner: ContainerRunner
    private lateinit var displayBridge: DisplayBridge
    private lateinit var inputBridge: InputBridge

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()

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

@Composable
private fun BootScreen(
    romName: String,
    runner: ContainerRunner,
    displayBridge: DisplayBridge,
    inputBridge: InputBridge,
    onStop: () -> Unit,
) {
    val logs by runner.logs.collectAsStateWithLifecycle()
    val status by runner.status.collectAsStateWithLifecycle()
    var showConsole by remember { mutableStateOf(false) }

    Column(
        Modifier
            .fillMaxSize()
            .background(Color.Black)
            .statusBarsPadding()
            .navigationBarsPadding(),
    ) {
        // Compact control bar
        Surface(color = Color(0xFF1A1614), contentColor = Color.White) {
            Row(
                Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 12.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(Modifier.weight(1f)) {
                    Text(romName, style = MaterialTheme.typography.titleSmall, color = Color.White)
                    Text(status, style = MaterialTheme.typography.labelSmall, color = Color(0xFFCFB8A8))
                }
                IconButton(onClick = { showConsole = !showConsole }) {
                    Icon(
                        Icons.Filled.Info,
                        contentDescription = "Toggle boot console",
                        tint = if (showConsole) Color(0xFFF5B46E) else Color.White,
                    )
                }
                IconButton(onClick = onStop) {
                    Icon(Icons.Filled.Close, contentDescription = "Stop ROM", tint = Color.White)
                }
            }
        }

        // Guest display surface + optional live console overlay
        Box(Modifier.weight(1f).fillMaxWidth()) {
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

            if (showConsole) {
                val listState = rememberLazyListState()
                LaunchedEffect(logs.size) {
                    if (logs.isNotEmpty()) listState.animateScrollToItem(logs.lastIndex)
                }
                LazyColumn(
                    state = listState,
                    modifier = Modifier
                        .align(Alignment.BottomStart)
                        .fillMaxWidth()
                        .height(240.dp)
                        .background(Color(0xDD0D0B0A))
                        .padding(10.dp),
                ) {
                    items(logs) { line ->
                        Text(
                            line,
                            color = Color(0xFFD8F3DC),
                            fontSize = 11.sp,
                            fontFamily = FontFamily.Monospace,
                        )
                    }
                }
            }
        }

        // Virtual Android navigation bar -> InputBridge
        Surface(color = Color(0xFF1A1614), contentColor = Color.White) {
            Row(
                Modifier
                    .fillMaxWidth()
                    .padding(vertical = 4.dp),
                horizontalArrangement = Arrangement.SpaceEvenly,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_BACK) }) {
                    Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back", tint = Color.White)
                }
                IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_HOME) }) {
                    Icon(Icons.Filled.Home, contentDescription = "Home", tint = Color.White)
                }
                IconButton(onClick = { inputBridge.sendKey(InputBridge.KEY_APPSELECT) }) {
                    Icon(Icons.Filled.Menu, contentDescription = "Recents", tint = Color.White)
                }
            }
        }
    }
}
