package co.losno.xpcog.engine

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.LocaleList
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * The player's one engine, for the life of the process.
 *
 * Started by XPCogApplication on the main thread, and ticked from the main
 * looper: the session's heartbeat has to keep going with the screen off, since
 * it is what moves playback on to the next track, and the playback service's
 * foreground state is what keeps the process -- and so this looper -- alive.
 *
 * The interface observes [state]; the media session's player registers a
 * listener and is told when anything it shows has changed.
 */
object Engine {
    data class State(
        val started: Boolean = false,
        val playing: Boolean = false,
        val paused: Boolean = false,
        val position: Double = 0.0,
        val duration: Double = 0.0,
        val title: String = "",
        val artist: String = "",
        val album: String = "",
        val status: String = "",
        val currentRow: Int = -1,
        val rowCount: Int = 0,
        val stateRevision: Long = 0,
        val playlistRevision: Long = 0,
    ) {
        /** Playing and not paused: what the transport button and Media3's playWhenReady mean. */
        val audible: Boolean get() = playing && !paused
    }

    private const val TICK_MS = 250L  // PlaybackController::kTickIntervalMs

    private val handler = Handler(Looper.getMainLooper())
    private val mutableState = MutableStateFlow(State())
    private val listeners = mutableListOf<() -> Unit>()

    val state: StateFlow<State> = mutableState.asStateFlow()

    private val ticker = object : Runnable {
        override fun run() {
            NativeEngine.tick()
            publish()
            handler.postDelayed(this, TICK_MS)
        }
    }

    fun start(context: Context): Boolean {
        if (mutableState.value.started) {
            return true
        }
        // On the main thread, before the engine looks anything up: 13 MB on the
        // first launch after an install or update, nothing on any other.
        val assets = ShippedAssets.extract(context)?.absolutePath ?: ""
        val languages = LocaleList.getDefault().toLanguageTags()
        if (!NativeEngine.start(context.filesDir.absolutePath, context.cacheDir.absolutePath, assets, languages)) {
            return false
        }
        mutableState.value = mutableState.value.copy(started = true)
        publish()
        handler.postDelayed(ticker, TICK_MS)
        return true
    }

    /** Told after anything in [state] other than the position has changed. */
    fun addListener(listener: () -> Unit) {
        listeners += listener
    }

    fun removeListener(listener: () -> Unit) {
        listeners -= listener
    }

    fun playPause() = command { NativeEngine.playPause() }
    fun stop() = command { NativeEngine.stop() }
    fun next() = command { NativeEngine.next() }
    fun previous() = command { NativeEngine.previous() }
    fun seek(seconds: Double) = command { NativeEngine.seek(seconds) }
    fun playRow(row: Int) = command { NativeEngine.playRow(row) }
    fun addPaths(paths: List<String>) = command { NativeEngine.addPaths(paths.toTypedArray()) }

    /** False when [url] is not one, or the engine has not started. */
    fun addUrl(url: String): Boolean {
        if (!mutableState.value.started) {
            return false
        }
        val added = NativeEngine.addUrl(url.trim())
        publish()
        return added
    }

    fun save() {
        if (mutableState.value.started) {
            NativeEngine.save()
        }
    }

    fun rowText(row: Int, column: Int): String = NativeEngine.rowText(row, column)

    fun artwork(): ByteArray? = if (mutableState.value.started) NativeEngine.nowArtwork() else null

    private inline fun command(action: () -> Unit) {
        if (!mutableState.value.started) {
            return
        }
        action()
        publish()
    }

    private fun publish() {
        val previous = mutableState.value
        val next = State(
            started = true,
            playing = NativeEngine.isPlaying(),
            paused = NativeEngine.isPaused(),
            position = NativeEngine.position(),
            duration = NativeEngine.duration(),
            title = NativeEngine.nowTitle(),
            artist = NativeEngine.nowArtist(),
            album = NativeEngine.nowAlbum(),
            status = NativeEngine.status(),
            currentRow = NativeEngine.currentRow(),
            rowCount = NativeEngine.rowCount(),
            stateRevision = NativeEngine.stateRevision(),
            playlistRevision = NativeEngine.playlistRevision(),
        )
        if (next == previous) {
            return
        }
        mutableState.value = next
        if (next.copy(position = 0.0) != previous.copy(position = 0.0)) {
            listeners.toList().forEach { it() }
        }
    }
}
