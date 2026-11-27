package dev.olddog.app

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import dev.olddog.app.ui.HomeViewModel
import dev.olddog.app.ui.screens.HomeScreen
import dev.olddog.app.ui.theme.OldDogTheme

class MainActivity : ComponentActivity() {
    private val vm: HomeViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent { OldDogTheme { HomeScreen(vm) } }
    }
}
