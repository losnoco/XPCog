package co.losno.xpcog.ui

import android.content.ComponentName
import android.content.Intent
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.material3.VerticalDivider
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaController
import androidx.media3.session.SessionToken
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.playback.PlaybackService
import co.losno.xpcog.storage.MusicFolders
import co.losno.xpcog.storage.OpenedFiles
import com.google.common.util.concurrent.ListenableFuture

@UnstableApi
class MainActivity : ComponentActivity() {
    private var controller: ListenableFuture<MediaController>? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        // Opened from another app. Not again when the activity is recreated:
        // the intent it was started with is still this one.
        if (savedInstanceState == null) {
            OpenedFiles.handle(this, intent)
        }
        setContent {
            XPCogTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    XPCogApp()
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        OpenedFiles.handle(this, intent)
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
    data object Folders : Screen
    data object Preferences : Screen
    /** The files other apps handed over, as XPCog keeps them. */
    data object Opened : Screen
    /** A folder inside the granted folder at [root]. */
    data class Browser(val root: String, val path: String) : Screen
}

@Composable
private fun XPCogApp() {
    val state by Engine.state.collectAsStateWithLifecycle()
    val folders by MusicFolders.folders.collectAsStateWithLifecycle()
    val opened by OpenedFiles.copies.collectAsStateWithLifecycle()
    var screen by remember { mutableStateOf<Screen>(Screen.Playlist) }
    var nowPlaying by rememberSaveable { mutableStateOf(false) }
    var foldersFromSettings by rememberSaveable { mutableStateOf(false) }
    val fold = rememberFold()
    val context = LocalContext.current
    LaunchedEffect(Unit) { OpenedFiles.refresh(context) }

    // A file opened from another app plays; the playlist comes forward to
    // show it, as MobileCog reveals it.
    LaunchedEffect(Unit) {
        OpenedFiles.outcomes.collect { outcome ->
            when (outcome) {
                OpenedFiles.Outcome.Opened -> screen = Screen.Playlist
                is OpenedFiles.Outcome.Unsupported -> Toast.makeText(
                    context,
                    if (outcome.names.isEmpty()) context.getString(R.string.open_failed)
                    else context.getString(R.string.open_unsupported, outcome.names.joinToString(", ")),
                    Toast.LENGTH_LONG,
                ).show()
            }
        }
    }

    // The system's folder picker. What it returns is kept as a persisted grant,
    // which is all the access XPCog has to shared storage.
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
        if (tree != null && !MusicFolders.add(tree)) {
            Toast.makeText(context, R.string.folders_unsupported, Toast.LENGTH_LONG).show()
        }
    }

    if (!state.started) {
        Message(stringResource(R.string.engine_failed))
        return
    }
    // Where Back goes from each screen, for the predictive gesture to show it.
    val previous: Screen? = when (val current = screen) {
        Screen.Playlist -> null
        Screen.Preferences -> Screen.Playlist
        Screen.Folders -> if (foldersFromSettings) Screen.Preferences else Screen.Playlist
        Screen.Opened -> Screen.Folders
        is Screen.Browser ->
            if (current.path == current.root) Screen.Folders
            else Screen.Browser(current.root, current.path.substringBeforeLast('/'))
    }
    val back: () -> Unit = {
        val target = previous
        if (screen == Screen.Folders) foldersFromSettings = false
        if (target != null) screen = target
    }
    PredictiveBackStack(
        current = screen,
        previous = previous,
        keyOf = { it.toString() },
        onBack = back,
    ) { current ->
        when (current) {
            Screen.Playlist -> BoxWithConstraints(Modifier.fillMaxSize()) {
                // A current track, playing, paused or stopped where it was: what
                // the mini player and Now Playing show.
                val hasTrack = state.title.isNotEmpty()
                val artHash = remember(state.stateRevision, state.title) { NativePlaylist.nowArtHash() }
                // Room for both, as MobileCog has on an iPad: the playlist with
                // Now Playing beside it, and no mini player.
                val wide = maxWidth >= 840.dp || (maxWidth >= 600.dp && maxWidth > maxHeight)
                // Landscape, Now Playing takes the larger side: it lays its art
                // beside its controls, and both need the width.
                val nowPlayingShare = if (maxWidth > maxHeight) 0.55f else 0.45f
                if (wide) {
                    Row(Modifier.fillMaxSize()) {
                        Box(Modifier.weight(1f - nowPlayingShare).fillMaxHeight()) {
                            PlaylistScreen(
                                state = state,
                                onAdd = { screen = Screen.Folders },
                                onPreferences = { screen = Screen.Preferences },
                                bottomBar = {},
                            )
                        }
                        VerticalDivider()
                        Box(Modifier.weight(nowPlayingShare).fillMaxHeight()) {
                            if (hasTrack) {
                                NowPlayingScreen(state, artHash, onClose = {}, embedded = true, fold = fold)
                            } else {
                                NotPlaying()
                            }
                        }
                    }
                    return@BoxWithConstraints
                }
                PlaylistScreen(
                    state = state,
                    onAdd = { screen = Screen.Folders },
                    onPreferences = { screen = Screen.Preferences },
                    bottomBar = {
                        if (hasTrack) {
                            MiniPlayer(state, artHash, onOpen = { nowPlaying = true })
                        }
                    },
                )
                // Back closes Now Playing, following the gesture down; it is
                // left where it went until it is opened again.
                val closing = remember { BackProgress() }
                PredictiveBack(enabled = nowPlaying, progress = closing, resetAfterBack = false) { nowPlaying = false }
                LaunchedEffect(nowPlaying) {
                    if (nowPlaying) closing.reset()
                }
                LaunchedEffect(hasTrack) {
                    if (!hasTrack) nowPlaying = false
                }
                // Half folded, standing on its lower half, the phone is a little
                // player: Now Playing comes up, straddling the fold.
                LaunchedEffect(fold != null) {
                    if (fold != null && hasTrack) nowPlaying = true
                }
                AnimatedVisibility(
                    visible = nowPlaying && hasTrack,
                    enter = slideInVertically { it },
                    exit = slideOutVertically { it },
                ) {
                    val height = constraints.maxHeight.toFloat()
                    Box(Modifier.fillMaxSize().leavingSheet(closing, height)) {
                        NowPlayingScreen(state, artHash, onClose = { nowPlaying = false }, fold = fold)
                    }
                }
            }
            // Handles Back itself: it steps out of a page before leaving.
            Screen.Preferences -> PreferencesScreen(
                onBack = { screen = Screen.Playlist },
                onFolders = {
                    foldersFromSettings = true
                    screen = Screen.Folders
                },
            )
            Screen.Folders -> {
                // Back to Settings when that is where the folders were opened from.
                val leave = {
                    screen = if (foldersFromSettings) Screen.Preferences else Screen.Playlist
                    foldersFromSettings = false
                }
                FoldersScreen(
                    folders = folders,
                    onOpen = { screen = Screen.Browser(it.path, it.path) },
                    onRemove = { MusicFolders.remove(it) },
                    onGrant = { picker.launch(null) },
                    onBack = leave,
                    opened = opened.size,
                    onOpened = { screen = Screen.Opened },
                )
            }
            Screen.Opened -> OpenedScreen(onBack = { screen = Screen.Folders })
            is Screen.Browser -> {
                val up = {
                    screen = if (current.path == current.root) Screen.Folders
                    else Screen.Browser(current.root, current.path.substringBeforeLast('/'))
                }
                BrowserScreen(
                    path = current.path,
                    onOpen = { screen = Screen.Browser(current.root, it) },
                    onBack = up,
                    onAdd = { paths ->
                        Engine.addPaths(paths)
                        screen = Screen.Playlist
                    },
                )
            }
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

/** Now Playing's side of the wide layout, before anything has played. */
@Composable
private fun NotPlaying() {
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Text(
            stringResource(R.string.not_playing),
            style = MaterialTheme.typography.titleMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}
