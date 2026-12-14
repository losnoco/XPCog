package co.losno.xpcog.engine

/**
 * libxpcog.so: the engine behind its JNI bridge (app-android/jni/Bridge.cpp).
 *
 * Every method must be called on the main thread. The bridge binds them by
 * name in JNI_OnLoad, so a method added here without its twin there fails the
 * library's load rather than the first call -- and proguard-rules.pro keeps
 * R8 from renaming them.
 */
object NativeEngine {
    init {
        System.loadLibrary("xpcog")
    }

    /** PlaylistView::Column, by number. */
    object Column {
        const val TRACK = 1
        const val TITLE = 2
        const val ARTIST = 3
        const val ALBUM = 4
        const val LENGTH = 5
    }

    /**
     * Builds the session and puts the last one back. False if the engine could
     * not start. [assetDir] holds the shipped assets copied out of the APK, or
     * is empty when there are none. [systemLanguages] is the system's language
     * list, most preferred first, as comma-separated BCP 47 tags: what an
     * empty Language setting follows.
     */
    external fun start(filesDir: String, cacheDir: String, assetDir: String, systemLanguages: String): Boolean

    /** The playback controller's heartbeat, every PlaybackController::kTickIntervalMs. */
    external fun tick()

    /** Writes the playlist, where playback had got to, and the settings. */
    external fun save()

    external fun playPause()
    external fun stop()
    external fun next()
    external fun previous()
    external fun seek(seconds: Double)
    external fun playRow(row: Int)

    /** Files, folders, playlists and cue sheets, scanned and appended. */
    external fun addPaths(paths: Array<String>)

    /** A stream or a remote file. False when [url] does not parse as one. */
    external fun addUrl(url: String): Boolean

    /** Files another app handed over: added unless the playlist has them, and the first played. */
    external fun openPaths(paths: Array<String>)

    /** A stream another app handed over, opened the same way. False when it does not parse. */
    external fun openUrl(url: String): Boolean

    /** Whether a file by this name has an extension a decoder or a container claims. */
    external fun canOpen(name: String): Boolean

    external fun rowCount(): Int
    external fun rowText(row: Int, column: Int): String

    /** The playing track's row, or -1. */
    external fun currentRow(): Int

    /** Moves whenever playback state, the audible track or the status line does. */
    external fun stateRevision(): Long

    /** Moves whenever the playlist's rows do. */
    external fun playlistRevision(): Long

    external fun isPlaying(): Boolean
    external fun isPaused(): Boolean
    external fun position(): Double
    external fun duration(): Double
    external fun nowTitle(): String
    external fun nowArtist(): String
    external fun nowAlbum(): String
    external fun status(): String
    external fun waveformRevision(): Long
    /** Bucket count and buckets analysed (4 bytes each, little-endian), the peaks, then the RMS levels; empty without one. */
    external fun waveform(): ByteArray
    /** Scanning (0 or 1), files done, files in all; the total is 0 while folders are still counted. */
    external fun scan(): IntArray
    external fun cancelScans()

    /** The playing track's cover as the file's own bytes, or null. */
    external fun nowArtwork(): ByteArray?
}
