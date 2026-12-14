package co.losno.xpcog.ui

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SwipeToDismissBox
import androidx.compose.material3.SwipeToDismissBoxValue
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.rememberSwipeToDismissBoxState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.engine.NativePlaylist.Field
import co.losno.xpcog.engine.NativePreferences
import kotlinx.coroutines.launch

/** MobileCog's colour for what is queued (SwiftUI's indigo). */
private val Indigo = Color(0xFF5856D6)

/**
 * The playlist, after MobileCog's (iOS/App/PlaylistView.swift): art, title,
 * artist and album, and the length on each row, with a mark for what plays,
 * what is queued and what stops; a tap plays, a swipe right queues, a swipe
 * left removes, and a hold offers the rest. What plays sits in a bar at the
 * foot, which [bottomBar] draws.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PlaylistScreen(
    state: Engine.State,
    onAdd: () -> Unit,
    onPreferences: () -> Unit,
    bottomBar: @Composable () -> Unit,
) {
    var askingForUrl by remember { mutableStateOf(false) }
    var confirmingClear by remember { mutableStateOf(false) }
    var showingEqualizer by remember { mutableStateOf(false) }
    if (askingForUrl) {
        AddUrlDialog(onDismiss = { askingForUrl = false })
    }
    if (confirmingClear) {
        AlertDialog(
            onDismissRequest = { confirmingClear = false },
            title = { Text(stringResource(R.string.clear_playlist_question)) },
            confirmButton = {
                TextButton(onClick = {
                    Engine.edit { NativePlaylist.clear() }
                    confirmingClear = false
                }) { Text(stringResource(R.string.clear_playlist), color = MaterialTheme.colorScheme.error) }
            },
            dismissButton = { TextButton(onClick = { confirmingClear = false }) { Text(stringResource(R.string.cancel)) } },
        )
    }
    if (showingEqualizer) {
        ModalBottomSheet(onDismissRequest = { showingEqualizer = false }) { EqualizerPanel() }
    }
    val name = remember(state.playlistRevision) { NativePlaylist.playlistName() }

    Scaffold(
        topBar = {
            Column {
                TopAppBar(
                    title = { Text(name.ifEmpty { stringResource(R.string.app_name) }, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    actions = {
                        IconButton(onClick = onAdd) {
                            Icon(painterResource(R.drawable.ic_add), contentDescription = stringResource(R.string.add_music))
                        }
                        PlaylistMenu(
                            state = state,
                            onAddUrl = { askingForUrl = true },
                            onEqualizer = { showingEqualizer = true },
                            onPreferences = onPreferences,
                            onClear = { confirmingClear = true },
                        )
                    },
                )
                AnimatedVisibility(visible = state.scanning, enter = expandVertically(), exit = shrinkVertically()) {
                    Adding(state)
                }
            }
        },
        bottomBar = bottomBar,
    ) { padding ->
        if (state.rowCount == 0) {
            // Not while files are being added: the bar above says what is
            // happening, and the rows are on their way.
            if (!state.scanning) {
                NoMusic(Modifier.padding(padding), onAdd)
            }
            return@Scaffold
        }
        val list = rememberLazyListState()
        // Follow the playing track onto the screen when it changes.
        LaunchedEffect(state.currentRow) {
            if (state.currentRow >= 0) {
                list.animateScrollToItem((state.currentRow - 2).coerceAtLeast(0))
            }
        }
        LazyColumn(state = list, modifier = Modifier.fillMaxSize().padding(padding)) {
            items(count = state.rowCount) { row ->
                // A fresh swipe state for each row's contents: a removal moves
                // the next row into this slot, and it must not arrive swiped.
                key(row, state.playlistRevision) {
                    PlaylistRow(row, state.playlistRevision, state.audible)
                }
            }
            item {
                val total = remember(state.playlistRevision) { NativePlaylist.totalSeconds() }
                Text(
                    pluralStringResource(R.plurals.playlist_summary, state.rowCount, state.rowCount, formatTime(total)),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.fillMaxWidth().padding(16.dp),
                )
            }
        }
    }
}

/**
 * What is being added: how far through, as a bar, with what the engine is
 * reading and a way to stop. The bar runs without a measure while the folders
 * are still being counted, which is the truth of it.
 */
@Composable
private fun Adding(state: Engine.State) {
    Column(Modifier.fillMaxWidth()) {
        if (state.scanTotal > 0) {
            LinearProgressIndicator(
                progress = { (state.scanDone.toFloat() / state.scanTotal).coerceIn(0f, 1f) },
                modifier = Modifier.fillMaxWidth(),
            )
        } else {
            LinearProgressIndicator(modifier = Modifier.fillMaxWidth())
        }
        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(start = 16.dp)) {
            Text(
                if (state.scanTotal > 0) {
                    stringResource(R.string.adding_progress, state.scanDone, state.scanTotal)
                } else {
                    state.status.ifEmpty { stringResource(R.string.adding_counting) }
                },
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            IconButton(onClick = { Engine.cancelScans() }) {
                Icon(painterResource(R.drawable.ic_close), contentDescription = stringResource(R.string.cancel))
            }
        }
    }
}

@Composable
private fun NoMusic(modifier: Modifier, onAdd: () -> Unit) {
    Column(
        modifier.fillMaxSize().padding(32.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(
            painterResource(R.drawable.ic_music_note),
            contentDescription = null,
            tint = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.size(48.dp),
        )
        Spacer(Modifier.height(16.dp))
        Text(stringResource(R.string.no_music), style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
        Spacer(Modifier.height(8.dp))
        Text(
            stringResource(R.string.empty_playlist),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(16.dp))
        Button(onClick = onAdd) { Text(stringResource(R.string.add_music)) }
    }
}

private val shuffleNames = listOf(R.string.mode_off, R.string.mode_albums, R.string.mode_all)
private val repeatNames = listOf(R.string.mode_off, R.string.mode_one, R.string.mode_album, R.string.mode_all)

/** Shuffle and repeat, adding a URL, the equaliser, preferences and clearing. */
@Composable
private fun PlaylistMenu(
    state: Engine.State,
    onAddUrl: () -> Unit,
    onEqualizer: () -> Unit,
    onPreferences: () -> Unit,
    onClear: () -> Unit,
) {
    // Shuffle and repeat open a level of their own, as MobileCog's menu
    // pickers do; "" is the top level and null a closed menu.
    var level by remember { mutableStateOf<String?>(null) }
    val close = { level = null }
    IconButton(onClick = { level = "" }) {
        Icon(painterResource(R.drawable.ic_more_vert), contentDescription = stringResource(R.string.more))
    }
    DropdownMenu(expanded = level != null, onDismissRequest = close) {
        val key = level
        if (key == "shuffle" || key == "repeat") {
            val names = if (key == "shuffle") shuffleNames else repeatNames
            val chosen = NativePreferences.get(key).toIntOrNull() ?: 0
            names.forEachIndexed { index, label ->
                DropdownMenuItem(
                    text = { Text(stringResource(label)) },
                    leadingIcon = { RadioButton(selected = index == chosen, onClick = null) },
                    onClick = {
                        Engine.edit { NativePreferences.set(key, index.toString()) }
                        close()
                    },
                )
            }
            return@DropdownMenu
        }
        val shuffle = remember(state.stateRevision) { NativePreferences.get("shuffle").toIntOrNull() ?: 0 }
        val repeat = remember(state.stateRevision) { NativePreferences.get("repeat").toIntOrNull() ?: 3 }
        DropdownMenuItem(
            text = { Text(stringResource(R.string.shuffle)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_shuffle), contentDescription = null) },
            trailingIcon = { Text(stringResource(shuffleNames[shuffle.coerceIn(0, 2)])) },
            onClick = { level = "shuffle" },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.repeat)) },
            leadingIcon = {
                Icon(painterResource(if (repeat == 1) R.drawable.ic_repeat_one else R.drawable.ic_repeat), contentDescription = null)
            },
            trailingIcon = { Text(stringResource(repeatNames[repeat.coerceIn(0, 3)])) },
            onClick = { level = "repeat" },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.add_url)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_link), contentDescription = null) },
            onClick = {
                close()
                onAddUrl()
            },
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.equalizer)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_tune), contentDescription = null) },
            onClick = {
                close()
                onEqualizer()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.settings)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_settings), contentDescription = null) },
            onClick = {
                close()
                onPreferences()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.clear_playlist), color = MaterialTheme.colorScheme.error) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_delete), contentDescription = null, tint = MaterialTheme.colorScheme.error) },
            enabled = state.rowCount > 0,
            onClick = {
                close()
                onClear()
            },
        )
    }
}

private class RowData(fields: Array<String>) {
    val title = fields.getOrElse(Field.TITLE) { "" }
    val artist = fields.getOrElse(Field.ARTIST) { "" }
    val album = fields.getOrElse(Field.ALBUM) { "" }
    val length = fields.getOrElse(Field.LENGTH) { "" }
    val art = fields.getOrElse(Field.ART) { "" }
    val current = fields.getOrNull(Field.CURRENT) == "1"
    val error = fields.getOrNull(Field.ERROR) == "1"
    val queue = fields.getOrNull(Field.QUEUE)?.toIntOrNull() ?: -1
    val stopAfter = fields.getOrNull(Field.STOP_AFTER) == "1"
}

/**
 * One row, read from the engine's playlist view when it scrolls into sight
 * and again only when the playlist has changed.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun PlaylistRow(row: Int, revision: Long, playing: Boolean) {
    val entry = remember(row, revision) { RowData(NativePlaylist.row(row)) }
    val swipe = rememberSwipeToDismissBoxState()
    val scope = rememberCoroutineScope()
    var menu by remember { mutableStateOf(false) }
    val haptics = LocalHapticFeedback.current

    SwipeToDismissBox(
        state = swipe,
        backgroundContent = {
            val color = when (swipe.dismissDirection) {
                SwipeToDismissBoxValue.StartToEnd -> Indigo
                SwipeToDismissBoxValue.EndToStart -> MaterialTheme.colorScheme.error
                SwipeToDismissBoxValue.Settled -> Color.Transparent
            }
            Box(Modifier.fillMaxSize().background(color).padding(horizontal = 24.dp)) {
                when (swipe.dismissDirection) {
                    SwipeToDismissBoxValue.StartToEnd -> Icon(
                        painterResource(R.drawable.ic_playlist_add),
                        contentDescription = null,
                        tint = Color.White,
                        modifier = Modifier.align(Alignment.CenterStart),
                    )
                    SwipeToDismissBoxValue.EndToStart -> Icon(
                        painterResource(R.drawable.ic_delete),
                        contentDescription = null,
                        tint = Color.White,
                        modifier = Modifier.align(Alignment.CenterEnd),
                    )
                    SwipeToDismissBoxValue.Settled -> {}
                }
            }
        },
        onDismiss = { direction ->
            if (direction == SwipeToDismissBoxValue.EndToStart) {
                Engine.edit { NativePlaylist.remove(row) }
            } else {
                // Queueing leaves the row where it is.
                Engine.edit { NativePlaylist.toggleQueued(row) }
                scope.launch { swipe.reset() }
            }
        },
    ) {
        Box {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                modifier = Modifier
                    .fillMaxWidth()
                    .background(MaterialTheme.colorScheme.surface)
                    .combinedClickable(
                        onClick = { Engine.playRow(row) },
                        onLongClick = {
                            haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                            menu = true
                        },
                    )
                    .padding(horizontal = 16.dp, vertical = 8.dp),
            ) {
                Box(Modifier.width(18.dp), contentAlignment = Alignment.Center) { Status(entry, playing) }
                Spacer(Modifier.width(12.dp))
                ArtworkView(entry.art, 40.dp, 4.dp)
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        entry.title,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        color = if (entry.error) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.onSurface,
                    )
                    val subtitle = listOf(entry.artist, entry.album).filter { it.isNotEmpty() }.joinToString(" — ")
                    if (subtitle.isNotEmpty()) {
                        Text(
                            subtitle,
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
                if (entry.length.isNotEmpty()) {
                    Spacer(Modifier.width(8.dp))
                    Text(entry.length, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                DropdownMenuItem(
                    text = { Text(stringResource(if (entry.queue >= 0) R.string.unqueue else R.string.queue)) },
                    leadingIcon = { Icon(painterResource(R.drawable.ic_playlist_add), contentDescription = null) },
                    onClick = {
                        Engine.edit { NativePlaylist.toggleQueued(row) }
                        menu = false
                    },
                )
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.stop_after_this)) },
                    leadingIcon = { Icon(painterResource(R.drawable.ic_stop_circle), contentDescription = null) },
                    trailingIcon = { Switch(checked = entry.stopAfter, onCheckedChange = null) },
                    onClick = {
                        Engine.edit { NativePlaylist.toggleStopAfter(row) }
                        menu = false
                    },
                )
                HorizontalDivider()
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.remove), color = MaterialTheme.colorScheme.error) },
                    leadingIcon = {
                        Icon(painterResource(R.drawable.ic_delete), contentDescription = null, tint = MaterialTheme.colorScheme.error)
                    },
                    onClick = {
                        menu = false
                        Engine.edit { NativePlaylist.remove(row) }
                    },
                )
            }
        }
    }
}

/** What plays, what failed, where in the queue, or that playback stops after it. */
@Composable
private fun Status(entry: RowData, playing: Boolean) {
    when {
        entry.current -> Icon(
            painterResource(if (playing) R.drawable.ic_volume_up else R.drawable.ic_volume_mute),
            contentDescription = null,
            tint = MaterialTheme.colorScheme.primary,
            modifier = Modifier.size(18.dp),
        )
        entry.error -> Icon(
            painterResource(R.drawable.ic_warning),
            contentDescription = null,
            tint = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.size(18.dp),
        )
        entry.queue >= 0 -> Text(
            (entry.queue + 1).toString(),
            style = MaterialTheme.typography.labelSmall,
            fontWeight = FontWeight.Bold,
            color = Indigo,
        )
        entry.stopAfter -> Icon(
            painterResource(R.drawable.ic_stop_circle),
            contentDescription = null,
            tint = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.size(18.dp),
        )
    }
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
                placeholder = { Text("https://") },
                isError = invalid,
                supportingText = { Text(stringResource(if (invalid) R.string.add_url_invalid else R.string.add_url_hint)) },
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
