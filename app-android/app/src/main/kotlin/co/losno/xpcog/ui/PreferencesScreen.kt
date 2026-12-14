package co.losno.xpcog.ui

import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePreferences as Prefs
import co.losno.xpcog.engine.tr
import co.losno.xpcog.engine.trf
import co.losno.xpcog.storage.MusicFolders
import kotlin.math.roundToInt
import kotlin.math.sqrt

/**
 * Preferences: the desktop players' pages that mean something on a phone, with
 * their rows' own wording from the shared catalogue (uicore/locale), so a row
 * reads the same here as in the GTK and WinUI players and is translated with
 * them. What a row does is the same too: it writes the stored value by key and
 * the engine acts on it (jni/Preferences.cpp).
 *
 * Left out, because there is nothing for them to act on here: Appearance,
 * Notifications and Visualizers (the desktop windows'), Remote (no REST server
 * on Android), the output device and exclusive mode (Android routes audio
 * itself), and the tag editor, which Android does not have.
 */
private enum class Page(val msgid: String) {
    General("General"),
    Playlist("Playlist"),
    Output("Output"),
    Equalizer("Equalizer"),
    PitchTempo("Pitch & Tempo"),
    Midi("MIDI"),
    ListenBrainz("ListenBrainz"),
    Advanced("Advanced"),
}

/** Bumped by every write, so rows read the stored values again. */
private class Revision {
    var value by mutableIntStateOf(0)
    fun bump() {
        value++
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PreferencesScreen(onBack: () -> Unit) {
    var page by remember { mutableStateOf<Page?>(null) }
    val revision = remember { Revision() }
    val back = { if (page != null) page = null else onBack() }
    BackHandler { back() }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(page?.let { tr(it.msgid) } ?: tr("Preferences")) },
                navigationIcon = {
                    IconButton(onClick = back) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
    ) { padding ->
        LazyColumn(modifier = Modifier.fillMaxSize().padding(padding)) {
            // Read here so the rows are laid out again after a write: a page's
            // shape can follow its values (Pitch & Tempo's engine, MIDI's synth).
            revision.value
            when (page) {
                null -> items(Page.entries.toList()) { entry ->
                    ListItem(
        colors = rowColors(),
                        modifier = Modifier.clickable { page = entry },
                        headlineContent = { Text(tr(entry.msgid)) },
                    )
                }
                Page.General -> general(revision)
                Page.Playlist -> playlist(revision)
                Page.Output -> output(revision)
                Page.Equalizer -> equalizer(revision)
                Page.PitchTempo -> pitchTempo(revision)
                Page.Midi -> midi(revision)
                Page.ListenBrainz -> listenBrainz(revision)
                Page.Advanced -> advanced(revision)
            }
        }
    }
}

/** The equaliser's page on its own, for the sheet Now Playing opens. */
@Composable
fun EqualizerPanel() = Panel(Page.Equalizer)

/** Pitch & Tempo on its own, for the sheet Now Playing opens. */
@Composable
fun SpeedPanel() = Panel(Page.PitchTempo)

@Composable
private fun Panel(page: Page) {
    val revision = remember { Revision() }
    LazyColumn(modifier = Modifier.fillMaxWidth()) {
        revision.value
        item { Heading(tr(page.msgid)) }
        when (page) {
            Page.Equalizer -> equalizer(revision)
            Page.PitchTempo -> pitchTempo(revision)
            else -> {}
        }
        item { Spacer(Modifier.width(0.dp).padding(bottom = 32.dp)) }
    }
}

// --- the pages -----------------------------------------------------------

private fun LazyListScope.general(revision: Revision) {
    item {
        val languages = Prefs.languages().toList().chunked(2).map { it[0] to it[1] }
        Picker(tr("Language"), languages, Prefs.get("language"), revision) { Prefs.set("language", it) }
    }
    item { Note(tr("Restart XPCog to apply.")) }
    item { NumberRow(tr("Streaming buffer (bytes)"), "httpStreamingBufferSize", 65536.0, 134217728.0, 0, revision) }
    item {
        Note(tr("How much of an internet radio stream is read ahead. Raise it for a slow or distant station."))
    }
    item { Heading(tr("Lyrics")) }
    item { Toggle(tr("Follow timed lyrics line by line"), "lyricsSynced", revision) }
    item {
        Note(
            tr(
                "Off, timed lyrics are shown as plain text, and a file's own lyrics tag is preferred over a .lrc file beside it.",
            ),
        )
    }
    item { Toggle(tr("Look up lyrics on LRCLIB when the file has none"), "enableLrclib", revision) }
    item {
        Note(
            tr(
                "The artist, title, album and length of the track you are looking at are sent to LRCLIB, a free lyrics service with no accounts. Each answer is kept in the library, so a track is asked about once.",
            ),
        )
    }
    item { Link(tr("About LRCLIB"), "https://lrclib.net/") }
    item { TextRow(tr("API address"), "lrclibUrl", revision) }
}

private fun LazyListScope.playlist(revision: Revision) {
    item { Toggle(tr("Stop after every track"), "alwaysStopAfterCurrent", revision) }
    item {
        Toggle(
            tr("Follow the playing track in the playlist"), "selectionFollowsPlayback", revision,
            tr("Move the selection to each track as it starts."),
        )
    }
    item {
        Toggle(
            tr("Keep playing while looking for the next playable track"), "keepPlayingWhileSkipping", revision,
            tr(
                "When Next or Previous lands on a track that will not open, carry on playing the current one until a playable track is found.",
            ),
        )
    }
    item {
        Toggle(
            tr("Resume playback on startup"), "resumePlaybackOnStartup", revision,
            tr("Continue the last track from where it stopped. The track is selected either way."),
        )
    }
    item { Toggle(tr("Read cue sheets when adding folders"), "readCueSheetsInFolders", revision) }
    item { Toggle(tr("Read playlists when adding folders"), "readPlaylistsInFolders", revision) }
    item {
        Toggle(
            tr("Ignore AppleDouble files"), "skipAppleDoubleFiles", revision,
            tr("The \"._\" files macOS leaves beside the audio. They keep the track's extension but hold no audio."),
        )
    }
}

private fun LazyListScope.output(revision: Revision) {
    item { Choice(tr("Volume scaling"), "volumeScaling", revision) }
    item { Choice(tr("Resampler quality"), "resampling", revision) }
    item {
        Toggle(
            tr("Decode HDCD"), "enableHDCD", revision,
            tr("Applies to 16-bit 44.1 kHz stereo only. Files without HDCD codes are unaffected."),
        )
    }
    item {
        Toggle(
            tr("Halve DSD volume"), "halveDSDVolume", revision,
            tr(
                "DSD is converted with a filter whose gain puts half modulation — as loud as most SACDs go — at full scale. Turn on if a loud SACD rip clips.",
            ),
        )
    }
    item {
        Toggle(
            tr("Upmix stereo to surround"), "enableFSurround", revision,
            tr("Uses FreeSurround. Takes effect when the device is next opened."),
        )
    }
    item { Toggle(tr("Fade on seek and stop"), "enableFading", revision) }
    item {
        Toggle(
            tr("Release the device while paused"), "suspendOutputOnPause", revision,
            tr(
                "Let other applications use the device while playback is paused. Turn off to keep an exclusive device reserved.",
            ),
        )
    }
}

private const val EQ_RANGE_DB = 20f  // app-gtk/src/Panes.cpp's kEqRangeDb

private fun LazyListScope.equalizer(revision: Revision) {
    item { Toggle(tr("Enable"), "GraphicEQenable", revision) }
    item {
        val names = Prefs.eqPresets().toList()
        val current = Prefs.eqPreset()
        val options = names.map { it to it } + if (current.isEmpty()) listOf("" to tr("Custom")) else emptyList()
        Picker(tr("Preset"), options, current, revision) { name ->
            if (name.isNotEmpty()) {
                Prefs.eqApply(name)
            }
        }
    }
    item {
        Toggle(
            tr("Follow the track's genre"), "GraphicEQtrackgenre", revision,
            tr(
                "Chooses the preset whose name matches each track's genre tag as it starts. A track with no genre, or one nothing matches, gets Flat -- so this rewrites the equaliser at every track boundary rather than only when it has something to say.",
            ),
        )
    }
    item { Band("eqPreamp", null, revision) }
    item { Heading(tr("Bands")) }
    val frequencies = Prefs.eqFrequencies()
    val keys = Prefs.eqKeys()
    items(keys.indices.toList()) { index -> Band(keys[index], frequencies[index], revision) }
}

/** One band's gain, or the preamp's when [frequency] is null. */
@Composable
private fun Band(key: String, frequency: Double?, revision: Revision) {
    val stored = remember(revision.value) { Prefs.get(key).toFloatOrNull() ?: 0f }
    var value by remember(stored) { mutableFloatStateOf(stored) }
    val decibels = "%+.1f".format(value)
    val label = if (frequency == null) {
        trf("Preamp %s dB", decibels)
    } else {
        val hz = if (frequency >= 1000) "%sk".format(trimNumber(frequency / 1000)) else trimNumber(frequency)
        "$hz Hz   $decibels dB"
    }
    Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
        Text(label, style = MaterialTheme.typography.bodyMedium)
        Slider(
            value = value,
            onValueChange = { value = (it * 10).roundToInt() / 10f },
            onValueChangeFinished = {
                Prefs.eqSetBand(key, value.toDouble())
                revision.bump()
            },
            valueRange = -EQ_RANGE_DB..EQ_RANGE_DB,
        )
    }
}

private fun trimNumber(value: Double): String =
    if (value == value.toLong().toDouble()) value.toLong().toString() else "%.1f".format(value).trimEnd('0').trimEnd('.')

// uicore/src/SpeedCurve.hpp, so a slider position means the same speed here.
private const val SPEED_MIN = 0.2
private const val SPEED_MAX = 5.0
private const val SPEED_SLIDER_MAX = 400

private fun speedFromSlider(position: Int): Double {
    val x = position * (100.0 / SPEED_SLIDER_MAX)
    return (x * x) * (SPEED_MAX - SPEED_MIN) / 10000.0 + SPEED_MIN
}

private fun sliderFromSpeed(ratio: Double): Int {
    val clamped = ratio.coerceIn(SPEED_MIN, SPEED_MAX)
    val x = sqrt((clamped - SPEED_MIN) * 10000.0 / (SPEED_MAX - SPEED_MIN))
    return (x * (SPEED_SLIDER_MAX / 100.0)).roundToInt()
}

private fun snapSpeed(ratio: Double): Double = (ratio / 0.005).roundToInt() * 0.005

private fun LazyListScope.pitchTempo(revision: Revision) {
    val engine = Prefs.get("rubberbandEngine")
    val any = engine != "disabled"
    val varispeed = engine == "varispeed"
    val finer = engine == "finer"
    val rubber = engine == "faster" || finer

    item { Choice(tr("Engine"), "rubberbandEngine", revision) }
    if (any && !varispeed) {
        item { Speed(tr("Pitch"), "pitch", "tempo", revision) }
    }
    if (any) {
        item { Speed(tr("Tempo"), "tempo", "pitch", revision) }
    }
    if (any && !varispeed) {
        item {
            Toggle(
                tr("Lock pitch and tempo together"), "speedLock", revision,
                tr("Moving either slider moves both, which is what a record player's speed control does."),
            )
        }
    }
    if (any) {
        item {
            Row(Modifier.padding(horizontal = 16.dp, vertical = 8.dp)) {
                OutlinedButton(onClick = {
                    Prefs.set("pitch", "1")
                    Prefs.set("tempo", "1")
                    revision.bump()
                }) { Text(tr("Reset to 1.00×")) }
            }
        }
    }
    if (rubber && !finer) {
        item { Choice(tr("Transients"), "rubberbandTransients", revision) }
        item { Choice(tr("Detector"), "rubberbandDetector", revision) }
        item { Choice(tr("Phase"), "rubberbandPhase", revision) }
    }
    if (rubber) {
        // Finer has no long window: the row offers what the engine takes, and
        // a stored "long" becomes "standard", as on the desktop.
        if (finer && Prefs.get("rubberbandWindow") == "long") {
            Prefs.set("rubberbandWindow", "standard")
        }
        item { Choice(tr("Window"), "rubberbandWindow", revision, exclude = if (finer) setOf("long") else emptySet()) }
    }
    if (rubber && !finer) {
        item { Choice(tr("Smoothing"), "rubberbandSmoothing", revision) }
    }
    if (rubber) {
        item { Choice(tr("Formant"), "rubberbandFormant", revision) }
        item { Choice(tr("Pitch mode"), "rubberbandPitch", revision) }
        item { Choice(tr("Channels"), "rubberbandChannels", revision) }
    }
    if (varispeed) {
        item { Note(tr("Varispeed resamples, as a record player would: one tempo slider, and the pitch follows it.")) }
    }
}

@Composable
private fun Speed(label: String, key: String, otherKey: String, revision: Revision) {
    val stored = remember(revision.value) { Prefs.get(key).toDoubleOrNull() ?: 1.0 }
    var position by remember(stored) { mutableFloatStateOf(sliderFromSpeed(stored).toFloat()) }
    val ratio = snapSpeed(speedFromSlider(position.roundToInt()))
    Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
        Text("$label   ${"%.2f".format(ratio)}×", style = MaterialTheme.typography.bodyLarge)
        Slider(
            value = position,
            onValueChange = { position = it },
            onValueChangeFinished = {
                Prefs.set(key, ratio.toString())
                if (Prefs.get("speedLock") == "true" && Prefs.get("rubberbandEngine") != "varispeed") {
                    Prefs.set(otherKey, ratio.toString())
                }
                revision.bump()
            },
            valueRange = 0f..SPEED_SLIDER_MAX.toFloat(),
        )
    }
}

private val bankTypes = arrayOf("*/*")

private fun LazyListScope.midi(revision: Revision) {
    val synth = Prefs.get("midiPlugin")
    val spessa = synth == "Spessa"
    val sc55 = synth == "NukeSc55"
    item { Choice(tr("Synthesiser"), "midiPlugin", revision) }
    if (spessa) {
        item { PathRow(tr("SoundFont"), "soundFontPath", revision) }
        item { PathRow(tr("XG SoundFont"), "soundFontPathXG", revision) }
    }
    if (sc55) {
        item { PathRow(tr("SC-55 ROMs"), "midiRomPath", revision) }
    }
    item { NumberRow(tr("Sample rate (Hz)"), "synthSampleRate", 8000.0, 192000.0, 0, revision) }
    item { NumberRow(tr("Default play time (s)"), "synthDefaultSeconds", 0.0, 3600.0, 1, revision) }
    item { NumberRow(tr("Default fade time (s)"), "synthDefaultFadeSeconds", 0.0, 60.0, 1, revision) }
    item { NumberRow(tr("Default loop count"), "synthDefaultLoopCount", 0.0, 10.0, 0, revision) }
    if (spessa) {
        item {
            Note(tr("SpessaSynth needs a bank: any .sf2, .sf3 or .dls. Files that carry their own bank use that instead."))
        }
        item {
            Note(
                tr(
                    "Files that announce XG play on the XG SoundFont when it is filled out, and on the SoundFont above when it is not; with neither set, on the XG bank XPCog ships.",
                ),
            )
        }
    }
    if (sc55) {
        item {
            Note(
                tr(
                    "The SC-55 needs its five ROM files, which are not supplied. Choose the folder or the archive they came in; they are recognised by content, so nothing needs renaming. Without them, MIDI plays on the OPL3. It also ignores the sample rate and always renders at its own.",
                ),
            )
        }
    }
    item { Note(tr("These apply to every synthesised format, not only MIDI.")) }
    item { Note(stringResource(R.string.prefs_paths_in_folders)) }
}

private fun LazyListScope.listenBrainz(revision: Revision) {
    item { ListenBrainzAccount(revision) }
    item {
        Note(
            tr(
                "Plays are sent once you have heard half a track, or four minutes of it, whichever comes first. Tracks under 30 seconds are never scrobbled.",
            ),
        )
    }
    item { Heading(tr("Server")) }
    item { TextRow(tr("API address"), "listenBrainzUrl", revision) }
    item {
        Note(
            tr(
                "The public service by default. A ListenBrainz you run yourself, or Maloja, takes the same requests at its own address.",
            ),
        )
    }
}

@Composable
private fun ListenBrainzAccount(revision: Revision) {
    // The engine bumps its state revision when a connection attempt ends, so
    // the status is read again then as well as after a write here.
    val state by Engine.state.collectAsStateWithLifecycle()
    val status = remember(revision.value, state.stateRevision) { Prefs.listenBrainzStatus() }
    val ready = status[0] == "1"
    val working = status[1] == "1"
    val connected = status[2] == "1"
    var token by remember { mutableStateOf("") }

    Toggle(tr("Scrobble to ListenBrainz"), "enableListenBrainz", revision, enabled = ready)
    Note(status[3])
    if (!connected) {
        OutlinedTextField(
            value = token,
            onValueChange = { token = it },
            label = { Text(tr("User token")) },
            singleLine = true,
            enabled = ready && !working,
            visualTransformation = PasswordVisualTransformation(),
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp),
        )
        Link(tr("Your ListenBrainz user token"), "https://listenbrainz.org/settings/")
    }
    Row(Modifier.padding(horizontal = 16.dp, vertical = 8.dp)) {
        if (connected) {
            OutlinedButton(enabled = !working, onClick = {
                Prefs.listenBrainzForget()
                revision.bump()
            }) { Text(tr("Disconnect")) }
        } else {
            Button(enabled = ready && !working && token.isNotBlank(), onClick = {
                Prefs.listenBrainzConnect(token)
                token = ""
                revision.bump()
            }) { Text(tr("Connect")) }
        }
    }
}

private fun LazyListScope.advanced(revision: Revision) {
    // Internal keys -- state the player keeps for itself, which the desktop
    // pages show greyed out -- are left out here rather than shown unusable.
    val rows = Prefs.advanced().toList().chunked(4).filter { it[3] == "0" }
    items(rows, key = { it[0] }) { (key, name, type, _) ->
        when (type) {
            "bool" -> Toggle(name, key, revision)
            "int" -> NumberRow(name, key, Int.MIN_VALUE.toDouble(), Int.MAX_VALUE.toDouble(), 0, revision, subtitle = key)
            "double" -> NumberRow(name, key, -1e12, 1e12, 3, revision, subtitle = key)
            else -> TextRow(name, key, revision, subtitle = key)
        }
    }
}

// --- the rows ------------------------------------------------------------

/** Rows take what they sit on: the screen, a sheet, or the album's colours. */
@Composable
private fun rowColors() = ListItemDefaults.colors(containerColor = Color.Transparent)

@Composable
private fun Toggle(
    label: String,
    key: String,
    revision: Revision,
    note: String? = null,
    enabled: Boolean = true,
) {
    val on = remember(revision.value) { Prefs.get(key) == "true" }
    val flip = {
        Prefs.set(key, if (on) "false" else "true")
        revision.bump()
    }
    ListItem(
        colors = rowColors(),
        modifier = Modifier.clickable(enabled = enabled, role = Role.Switch) { flip() },
        headlineContent = { Text(label) },
        supportingContent = note?.let { { Text(it) } },
        trailingContent = { Switch(checked = on, onCheckedChange = null, enabled = enabled) },
    )
}

/** A setting whose values are a closed set: the desktop players' combo boxes. */
@Composable
private fun Choice(label: String, key: String, revision: Revision, exclude: Set<String> = emptySet()) {
    val options = remember { Prefs.choices(key).toList().chunked(2).map { it[0] to it[1] }.filter { it.first !in exclude } }
    Picker(label, options, remember(revision.value) { Prefs.get(key) }, revision) { Prefs.set(key, it) }
}

@Composable
private fun Picker(
    label: String,
    options: List<Pair<String, String>>,
    current: String,
    revision: Revision,
    choose: (String) -> Unit,
) {
    var open by remember { mutableStateOf(false) }
    val shown = options.firstOrNull { it.first == current }?.second ?: current
    ListItem(
        colors = rowColors(),
        modifier = Modifier.clickable { open = true },
        headlineContent = { Text(label) },
        supportingContent = { Text(shown) },
    )
    if (open) {
        AlertDialog(
            onDismissRequest = { open = false },
            title = { Text(label) },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    options.forEach { (value, name) ->
                        Row(
                            modifier = Modifier.fillMaxWidth()
                                .selectable(selected = value == current, role = Role.RadioButton) {
                                    choose(value)
                                    revision.bump()
                                    open = false
                                }
                                .padding(vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            RadioButton(selected = value == current, onClick = null)
                            Spacer(Modifier.width(12.dp))
                            Text(name)
                        }
                    }
                }
            },
            confirmButton = {},
            dismissButton = { TextButton(onClick = { open = false }) { Text(stringResource(R.string.cancel)) } },
        )
    }
}

@Composable
private fun NumberRow(
    label: String,
    key: String,
    min: Double,
    max: Double,
    decimals: Int,
    revision: Revision,
    subtitle: String? = null,
) {
    val value = remember(revision.value) { Prefs.get(key) }
    EditRow(label, value, subtitle, KeyboardType.Decimal, revision, accept = { text ->
        text.trim().toDoubleOrNull()?.takeIf { it in min..max }?.let {
            if (decimals == 0) it.roundToInt().toString() else it.toString()
        }
    }) { Prefs.set(key, it) }
}

@Composable
private fun TextRow(label: String, key: String, revision: Revision, subtitle: String? = null) {
    val value = remember(revision.value) { Prefs.get(key) }
    EditRow(label, value, subtitle, KeyboardType.Uri, revision, accept = { it.trim() }) { Prefs.set(key, it) }
}

/**
 * A file or folder by path, which on Android means a path inside one of the
 * granted music folders: the engine reads it through them.
 */
@Composable
private fun PathRow(label: String, key: String, revision: Revision) {
    val value = remember(revision.value) { Prefs.get(key) }
    val context = LocalContext.current
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { document: Uri? ->
        if (document == null) {
            return@rememberLauncherForActivityResult
        }
        val path = MusicFolders.pathOfDocument(document)
        if (path == null) {
            Toast.makeText(context, R.string.prefs_paths_in_folders, Toast.LENGTH_LONG).show()
            return@rememberLauncherForActivityResult
        }
        Prefs.set(key, path)
        revision.bump()
    }
    EditRow(
        label, value, null, KeyboardType.Uri, revision,
        accept = { it.trim() },
        extra = { close ->
            TextButton(onClick = {
                close()
                picker.launch(bankTypes)
            }) { Text(tr("Choose...")) }
        },
    ) { Prefs.set(key, it) }
}

/** A row showing a value, which a dialog edits. [accept] answers null for a value it refuses. */
@Composable
private fun EditRow(
    label: String,
    value: String,
    subtitle: String?,
    keyboard: KeyboardType,
    revision: Revision,
    accept: (String) -> String?,
    extra: (@Composable (close: () -> Unit) -> Unit)? = null,
    store: (String) -> Unit,
) {
    var editing by remember { mutableStateOf(false) }
    ListItem(
        colors = rowColors(),
        modifier = Modifier.clickable { editing = true },
        headlineContent = { Text(label) },
        supportingContent = {
            Column {
                Text(value.ifEmpty { tr("None") })
                subtitle?.let { Text(it, style = MaterialTheme.typography.labelSmall) }
            }
        },
    )
    if (!editing) {
        return
    }
    var text by remember { mutableStateOf(value) }
    val accepted = accept(text)
    AlertDialog(
        onDismissRequest = { editing = false },
        title = { Text(label) },
        text = {
            OutlinedTextField(
                value = text,
                onValueChange = { text = it },
                singleLine = true,
                isError = accepted == null,
                keyboardOptions = KeyboardOptions(keyboardType = keyboard),
            )
        },
        confirmButton = {
            TextButton(enabled = accepted != null, onClick = {
                accepted?.let(store)
                revision.bump()
                editing = false
            }) { Text(stringResource(R.string.ok)) }
        },
        dismissButton = {
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                extra?.invoke { editing = false }
                TextButton(onClick = { editing = false }) { Text(stringResource(R.string.cancel)) }
            }
        },
    )
}

@Composable
private fun Heading(text: String) {
    Text(
        text,
        style = MaterialTheme.typography.titleSmall,
        color = MaterialTheme.colorScheme.primary,
        modifier = Modifier.padding(start = 16.dp, end = 16.dp, top = 24.dp, bottom = 8.dp),
    )
}

@Composable
private fun Note(text: String) {
    if (text.isEmpty()) {
        return
    }
    Text(
        text,
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp),
    )
}

@Composable
private fun Link(label: String, url: String) {
    val context = LocalContext.current
    TextButton(
        onClick = { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) },
        modifier = Modifier.padding(horizontal = 4.dp),
    ) { Text(label) }
}
