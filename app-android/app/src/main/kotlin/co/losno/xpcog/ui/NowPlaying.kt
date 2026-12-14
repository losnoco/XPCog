package co.losno.xpcog.ui

import android.app.Activity
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.ui.platform.LocalContext
import androidx.compose.material3.Checkbox
import co.losno.xpcog.engine.NativeEngine
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInWindow
import androidx.window.layout.FoldingFeature
import androidx.window.layout.WindowInfoTracker
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.engine.NativePreferences
import co.losno.xpcog.engine.Seeking
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

// The Now Playing screen and the bar that opens it, after MobileCog's
// (iOS/App/NowPlayingView.swift): the art, what plays and the controls over a
// gradient in the album's colours, and the same layout and behaviour --
// held transport buttons that seek, shuffle and repeat that cycle on a tap and
// offer every mode on a hold, and what is used less in a menu.

/** The album's colours as a dark scheme, with its accent; the app's own scheme without art. */
@Composable
fun AlbumTheme(palette: AlbumPalette?, content: @Composable () -> Unit) {
    if (palette == null) {
        content()
        return
    }
    val accent by animateColorAsState(palette.accent, tween(600), label = "accent")
    val scheme: ColorScheme = darkColorScheme(
        primary = accent,
        onPrimary = Color.Black,
        secondary = accent,
        surface = palette.bottom,
        surfaceContainerLow = palette.bottom,
        surfaceContainer = palette.bottom,
        surfaceContainerHigh = palette.top,
        onSurface = Color.White,
        onSurfaceVariant = Color.White.copy(alpha = 0.7f),
        surfaceVariant = Color.White.copy(alpha = 0.12f),
    )
    MaterialTheme(colorScheme = scheme, typography = MaterialTheme.typography) {
        CompositionLocalProvider(LocalContentColor provides Color.White, content = content)
    }
}

/** The album's gradient, top to bottom; it fades from one album's to the next's. */
@Composable
private fun Modifier.albumBackground(palette: AlbumPalette?, vertical: Boolean = true): Modifier {
    val surface = MaterialTheme.colorScheme.surface
    val top by animateColorAsState(palette?.top ?: surface, tween(600), label = "top")
    val bottom by animateColorAsState(palette?.bottom ?: surface, tween(600), label = "bottom")
    return background(if (vertical) Brush.verticalGradient(listOf(top, bottom)) else Brush.horizontalGradient(listOf(top, bottom)))
}

/** "3:07", or "1:02:03" past the hour. */
fun formatTime(seconds: Double): String {
    if (!seconds.isFinite() || seconds <= 0) {
        return "0:00"
    }
    val total = seconds.toLong()
    val hours = total / 3600
    val minutes = total / 60 % 60
    val secs = total % 60
    return if (hours > 0) "%d:%02d:%02d".format(hours, minutes, secs) else "%d:%02d".format(minutes, secs)
}

/** The bar along the playlist's foot while something plays; tapped, it opens Now Playing. */
@Composable
fun MiniPlayer(state: Engine.State, artHash: String, onOpen: () -> Unit) {
    val palette = rememberPalette(artHash)
    AlbumTheme(palette) {
        Surface(
            shape = RoundedCornerShape(28.dp),
            shadowElevation = 6.dp,
            color = Color.Transparent,
            modifier = Modifier
                .navigationBarsPadding()
                .padding(horizontal = 16.dp, vertical = 8.dp)
                .fillMaxWidth(),
        ) {
            Row(
                modifier = Modifier
                    .albumBackground(palette, vertical = false)
                    .background(if (palette == null) MaterialTheme.colorScheme.surfaceContainerHigh else Color.Transparent)
                    .clickable(onClick = onOpen)
                    .padding(start = 12.dp, end = 4.dp, top = 8.dp, bottom = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                ArtworkView(artHash, 40.dp, 4.dp)
                Spacer(Modifier.size(12.dp))
                AnimatedContent(
                    targetState = state.title to state.artist,
                    transitionSpec = { fadeIn(tween(350)) togetherWith fadeOut(tween(350)) },
                    modifier = Modifier.weight(1f),
                    label = "what plays",
                ) { (title, artist) ->
                    Column {
                        Text(title, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        if (artist.isNotEmpty()) {
                            Text(
                                artist,
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }
                }
                IconButton(onClick = { Engine.playPause() }) {
                    Icon(
                        painterResource(if (state.audible) R.drawable.ic_pause else R.drawable.ic_play),
                        contentDescription = stringResource(if (state.audible) R.string.pause else R.string.play),
                    )
                }
                IconButton(onClick = { Engine.next() }) {
                    Icon(painterResource(R.drawable.ic_skip_next), contentDescription = stringResource(R.string.next))
                }
            }
        }
    }
}

/** Which sheet Now Playing has open over it. */
enum class NowPlayingSheet { Lyrics, Equalizer, Speed, Info }

/**
 * Now Playing, over the whole screen. Swiped down, Back or the chevron closes
 * it; the sheets it opens are the album's colours too.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun NowPlayingScreen(
    state: Engine.State,
    artHash: String,
    onClose: () -> Unit,
    embedded: Boolean = false,
    fold: Fold? = null,
) {
    val context = LocalContext.current
    val palette = rememberPalette(artHash) ?: if (NowPlayingLook.alwaysDark(context)) NowPlayingLook.dark else null
    var sheet by remember { mutableStateOf<NowPlayingSheet?>(null) }
    val visualizer = remember { VisualizerChoice(context) }
    val dragged = remember { Animatable(0f) }
    val scope = rememberCoroutineScope()
    val closeDistance = with(LocalDensity.current) { 160.dp.toPx() }

    // Light icons over the album's dark colours; without art, the system's
    // own choice, which the rest of the app follows.
    if (!embedded) LightSystemBars(dark = palette != null || isSystemInDarkTheme())

    AlbumTheme(palette) {
        Box(
            Modifier
                .fillMaxSize()
                .graphicsLayer { translationY = dragged.value }
                .albumBackground(palette)
                .pointerInput(embedded) {
                    if (embedded) return@pointerInput
                    detectVerticalDragGestures(
                        onDragEnd = {
                            if (dragged.value > closeDistance) {
                                onClose()
                            } else {
                                scope.launch { dragged.animateTo(0f) }
                            }
                        },
                        onDragCancel = { scope.launch { dragged.animateTo(0f) } },
                    ) { _, amount ->
                        scope.launch { dragged.snapTo((dragged.value + amount).coerceAtLeast(0f)) }
                    }
                },
        ) {
            Column(Modifier.fillMaxSize().statusBarsPadding().navigationBarsPadding()) {
                if (!embedded) {
                    Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                        IconButton(onClick = onClose) {
                            Icon(painterResource(R.drawable.ic_expand_more), contentDescription = stringResource(R.string.close))
                        }
                    }
                }
                var top by remember { mutableFloatStateOf(0f) }
                BoxWithConstraints(
                    Modifier
                        .fillMaxWidth()
                        .weight(1f)
                        .onGloballyPositioned { top = it.positionInWindow().y },
                ) {
                    val density = LocalDensity.current
                    val width = maxWidth
                    val height = maxHeight
                    // Half folded, with the hinge across the screen: the art
                    // above it, the controls below, where a hand reaches.
                    val hinge = fold?.let {
                        with(density) { (it.top - top).toDp() to (it.bottom - it.top).toDp() }
                    }?.takeIf { (above, _) -> above > 120.dp && above < height - 120.dp }
                    // Short of height, the controls close up and the buttons shrink.
                    val compact = height < 560.dp
                    val controls: @Composable () -> Unit = {
                        Column(horizontalAlignment = Alignment.CenterHorizontally, modifier = Modifier.widthIn(max = 720.dp)) {
                            WhatPlays(state, compact)
                            Spacer(Modifier.height(if (compact) 8.dp else 16.dp))
                            ProgressBar(state)
                            Spacer(Modifier.height(if (compact) 8.dp else 24.dp))
                            Transport(state, palette != null, compact)
                            Spacer(Modifier.height(if (compact) 8.dp else 24.dp))
                            ModeRow(state, visualizer, onSheet = { sheet = it })
                        }
                    }
                    when {
                        hinge != null -> {
                            val (above, thickness) = hinge
                            Column(Modifier.fillMaxSize(), horizontalAlignment = Alignment.CenterHorizontally) {
                                Box(Modifier.fillMaxWidth().height(above), contentAlignment = Alignment.Center) {
                                    ArtAndVisualizer(artHash, minOf(width - 64.dp, above - 32.dp, 560.dp), state, visualizer, palette)
                                }
                                Spacer(Modifier.height(thickness))
                                Box(Modifier.fillMaxWidth().weight(1f), contentAlignment = Alignment.Center) { controls() }
                            }
                        }
                        // Wider than tall: the art beside the controls, which
                        // keep the width they need; the art takes what is left,
                        // and is left out when that is too little to show.
                        width > height -> Row(
                            Modifier.fillMaxSize().padding(horizontal = 24.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(24.dp, Alignment.CenterHorizontally),
                        ) {
                            val art = minOf(height - 32.dp, width - (if (compact) COMPACT_CONTROLS_WIDTH else CONTROLS_WIDTH) - 72.dp, 560.dp)
                            if (art >= 96.dp) ArtAndVisualizer(artHash, art, state, visualizer, palette)
                            Box(Modifier.weight(1f), contentAlignment = Alignment.Center) { controls() }
                        }
                        else -> Column(
                            Modifier.fillMaxSize(),
                            horizontalAlignment = Alignment.CenterHorizontally,
                            verticalArrangement = Arrangement.SpaceEvenly,
                        ) {
                            ArtAndVisualizer(
                                artHash, minOf(width - 64.dp, height * 0.45f, if (embedded) 560.dp else 360.dp),
                                state, visualizer, palette,
                            )
                            controls()
                        }
                    }
                }
            }
        }

        sheet?.let { shown ->
            ModalBottomSheet(
                onDismissRequest = { sheet = null },
                containerColor = palette?.bottom ?: MaterialTheme.colorScheme.surfaceContainerLow,
            ) {
                when (shown) {
                    NowPlayingSheet.Lyrics -> LyricsPanel(state)
                    NowPlayingSheet.Equalizer -> EqualizerPanel()
                    NowPlayingSheet.Speed -> SpeedPanel()
                    NowPlayingSheet.Info -> InfoPanel(-1, state.stateRevision, "")
                }
            }
        }
    }
}

@Composable
private fun WhatPlays(state: Engine.State, compact: Boolean = false) {
    Column(horizontalAlignment = Alignment.CenterHorizontally, modifier = Modifier.padding(horizontal = 24.dp)) {
        Text(
            state.title,
            style = MaterialTheme.typography.titleLarge,
            fontWeight = FontWeight.Bold,
            maxLines = if (compact) 1 else 2,
            overflow = TextOverflow.Ellipsis,
            textAlign = TextAlign.Center,
        )
        val line = listOf(state.artist, state.album).filter { it.isNotEmpty() }.joinToString(" — ")
        Text(
            line,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            textAlign = TextAlign.Center,
        )
    }
}

/**
 * The position bar and the times, with the track's format between them, or
 * the scrubbing speed while dragged. A hold on the times offers the waveform's
 * settings, as MobileCog's context menu there does.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ProgressBar(state: Engine.State) {
    var scrubbing by remember { mutableStateOf<Double?>(null) }
    var speed by remember { mutableStateOf<ScrubSpeed?>(null) }
    var menu by remember { mutableStateOf(false) }
    val length = state.duration
    val position = scrubbing ?: state.position
    val full = remember(state.stateRevision, state.title) { NativePlaylist.nowFormat(true) }
    val short = remember(state.stateRevision, state.title) { NativePlaylist.nowFormat(false) }
    // Without the bitrate when the whole will not fit, as MobileCog's
    // ViewThatFits has it; tried again for the next track.
    var fits by remember(state.title) { mutableStateOf(true) }
    val format = if (fits) full else short
    val settingsRevision = state.stateRevision
    val showsWaveform = remember(settingsRevision, menu) { NativePreferences.get("waveformSeekBar") == "true" }
    val logarithmic = remember(settingsRevision, menu) { NativePreferences.get("waveformLogScale") == "true" }
    val rectified = remember(settingsRevision, menu) { NativePreferences.get("waveformRectified") == "true" }
    val waveform = remember(state.waveformRevision) { Waveform.parse(NativeEngine.waveform()) }
    Column(Modifier.padding(horizontal = 24.dp)) {
        ScrubBar(
            position = state.position,
            length = length,
            waveform = if (showsWaveform) waveform else null,
            logarithmic = logarithmic,
            rectified = rectified,
            onScrub = { value, how ->
                scrubbing = value
                speed = how
            },
            onSeek = { Engine.seek(it) },
        )
        Spacer(Modifier.height(4.dp))
        Box(
            Modifier
                .fillMaxWidth()
                .combinedClickable(onClick = {}, onLongClick = { menu = true }, indication = null, interactionSource = null),
        ) {
            val style = MaterialTheme.typography.labelMedium
            val color = MaterialTheme.colorScheme.onSurfaceVariant
            val elapsed = formatTime(position)
            val remaining = "-" + formatTime(maxOf(0.0, length - position))
            // The label stays centred, kept clear of the wider of the two
            // times as they are, not as long as they could be.
            val measurer = rememberTextMeasurer()
            val density = LocalDensity.current
            val clear = with(density) {
                maxOf(measurer.measure(elapsed, style).size.width, measurer.measure(remaining, style).size.width).toDp()
            } + 8.dp
            Text(elapsed, style = style, color = color, modifier = Modifier.align(Alignment.CenterStart))
            Text(
                speed?.let { stringResource(it.label) } ?: format,
                style = style,
                color = color,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                onTextLayout = { layout -> if (speed == null && fits && layout.hasVisualOverflow) fits = false },
                modifier = Modifier.align(Alignment.Center).padding(horizontal = clear),
            )
            Text(remaining, style = style, color = color, modifier = Modifier.align(Alignment.CenterEnd))
            DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                WaveformToggle(R.string.show_waveform, showsWaveform, enabled = true) { NativePreferences.set("waveformSeekBar", it) }
                WaveformToggle(R.string.logarithmic_scale, logarithmic, enabled = showsWaveform) { NativePreferences.set("waveformLogScale", it) }
                WaveformToggle(R.string.rectified, rectified, enabled = showsWaveform) { NativePreferences.set("waveformRectified", it) }
            }
        }
    }
}

@Composable
private fun WaveformToggle(label: Int, checked: Boolean, enabled: Boolean, onSet: (String) -> Unit) {
    DropdownMenuItem(
        text = { Text(stringResource(label)) },
        trailingIcon = { Checkbox(checked = checked, onCheckedChange = null, enabled = enabled) },
        enabled = enabled,
        onClick = { Engine.edit { onSet((!checked).toString()) } },
    )
}

@Composable
private fun Transport(state: Engine.State, onArt: Boolean, compact: Boolean = false) {
    val play = if (compact) 64.dp else 80.dp
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(if (compact) 28.dp else 40.dp)) {
        HoldButton(
            icon = R.drawable.ic_skip_previous,
            label = stringResource(R.string.previous),
            size = 40.dp,
            onTap = { Engine.previous() },
            onHold = { held -> if (held) Seeking.beginRewind() else Seeking.endRewind() },
        )
        IconButton(onClick = { Engine.playPause() }, modifier = Modifier.size(play)) {
            Icon(
                painterResource(if (state.audible) R.drawable.ic_pause_circle else R.drawable.ic_play_circle),
                contentDescription = stringResource(if (state.audible) R.string.pause else R.string.play),
                tint = MaterialTheme.colorScheme.primary,
                modifier = Modifier.size(play).shadow(if (onArt) 6.dp else 3.dp, CircleShape, clip = false),
            )
        }
        HoldButton(
            icon = R.drawable.ic_skip_next,
            label = stringResource(R.string.next),
            size = 40.dp,
            onTap = { Engine.next() },
            onHold = { held -> if (held) Seeking.beginFastForward() else Seeking.endFastForward() },
        )
    }
}

/**
 * A button that acts when tapped, and does something else for as long as it
 * is held instead: Next fast-forwards, Previous rewinds.
 */
@Composable
private fun HoldButton(icon: Int, label: String, size: Dp, onTap: () -> Unit, onHold: (Boolean) -> Unit) {
    var pressed by remember { mutableStateOf(false) }
    val haptics = LocalHapticFeedback.current
    val scope = rememberCoroutineScope()
    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .size(size + 16.dp)
            .alpha(if (pressed) 0.4f else 1f)
            .pointerInput(Unit) {
                detectTapGestures(onPress = {
                    pressed = true
                    var holding = false
                    val waiting: Job = scope.launch {
                        delay(400)
                        holding = true
                        haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                        onHold(true)
                    }
                    val released = tryAwaitRelease()
                    waiting.cancel()
                    pressed = false
                    if (holding) {
                        onHold(false)
                    } else if (released) {
                        onTap()
                    }
                })
            },
    ) {
        Icon(painterResource(icon), contentDescription = label, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(size))
    }
}

/**
 * Shuffle, repeat, lyrics and the rest, each an equal share of the width. What
 * is used less is in the menu, where it is named rather than only drawn.
 */
@Composable
private fun ModeRow(state: Engine.State, visualizer: VisualizerChoice, onSheet: (NowPlayingSheet) -> Unit) {
    var shuffle by remember(state.stateRevision) { mutableIntStateOf(NativePreferences.get("shuffle").toIntOrNull() ?: 0) }
    var repeat by remember(state.stateRevision) { mutableIntStateOf(NativePreferences.get("repeat").toIntOrNull() ?: 3) }
    val shuffleNames = listOf(R.string.mode_off, R.string.mode_albums, R.string.mode_all)
    val repeatNames = listOf(R.string.mode_off, R.string.mode_one, R.string.mode_album, R.string.mode_all)

    Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp), verticalAlignment = Alignment.CenterVertically) {
        ModeButton(
            icon = R.drawable.ic_shuffle,
            label = stringResource(R.string.shuffle),
            on = shuffle != 0,
            badge = if (shuffle == 1) "A" else null,
            choices = shuffleNames,
            chosen = shuffle,
            onTap = {
                // Off, albums, all, off: MobileCog's order.
                shuffle = (shuffle + 1) % 3
                NativePreferences.set("shuffle", shuffle.toString())
            },
            onChoose = {
                shuffle = it
                NativePreferences.set("shuffle", it.toString())
            },
            modifier = Modifier.weight(1f),
        )
        ModeButton(
            icon = if (repeat == 1) R.drawable.ic_repeat_one else R.drawable.ic_repeat,
            label = stringResource(R.string.repeat),
            on = repeat != 0,
            badge = if (repeat == 2) "A" else null,
            choices = repeatNames,
            chosen = repeat,
            onTap = {
                // None, one, album, all, none.
                repeat = (repeat + 1) % 4
                NativePreferences.set("repeat", repeat.toString())
            },
            onChoose = {
                repeat = it
                NativePreferences.set("repeat", it.toString())
            },
            modifier = Modifier.weight(1f),
        )
        Box(Modifier.weight(1f), contentAlignment = Alignment.Center) {
            IconButton(onClick = { onSheet(NowPlayingSheet.Lyrics) }) {
                Icon(
                    painterResource(R.drawable.ic_lyrics),
                    contentDescription = stringResource(R.string.lyrics),
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
        Box(Modifier.weight(1f), contentAlignment = Alignment.Center) {
            MoreMenu(state, visualizer, onSheet)
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ModeButton(
    icon: Int,
    label: String,
    on: Boolean,
    badge: String?,
    choices: List<Int>,
    chosen: Int,
    onTap: () -> Unit,
    onChoose: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    var menu by remember { mutableStateOf(false) }
    val haptics = LocalHapticFeedback.current
    val tint by animateColorAsState(
        if (on) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
        label = "mode",
    )
    Box(modifier, contentAlignment = Alignment.Center) {
        Box(
            contentAlignment = Alignment.Center,
            modifier = Modifier
                .size(48.dp)
                .clip(CircleShape)
                .combinedClickable(
                    onClickLabel = label,
                    onClick = onTap,
                    onLongClick = {
                        haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                        menu = true
                    },
                ),
        ) {
            Icon(painterResource(icon), contentDescription = label, tint = tint)
            if (badge != null) {
                Text(
                    badge,
                    fontSize = 9.sp,
                    fontWeight = FontWeight.Black,
                    color = MaterialTheme.colorScheme.surface,
                    textAlign = TextAlign.Center,
                    modifier = Modifier
                        .align(Alignment.Center)
                        .offset(x = 10.dp, y = (-8).dp)
                        .size(14.dp)
                        .background(tint, CircleShape),
                )
            }
        }
        DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
            choices.forEachIndexed { index, name ->
                DropdownMenuItem(
                    text = { Text(stringResource(name)) },
                    leadingIcon = { RadioButton(selected = index == chosen, onClick = null) },
                    onClick = {
                        onChoose(index)
                        menu = false
                    },
                )
            }
        }
    }
}

/** Stop after this, the equaliser and the speed; lit while any of them changes what plays. */
@Composable
private fun MoreMenu(state: Engine.State, visualizer: VisualizerChoice, onSheet: (NowPlayingSheet) -> Unit) {
    var open by remember { mutableStateOf(false) }
    var picking by remember { mutableStateOf(false) }
    val stopsAfter = remember(state.stateRevision, state.playlistRevision, open) { NativePlaylist.stopsAfterCurrent() }
    val equalizerOn = remember(state.stateRevision, open) { NativePreferences.get("GraphicEQenable") == "true" }
    val speedChanged = remember(state.stateRevision, open) { speedIsChanged() }
    val lit = stopsAfter || equalizerOn || speedChanged
    IconButton(onClick = { open = true }) {
        Icon(
            painterResource(R.drawable.ic_more_vert),
            contentDescription = stringResource(R.string.more),
            tint = if (lit) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
    DropdownMenu(expanded = open, onDismissRequest = { open = false; picking = false }) {
        if (picking) {
            listOf(null to R.string.mode_off, VisualizerStyle.Spectrum to R.string.spectrum, VisualizerStyle.Oscilloscope to R.string.oscilloscope)
                .forEach { (style, label) ->
                    DropdownMenuItem(
                        text = { Text(stringResource(label)) },
                        leadingIcon = { RadioButton(selected = visualizer.style == style, onClick = null) },
                        onClick = {
                            visualizer.choose(style)
                            open = false
                            picking = false
                        },
                    )
                }
            return@DropdownMenu
        }
        DropdownMenuItem(
            text = { Text(stringResource(R.string.stop_after_this)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_stop_circle), contentDescription = null) },
            trailingIcon = { Switch(checked = stopsAfter, onCheckedChange = null) },
            onClick = {
                Engine.edit { NativePlaylist.toggleStopAfter(-1) }
                open = false
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.equalizer)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_tune), contentDescription = null) },
            trailingIcon = { Text(stringResource(if (equalizerOn) R.string.mode_on else R.string.mode_off)) },
            onClick = {
                onSheet(NowPlayingSheet.Equalizer)
                open = false
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.speed)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_speed), contentDescription = null) },
            trailingIcon = { Text(stringResource(if (speedChanged) R.string.mode_on else R.string.mode_off)) },
            onClick = {
                onSheet(NowPlayingSheet.Speed)
                open = false
            },
        )
        val showsWaveform = remember(state.stateRevision, open) { NativePreferences.get("waveformSeekBar") == "true" }
        DropdownMenuItem(
            text = { Text(stringResource(R.string.show_waveform)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_waveform), contentDescription = null) },
            trailingIcon = { Switch(checked = showsWaveform, onCheckedChange = null) },
            onClick = {
                Engine.edit { NativePreferences.set("waveformSeekBar", (!showsWaveform).toString()) }
                open = false
            },
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.visualizer)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_graphic_eq), contentDescription = null) },
            trailingIcon = {
                Text(
                    stringResource(
                        when (visualizer.style) {
                            VisualizerStyle.Spectrum -> R.string.spectrum
                            VisualizerStyle.Oscilloscope -> R.string.oscilloscope
                            null -> R.string.mode_off
                        },
                    ),
                )
            },
            onClick = { picking = true },
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.get_info)) },
            leadingIcon = { Icon(painterResource(R.drawable.ic_info), contentDescription = null) },
            onClick = {
                onSheet(NowPlayingSheet.Info)
                open = false
            },
        )
    }
}

/** Whether the speed is anything but normal: an engine on, and a pitch or tempo off 1. */
private fun speedIsChanged(): Boolean {
    if (NativePreferences.get("rubberbandEngine") == "disabled") {
        return false
    }
    val off = { key: String -> (NativePreferences.get(key).toDoubleOrNull() ?: 1.0).let { it < 0.995 || it > 1.005 } }
    return off("tempo") || off("pitch")
}

/**
 * The status and navigation bars' icons in white over a dark screen, for as
 * long as the caller is shown, and as they were again afterwards.
 */
@Composable
private fun LightSystemBars(dark: Boolean) {
    val view = LocalView.current
    DisposableEffect(view, dark) {
        val window = (view.context as? Activity)?.window ?: return@DisposableEffect onDispose {}
        val controller = WindowCompat.getInsetsController(window, view)
        val status = controller.isAppearanceLightStatusBars
        val navigation = controller.isAppearanceLightNavigationBars
        controller.isAppearanceLightStatusBars = !dark
        controller.isAppearanceLightNavigationBars = !dark
        onDispose {
            controller.isAppearanceLightStatusBars = status
            controller.isAppearanceLightNavigationBars = navigation
        }
    }
}

/** Which visualiser rises over the art, if any; kept on the device under MobileCog's keys. */
class VisualizerChoice(context: android.content.Context) {
    private val stored = context.getSharedPreferences("view", android.content.Context.MODE_PRIVATE)
    var style by mutableStateOf(
        if (stored.getBoolean("showsVisualizer", false)) {
            VisualizerStyle.entries.firstOrNull { it.name == stored.getString("visualizerStyle", "") } ?: VisualizerStyle.Spectrum
        } else {
            null
        },
    )
        private set

    fun choose(choice: VisualizerStyle?) {
        style = choice
        stored.edit().putBoolean("showsVisualizer", choice != null).apply {
            if (choice != null) putString("visualizerStyle", choice.name)
        }.apply()
    }
}

/**
 * MobileCog's Always Dark: a track without art shows Now Playing in dark
 * colours too, as a track with art does in the album's. Kept on the device,
 * under MobileCog's key.
 */
object NowPlayingLook {
    private const val KEY = "nowPlayingAlwaysDark"
    /** The colours a track without art takes when Always Dark is on. */
    val dark = AlbumPalette(top = Color(0xFF2C2C30), bottom = Color(0xFF121214), accent = Color(0xFFEBEBEB))

    private fun stored(context: android.content.Context) =
        context.getSharedPreferences("view", android.content.Context.MODE_PRIVATE)

    fun alwaysDark(context: android.content.Context) = stored(context).getBoolean(KEY, false)

    fun setAlwaysDark(context: android.content.Context, on: Boolean) {
        stored(context).edit().putBoolean(KEY, on).apply()
    }
}

/** What the controls need across, beside the art: the transport and the mode row with room. */
private val CONTROLS_WIDTH = 340.dp

/** The same, with the compact transport: the cover screen and a short landscape window. */
private val COMPACT_CONTROLS_WIDTH = 300.dp

/** The art, with the visualiser rising over its lower half when one is on. */
@Composable
private fun ArtAndVisualizer(artHash: String, art: Dp, state: Engine.State, visualizer: VisualizerChoice, palette: AlbumPalette?) {
    Box(Modifier.shadow(12.dp, RoundedCornerShape(16.dp))) {
        ArtworkView(artHash, art, 16.dp)
        // The spectrum or the trace rises over the art's lower half, darkened
        // to carry it.
        val style = visualizer.style
        // Fading out, it keeps drawing what it was.
        var lastStyle by remember { mutableStateOf(VisualizerStyle.Spectrum) }
        if (style != null) lastStyle = style
        androidx.compose.animation.AnimatedVisibility(
            visible = style != null,
            enter = fadeIn(),
            exit = fadeOut(),
            modifier = Modifier.align(Alignment.BottomCenter),
        ) {
            Visualizer(
                style = lastStyle,
                playing = state.audible,
                color = (palette?.accent ?: Color.White).copy(alpha = 0.8f),
                modifier = Modifier
                    .size(art, art * 0.45f)
                    .clip(RoundedCornerShape(bottomStart = 16.dp, bottomEnd = 16.dp))
                    .background(Brush.verticalGradient(listOf(Color.Transparent, Color.Black.copy(alpha = 0.6f))))
                    .padding(horizontal = 12.dp, vertical = 8.dp),
            )
        }
    }
}

/** A hinge across the window, half folded: its top and bottom, in window pixels. */
data class Fold(val top: Float, val bottom: Float)

/** The fold, when the device is half folded with the hinge across the screen; null otherwise. */
@Composable
fun rememberFold(): Fold? {
    val activity = LocalContext.current as? android.app.Activity ?: return null
    val flow = remember(activity) { WindowInfoTracker.getOrCreate(activity).windowLayoutInfo(activity) }
    val info by flow.collectAsStateWithLifecycle(initialValue = null)
    return info?.displayFeatures
        ?.filterIsInstance<FoldingFeature>()
        ?.firstOrNull { it.state == FoldingFeature.State.HALF_OPENED && it.orientation == FoldingFeature.Orientation.HORIZONTAL }
        ?.let { Fold(it.bounds.top.toFloat(), it.bounds.bottom.toFloat()) }
}
