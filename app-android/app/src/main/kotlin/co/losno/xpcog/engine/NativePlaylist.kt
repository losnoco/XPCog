package co.losno.xpcog.engine

/**
 * The shown playlist's rows and what a row offers, and the parts of what plays
 * that the Now Playing screen shows beyond Engine.State (jni/PlaylistBridge.cpp).
 * Main thread only. A row is a view row, as NativeEngine.playRow takes; -1
 * means the playing track where a method says so.
 */
object NativePlaylist {
    /** Index into [row]'s answer. */
    object Field {
        const val TITLE = 0
        const val ARTIST = 1
        const val ALBUM = 2
        const val LENGTH = 3
        const val ART = 4
        const val CURRENT = 5
        const val ERROR = 6
        const val QUEUE = 7
        const val STOP_AFTER = 8
        const val SECONDS = 9
    }

    /** Empty when the row does not exist. */
    external fun row(row: Int): Array<String>
    external fun artwork(hash: String): ByteArray?
    external fun toggleQueued(row: Int)
    external fun toggleStopAfter(row: Int)
    external fun stopsAfterCurrent(): Boolean
    external fun remove(row: Int)
    external fun clear()
    external fun totalSeconds(): Double
    external fun playlistName(): String
    external fun nowFormat(withBitrate: Boolean): String
    external fun nowArtHash(): String
}
