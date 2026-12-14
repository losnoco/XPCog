package co.losno.xpcog.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.TextButton
import androidx.compose.material3.FilledIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.tr
import co.losno.xpcog.engine.NativeEngine.Column as Col

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PlaylistScreen(
    state: Engine.State,
    onAdd: () -> Unit,
    onLyrics: () -> Unit,
    onPreferences: () -> Unit,
) {
    var askingForUrl by remember { mutableStateOf(false) }
    if (askingForUrl) {
        AddUrlDialog(onDismiss = { askingForUrl = false })
    }
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(stringResource(R.string.app_name)) },
                actions = {
                    IconButton(onClick = { askingForUrl = true }) {
                        Icon(painterResource(R.drawable.ic_link), contentDescription = stringResource(R.string.add_url))
                    }
                    IconButton(onClick = onAdd) {
                        Icon(painterResource(R.drawable.ic_add), contentDescription = stringResource(R.string.add))
                    }
                    IconButton(onClick = onLyrics) {
                        Icon(painterResource(R.drawable.ic_lyrics), contentDescription = tr("Lyrics"))
                    }
                    IconButton(onClick = onPreferences) {
                        Icon(painterResource(R.drawable.ic_settings), contentDescription = tr("Preferences"))
                    }
                },
            )
        },
        bottomBar = { NowPlayingBar(state) },
    ) { padding ->
        if (state.rowCount == 0) {
            Box(Modifier.fillMaxSize().padding(padding).padding(32.dp), contentAlignment = Alignment.Center) {
                Text(
                    stringResource(R.string.empty_playlist),
                    style = MaterialTheme.typography.bodyLarge,
                    textAlign = TextAlign.Center,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        } else {
            val list = rememberLazyListState()
            // Follow the playing track onto the screen when it changes.
            LaunchedEffect(state.currentRow) {
                if (state.currentRow >= 0) {
                    list.animateScrollToItem(state.currentRow)
                }
            }
            LazyColumn(state = list, modifier = Modifier.fillMaxSize().padding(padding)) {
                items(count = state.rowCount) { row ->
                    PlaylistRow(row, state.playlistRevision, current = row == state.currentRow)
                }
            }
        }
    }
}

/**
 * One row, read from the engine's playlist view when it scrolls into sight and
 * again only when the playlist has changed.
 */
@Composable
private fun PlaylistRow(row: Int, revision: Long, current: Boolean) {
    val text = remember(row, revision) {
        RowText(
            title = Engine.rowText(row, Col.TITLE),
            artist = Engine.rowText(row, Col.ARTIST),
            album = Engine.rowText(row, Col.ALBUM),
            length = Engine.rowText(row, Col.LENGTH),
        )
    }
    ListItem(
        modifier = Modifier.clickable { Engine.playRow(row) },
        headlineContent = { Text(text.title, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = {
            val line = listOf(text.artist, text.album).filter { it.isNotEmpty() }.joinToString(" — ")
            if (line.isNotEmpty()) {
                Text(line, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        },
        trailingContent = { Text(text.length, style = MaterialTheme.typography.labelMedium) },
        leadingContent = if (current) {
            { Icon(painterResource(R.drawable.ic_music_note), contentDescription = null) }
        } else {
            null
        },
        colors = if (current) {
            ListItemDefaults.colors(containerColor = MaterialTheme.colorScheme.secondaryContainer)
        } else {
            ListItemDefaults.colors()
        },
    )
}

private data class RowText(val title: String, val artist: String, val album: String, val length: String)

@Composable
private fun NowPlayingBar(state: Engine.State) {
    Surface(tonalElevation = 3.dp) {
        Column(
            modifier = Modifier.fillMaxWidth().navigationBarsPadding().padding(horizontal = 16.dp, vertical = 8.dp),
        ) {
            Text(
                if (state.playing) state.title else stringResource(R.string.nothing_playing),
                style = MaterialTheme.typography.titleMedium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            val second = if (state.playing) {
                listOf(state.artist, state.album).filter { it.isNotEmpty() }.joinToString(" — ")
            } else {
                state.status
            }
            Text(
                second,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )

            SeekBar(state)

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.Center,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = Engine::previous) {
                    Icon(painterResource(R.drawable.ic_skip_previous), contentDescription = stringResource(R.string.previous))
                }
                FilledIconButton(onClick = Engine::playPause, modifier = Modifier.padding(horizontal = 16.dp).size(56.dp)) {
                    if (state.audible) {
                        Icon(painterResource(R.drawable.ic_pause), contentDescription = stringResource(R.string.pause))
                    } else {
                        Icon(painterResource(R.drawable.ic_play), contentDescription = stringResource(R.string.play))
                    }
                }
                IconButton(onClick = Engine::next) {
                    Icon(painterResource(R.drawable.ic_skip_next), contentDescription = stringResource(R.string.next))
                }
            }
        }
    }
}

@Composable
private fun SeekBar(state: Engine.State) {
    // While a finger is on the slider it shows where the finger is, not where
    // playback is; the seek happens when it lets go.
    var dragging by remember { mutableStateOf<Float?>(null) }
    val fraction = if (state.duration > 0) (state.position / state.duration).toFloat().coerceIn(0f, 1f) else 0f
    val shown = dragging ?: fraction

    Slider(
        value = shown,
        onValueChange = { dragging = it },
        onValueChangeFinished = {
            dragging?.let { Engine.seek(it * state.duration) }
            dragging = null
        },
        enabled = state.playing && state.duration > 0,
    )
    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text(clock(shown * state.duration), style = MaterialTheme.typography.labelSmall)
        Text(clock(state.duration), style = MaterialTheme.typography.labelSmall)
    }
}

private fun clock(seconds: Double): String {
    val total = seconds.toLong().coerceAtLeast(0)
    val h = total / 3600
    val m = (total % 3600) / 60
    val s = total % 60
    return if (h > 0) "%d:%02d:%02d".format(h, m, s) else "%d:%02d".format(m, s)
}

/** A stream or a remote file, by URL; it joins the end of the playlist. */
@Composable
private fun AddUrlDialog(onDismiss: () -> Unit) {
    var text by remember { mutableStateOf("") }
    var invalid by remember { mutableStateOf(false) }
    val add = {
        if (Engine.addUrl(text)) onDismiss() else invalid = true
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.add_url)) },
        text = {
            OutlinedTextField(
                value = text,
                onValueChange = {
                    text = it
                    invalid = false
                },
                singleLine = true,
                placeholder = { Text(stringResource(R.string.add_url_hint)) },
                isError = invalid,
                supportingText = if (invalid) {
                    { Text(stringResource(R.string.add_url_invalid)) }
                } else {
                    null
                },
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri, imeAction = ImeAction.Done),
                keyboardActions = KeyboardActions(onDone = { add() }),
            )
        },
        confirmButton = {
            TextButton(onClick = add, enabled = text.isNotBlank()) { Text(stringResource(R.string.add_url_confirm)) }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) }
        },
    )
}
