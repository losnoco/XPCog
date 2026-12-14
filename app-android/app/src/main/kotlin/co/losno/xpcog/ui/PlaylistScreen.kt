package co.losno.xpcog.ui

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.detectDragGestures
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
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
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
import androidx.compose.material3.TextField
import androidx.compose.material3.TextFieldDefaults
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.rememberSwipeToDismissBoxState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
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
import androidx.compose.ui.zIndex
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.engine.NativePlaylist.Field
import co.losno.xpcog.engine.NativePlaylist.PlaylistInfo
import co.losno.xpcog.engine.NativePreferences
import kotlinx.coroutines.launch

/** MobileCog's colour for what is queued (SwiftUI's indigo). */
private val Indigo = Color(0xFF5856D6)

/** What a row shows beside its title, as MobileCog's More menu sets it; kept on this device only. */
private class ViewOptions(context: Context) {
    private val stored = context.getSharedPreferences("view", Context.MODE_PRIVATE)
    var showsArt by mutableStateOf(stored.getBoolean(ART, true))
        private set
    /** 0 off, 1 the row's position, 2 the track number. */
    var numbering by mutableIntStateOf(stored.getInt(NUMBERING, 0))
        private set

    fun changeShowsArt(value: Boolean) {
        showsArt = value
        stored.edit().putBoolean(ART, value).apply()
    }

    fun changeNumbering(value: Int) {
        numbering = value
        stored.edit().putInt(NUMBERING, value).apply()
    }

    private companion object {
        // MobileCog's own @AppStorage keys.
        const val ART = "showsPlaylistArt"
        const val NUMBERING = "playlistNumbering"
    }
}

/**
 * A row being dragged in Edit mode: which, how far, where it would land, and
 * so how far each row between has to make way.
 */
private class Reorder {
    var from by mutableIntStateOf(-1)
    var offset by mutableFloatStateOf(0f)
    var target by mutableIntStateOf(-1)
    var size by mutableIntStateOf(0)

    fun shift(row: Int): Float = when {
        from < 0 || row == from -> 0f
        target > from && row in (from + 1)..target -> -size.toFloat()
        target < from && row in target until from -> size.toFloat()
        else -> 0f
    }

    fun start(row: Int, list: LazyListState) {
        from = row
        target = row
        offset = 0f
        size = list.layoutInfo.visibleItemsInfo.firstOrNull { it.index == row }?.size ?: 0
    }

    fun drag(dy: Float, list: LazyListState, rows: Int) {
        offset += dy
        val dragged = list.layoutInfo.visibleItemsInfo.firstOrNull { it.index == from } ?: return
        val centre = dragged.offset + dragged.size / 2 + offset
        list.layoutInfo.visibleItemsInfo
            .firstOrNull { it.index < rows && centre >= it.offset && centre < it.offset + it.size }
            ?.let { target = it.index }
    }

    fun finish() {
        if (from >= 0 && target >= 0 && target != from) {
            val (moving, to) = from to target
            Engine.edit { NativePlaylist.moveRow(moving, to) }
        }
        from = -1
        target = -1
        offset = 0f
    }
}

/** What a row's menu can ask of the screen around it. */
private class RowActions(
    val onInfo: (row: Int, art: String) -> Unit,
    val onSearch: (String) -> Unit,
    val onNewPlaylist: (row: Int) -> Unit,
)

/**
 * The playlist, after MobileCog's (iOS/App/PlaylistView.swift): art, title,
 * artist and album, and the length on each row, with a mark for what plays,
 * what is queued and what stops; a tap plays, a swipe right queues, a swipe
 * left removes, and a hold offers the rest. The title switches playlists;
 * search narrows the rows; Edit reorders them. What plays sits in a bar at
 * the foot, which [bottomBar] draws.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PlaylistScreen(
    state: Engine.State,
    onAdd: () -> Unit,
    onPreferences: () -> Unit,
    bottomBar: @Composable () -> Unit,
) {
    val context = LocalContext.current
    val options = remember { ViewOptions(context) }
    var askingForUrl by remember { mutableStateOf(false) }
    var confirmingClear by remember { mutableStateOf(false) }
    var showingEqualizer by remember { mutableStateOf(false) }
    var managing by remember { mutableStateOf(false) }
    var prompt by remember { mutableStateOf<PlaylistPrompt?>(null) }
    var info by remember { mutableStateOf<Pair<Int, String>?>(null) }
    var searching by rememberSaveable { mutableStateOf(false) }
    var query by rememberSaveable { mutableStateOf("") }
    var editing by rememberSaveable { mutableStateOf(false) }

    LaunchedEffect(query) { Engine.edit { NativePlaylist.setFilter(query) } }
    val closeSearch = {
        searching = false
        query = ""
    }
    BackHandler(enabled = searching) { closeSearch() }
    BackHandler(enabled = editing) { editing = false }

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
    if (managing) {
        ManagePlaylists(state.playlistRevision, onPrompt = { prompt = it }, onDismiss = { managing = false })
    }
    info?.let { (row, art) ->
        ModalBottomSheet(onDismissRequest = { info = null }) { InfoPanel(row, state.playlistRevision, art) }
    }
    PlaylistPromptDialog(prompt, onDismiss = { prompt = null })

    val actions = remember {
        RowActions(
            onInfo = { row, art -> info = row to art },
            onSearch = {
                searching = true
                query = it
            },
            onNewPlaylist = { prompt = PlaylistPrompt.New(it) },
        )
    }
    val sorted = remember(state.playlistRevision) { NativePlaylist.sortColumn() != NativePlaylist.Column.NONE }
    // Reordering moves the playlist's own rows: not through a search or a sort.
    val canReorder = !sorted && query.isEmpty()
    if (editing && !canReorder) editing = false

    Scaffold(
        topBar = {
            Column {
                when {
                    searching -> SearchBar(query, onQuery = { query = it }, onClose = closeSearch)
                    editing -> TopAppBar(
                        title = { PlaylistTitle(state.playlistRevision, onPrompt = { prompt = it }, onManage = { managing = true }) },
                        actions = { TextButton(onClick = { editing = false }) { Text(stringResource(R.string.done)) } },
                    )
                    else -> TopAppBar(
                        title = { PlaylistTitle(state.playlistRevision, onPrompt = { prompt = it }, onManage = { managing = true }) },
                        actions = {
                            IconButton(onClick = { searching = true }) {
                                Icon(painterResource(R.drawable.ic_search), contentDescription = stringResource(R.string.search))
                            }
                            IconButton(onClick = onAdd) {
                                Icon(painterResource(R.drawable.ic_add), contentDescription = stringResource(R.string.add_music))
                            }
                            PlaylistMenu(
                                state = state,
                                options = options,
                                canReorder = canReorder,
                                onEdit = { editing = true },
                                onAddUrl = { askingForUrl = true },
                                onEqualizer = { showingEqualizer = true },
                                onPreferences = onPreferences,
                                onClear = { confirmingClear = true },
                            )
                        },
                    )
                }
                AnimatedVisibility(visible = state.scanning, enter = expandVertically(), exit = shrinkVertically()) {
                    Adding(state)
                }
            }
        },
        bottomBar = bottomBar,
    ) { padding ->
        if (state.rowCount == 0) {
            when {
                query.isNotEmpty() -> Text(
                    stringResource(R.string.no_results),
                    style = MaterialTheme.typography.titleMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.fillMaxWidth().padding(padding).padding(top = 48.dp),
                )
                // Not while files are being added: the bar above says what is
                // happening, and the rows are on their way.
                !state.scanning -> NoMusic(Modifier.padding(padding), onAdd)
            }
            return@Scaffold
        }
        val list = rememberLazyListState()
        val reorder = remember { Reorder() }
        // Follow the playing track onto the screen when it changes.
        LaunchedEffect(state.currentRow) {
            if (state.currentRow >= 0 && query.isEmpty()) {
                list.animateScrollToItem((state.currentRow - 2).coerceAtLeast(0))
            }
        }
        val playlists = remember(state.playlistRevision) { NativePlaylist.playlistList() }
        LazyColumn(state = list, modifier = Modifier.fillMaxSize().padding(padding)) {
            items(count = state.rowCount) { row ->
                val dragging = reorder.from == row
                Box(
                    Modifier
                        .zIndex(if (dragging) 1f else 0f)
                        .graphicsLayer {
                            translationY = if (dragging) reorder.offset else reorder.shift(row)
                            shadowElevation = if (dragging) 8.dp.toPx() else 0f
                        },
                ) {
                    // A fresh swipe state for each row's contents: a removal moves
                    // the next row into this slot, and it must not arrive swiped.
                    key(row, state.playlistRevision) {
                        PlaylistRow(
                            row = row,
                            revision = state.playlistRevision,
                            playing = state.audible,
                            options = options,
                            playlists = playlists,
                            actions = actions,
                            handle = if (editing) {
                                Modifier.pointerInput(row) {
                                    detectDragGestures(
                                        onDragStart = { reorder.start(row, list) },
                                        onDrag = { change, amount ->
                                            change.consume()
                                            reorder.drag(amount.y, list, state.rowCount)
                                        },
                                        onDragEnd = { reorder.finish() },
                                        onDragCancel = { reorder.finish() },
                                    )
                                }
                            } else {
                                null
                            },
                        )
                    }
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

/** The top bar while searching: title, artist and album, as the desktop's filter matches them. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun SearchBar(query: String, onQuery: (String) -> Unit, onClose: () -> Unit) {
    val focus = remember { FocusRequester() }
    LaunchedEffect(Unit) { focus.requestFocus() }
    TopAppBar(
        navigationIcon = {
            IconButton(onClick = onClose) {
                Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
            }
        },
        title = {
            TextField(
                value = query,
                onValueChange = onQuery,
                singleLine = true,
                placeholder = { Text(stringResource(R.string.search_prompt)) },
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                colors = TextFieldDefaults.colors(
                    focusedContainerColor = Color.Transparent,
                    unfocusedContainerColor = Color.Transparent,
                    focusedIndicatorColor = Color.Transparent,
                    unfocusedIndicatorColor = Color.Transparent,
                ),
                modifier = Modifier.fillMaxWidth().focusRequester(focus),
            )
        },
        actions = {
            if (query.isNotEmpty()) {
                IconButton(onClick = { onQuery("") }) {
                    Icon(painterResource(R.drawable.ic_close), contentDescription = stringResource(R.string.clear))
                }
            }
        },
    )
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
private val numberingNames = listOf(R.string.mode_off, R.string.position, R.string.track)
private val sortChoices = listOf(
    NativePlaylist.Column.NONE to R.string.playlist_order,
    NativePlaylist.Column.TITLE to R.string.title,
    NativePlaylist.Column.ARTIST to R.string.artist,
    NativePlaylist.Column.ALBUM to R.string.album,
    NativePlaylist.Column.TRACK to R.string.track,
    NativePlaylist.Column.LENGTH to R.string.length,
)

/** A row that opens a level of its own, showing what is chosen there. */
@Composable
private fun LevelItem(label: Int, icon: Int, chosen: String, onClick: () -> Unit) {
    DropdownMenuItem(
        text = { Text(stringResource(label)) },
        leadingIcon = { Icon(painterResource(icon), contentDescription = null) },
        trailingIcon = {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(chosen, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Icon(painterResource(R.drawable.ic_chevron_right), contentDescription = null)
            }
        },
        onClick = onClick,
    )
}

/** One choice of several, marked when it is the one chosen. */
@Composable
private fun ChoiceItem(label: String, selected: Boolean, onClick: () -> Unit) {
    DropdownMenuItem(
        text = { Text(label) },
        leadingIcon = { RadioButton(selected = selected, onClick = null) },
        onClick = onClick,
    )
}

/**
 * MobileCog's More menu: shuffle, repeat, sort, art and numbers; Edit,
 * adding a URL, reading tags again; the equaliser, settings and clearing.
 */
@Composable
private fun PlaylistMenu(
    state: Engine.State,
    options: ViewOptions,
    canReorder: Boolean,
    onEdit: () -> Unit,
    onAddUrl: () -> Unit,
    onEqualizer: () -> Unit,
    onPreferences: () -> Unit,
    onClear: () -> Unit,
) {
    // Pickers open a level of their own, as MobileCog's menu pickers do; ""
    // is the top level and null a closed menu.
    var level by remember { mutableStateOf<String?>(null) }
    val close = { level = null }
    IconButton(onClick = { level = "" }) {
        Icon(painterResource(R.drawable.ic_more_vert), contentDescription = stringResource(R.string.more))
    }
    DropdownMenu(expanded = level != null, onDismissRequest = close) {
        when (val key = level) {
            "shuffle", "repeat" -> {
                val names = if (key == "shuffle") shuffleNames else repeatNames
                val chosen = NativePreferences.get(key).toIntOrNull() ?: 0
                names.forEachIndexed { index, label ->
                    ChoiceItem(stringResource(label), index == chosen) {
                        Engine.edit { NativePreferences.set(key, index.toString()) }
                        close()
                    }
                }
                return@DropdownMenu
            }
            "sort" -> {
                val chosen = NativePlaylist.sortColumn()
                sortChoices.forEach { (column, label) ->
                    ChoiceItem(stringResource(label), column == chosen) {
                        Engine.edit { NativePlaylist.setSort(column, true) }
                        close()
                    }
                }
                return@DropdownMenu
            }
            "numbers" -> {
                numberingNames.forEachIndexed { index, label ->
                    ChoiceItem(stringResource(label), index == options.numbering) {
                        options.changeNumbering(index)
                        close()
                    }
                }
                return@DropdownMenu
            }
        }
        val shuffle = remember(state.stateRevision) { NativePreferences.get("shuffle").toIntOrNull() ?: 0 }
        val repeat = remember(state.stateRevision) { NativePreferences.get("repeat").toIntOrNull() ?: 3 }
        val sort = remember(state.playlistRevision) { NativePlaylist.sortColumn() }
        LevelItem(R.string.shuffle, R.drawable.ic_shuffle, stringResource(shuffleNames[shuffle.coerceIn(0, 2)])) { level = "shuffle" }
        LevelItem(
            R.string.repeat,
            if (repeat == 1) R.drawable.ic_repeat_one else R.drawable.ic_repeat,
            stringResource(repeatNames[repeat.coerceIn(0, 3)]),
        ) { level = "repeat" }
        LevelItem(
            R.string.sort_by,
            R.drawable.ic_sort,
            stringResource(sortChoices.firstOrNull { it.first == sort }?.second ?: R.string.playlist_order),
        ) { level = "sort" }
        DropdownMenuItem(
            text = { Text(stringResource(R.string.album_art)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_image), contentDescription = null) },
            trailingIcon = { Checkbox(checked = options.showsArt, onCheckedChange = null) },
            onClick = { options.changeShowsArt(!options.showsArt) },
        )
        LevelItem(R.string.numbers, R.drawable.ic_tag, stringResource(numberingNames[options.numbering.coerceIn(0, 2)])) { level = "numbers" }
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.edit)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_drag_handle), contentDescription = null) },
            enabled = canReorder && state.rowCount > 1,
            onClick = {
                close()
                onEdit()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.add_url)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_link), contentDescription = null) },
            onClick = {
                close()
                onAddUrl()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.reload_tags)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_refresh), contentDescription = null) },
            enabled = state.rowCount > 0,
            onClick = {
                close()
                Engine.edit { NativePlaylist.reloadTags() }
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
    val track = fields.getOrElse(Field.TRACK) { "" }
}

/**
 * One row, read from the engine's playlist view when it scrolls into sight
 * and again only when the playlist has changed. With a [handle], the row is
 * in Edit mode: it is dragged by that, and taps and swipes are off.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun PlaylistRow(
    row: Int,
    revision: Long,
    playing: Boolean,
    options: ViewOptions,
    playlists: List<PlaylistInfo>,
    actions: RowActions,
    handle: Modifier?,
) {
    val entry = remember(row, revision) { RowData(NativePlaylist.row(row)) }
    val swipe = rememberSwipeToDismissBoxState()
    val scope = rememberCoroutineScope()
    var menu by remember { mutableStateOf<String?>(null) }
    val haptics = LocalHapticFeedback.current
    val editing = handle != null

    SwipeToDismissBox(
        state = swipe,
        gesturesEnabled = !editing,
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
                    .then(
                        if (editing) {
                            Modifier
                        } else {
                            Modifier.combinedClickable(
                                onClick = { Engine.playRow(row) },
                                onLongClick = {
                                    haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                                    menu = ""
                                },
                            )
                        },
                    )
                    .padding(start = 16.dp, end = if (editing) 4.dp else 16.dp, top = 8.dp, bottom = 8.dp),
            ) {
                Box(Modifier.width(18.dp), contentAlignment = Alignment.Center) { Status(entry, playing) }
                val number = when (options.numbering) {
                    1 -> (row + 1).toString()
                    2 -> entry.track
                    else -> null
                }
                if (number != null) {
                    Spacer(Modifier.width(8.dp))
                    Text(
                        number,
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        textAlign = TextAlign.End,
                        maxLines = 1,
                        modifier = Modifier.width(28.dp),
                    )
                }
                Spacer(Modifier.width(12.dp))
                if (options.showsArt) {
                    ArtworkView(entry.art, 40.dp, 4.dp)
                    Spacer(Modifier.width(12.dp))
                }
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
                if (handle != null) {
                    Box(handle.size(48.dp), contentAlignment = Alignment.Center) {
                        Icon(
                            painterResource(R.drawable.ic_drag_handle),
                            contentDescription = stringResource(R.string.move),
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
            RowMenu(row, entry, menu, playlists, actions, onLevel = { menu = it })
        }
    }
}

/** A row's menu, after MobileCog's context menu; "playlists" is Add to Playlist's level. */
@Composable
private fun RowMenu(
    row: Int,
    entry: RowData,
    level: String?,
    playlists: List<PlaylistInfo>,
    actions: RowActions,
    onLevel: (String?) -> Unit,
) {
    val close = { onLevel(null) }
    DropdownMenu(expanded = level != null, onDismissRequest = close) {
        if (level == "playlists") {
            playlists.filter { !it.shown }.forEach { playlist ->
                DropdownMenuItem(
                    text = { Text(playlist.title, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    onClick = {
                        Engine.edit { NativePlaylist.copyToPlaylist(row, playlist.id) }
                        close()
                    },
                )
            }
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text(stringResource(R.string.new_playlist_ellipsis)) },
                leadingIcon = { Icon(painterResource(R.drawable.ic_add), contentDescription = null) },
                onClick = {
                    close()
                    actions.onNewPlaylist(row)
                },
            )
            return@DropdownMenu
        }
        DropdownMenuItem(
            text = { Text(stringResource(if (entry.queue >= 0) R.string.unqueue else R.string.queue)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_playlist_add), contentDescription = null) },
            onClick = {
                Engine.edit { NativePlaylist.toggleQueued(row) }
                close()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.stop_after_this)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_stop_circle), contentDescription = null) },
            trailingIcon = { Switch(checked = entry.stopAfter, onCheckedChange = null) },
            onClick = {
                Engine.edit { NativePlaylist.toggleStopAfter(row) }
                close()
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.get_info)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_info), contentDescription = null) },
            onClick = {
                close()
                actions.onInfo(row, entry.art)
            },
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.search_for_artist)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_mic), contentDescription = null) },
            enabled = entry.artist.isNotEmpty(),
            onClick = {
                close()
                actions.onSearch(entry.artist)
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.search_for_album)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_album), contentDescription = null) },
            enabled = entry.album.isNotEmpty(),
            onClick = {
                close()
                actions.onSearch(entry.album)
            },
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.add_to_playlist)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_queue_music), contentDescription = null) },
            trailingIcon = { Icon(painterResource(R.drawable.ic_chevron_right), contentDescription = null) },
            onClick = { onLevel("playlists") },
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.remove), color = MaterialTheme.colorScheme.error) },
            leadingIcon = {
                Icon(painterResource(R.drawable.ic_delete), contentDescription = null, tint = MaterialTheme.colorScheme.error)
            },
            onClick = {
                close()
                Engine.edit { NativePlaylist.remove(row) }
            },
        )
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
