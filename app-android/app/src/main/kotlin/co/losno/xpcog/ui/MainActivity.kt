package co.losno.xpcog.ui

import android.content.ComponentName
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Environment
import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.LifecycleResumeEffect
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaController
import androidx.media3.session.SessionToken
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.playback.PlaybackService
import com.google.common.util.concurrent.ListenableFuture
import java.io.File

@UnstableApi
class MainActivity : ComponentActivity() {
    private var controller: ListenableFuture<MediaController>? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            XPCogTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    XPCogApp()
                }
            }
        }
    }

    override fun onStart() {
        super.onStart()
        // Connecting a controller is what starts the playback service, and with
        // it the media session; Media3 keeps the service in the foreground for
        // as long as the engine plays, whether or not this activity is open.
        val token = SessionToken(this, ComponentName(this, PlaybackService::class.java))
        controller = MediaController.Builder(this, token).buildAsync()
    }

    override fun onStop() {
        Engine.save()
        controller?.let { MediaController.releaseFuture(it) }
        controller = null
        super.onStop()
    }
}

private sealed interface Screen {
    data object Playlist : Screen
    data class Browser(val directory: File) : Screen
}

@Composable
private fun XPCogApp() {
    val state by Engine.state.collectAsStateWithLifecycle()
    var hasAccess by remember { mutableStateOf(Environment.isExternalStorageManager()) }
    var screen by remember { mutableStateOf<Screen>(Screen.Playlist) }

    // The permission is granted on a system settings page, so it is asked
    // again every time the activity comes back to the front.
    LifecycleResumeEffect(Unit) {
        hasAccess = Environment.isExternalStorageManager()
        onPauseOrDispose {}
    }

    when {
        !state.started -> Message(stringResource(R.string.engine_failed))
        !hasAccess -> AccessScreen()
        else -> when (val current = screen) {
            Screen.Playlist -> PlaylistScreen(
                state = state,
                onAdd = { screen = Screen.Browser(Environment.getExternalStorageDirectory()) },
            )
            is Screen.Browser -> {
                val root = Environment.getExternalStorageDirectory()
                val up = { dir: File ->
                    screen = if (dir == root || dir.parentFile == null) Screen.Playlist
                    else Screen.Browser(dir.parentFile!!)
                }
                BackHandler { up(current.directory) }
                BrowserScreen(
                    directory = current.directory,
                    onOpen = { screen = Screen.Browser(it) },
                    onBack = { up(current.directory) },
                    onAdd = { files ->
                        Engine.addPaths(files.map { it.absolutePath })
                        screen = Screen.Playlist
                    },
                )
            }
        }
    }
}

@Composable
private fun AccessScreen() {
    val context = androidx.compose.ui.platform.LocalContext.current
    Column(
        modifier = Modifier.fillMaxSize().safeDrawingPadding().padding(24.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp, Alignment.CenterVertically),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(stringResource(R.string.access_title), style = MaterialTheme.typography.headlineSmall)
        Text(stringResource(R.string.access_body), style = MaterialTheme.typography.bodyLarge)
        Button(onClick = {
            context.startActivity(
                Intent(
                    Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:${context.packageName}"),
                ),
            )
        }) {
            Text(stringResource(R.string.access_button))
        }
    }
}

@Composable
private fun Message(text: String) {
    Column(
        modifier = Modifier.fillMaxSize().safeDrawingPadding().padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(text, style = MaterialTheme.typography.bodyLarge)
    }
}
