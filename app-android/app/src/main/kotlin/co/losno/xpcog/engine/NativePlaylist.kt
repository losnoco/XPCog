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
        const val TRACK = 10
    }

    /** PlaylistView's columns, for [setSort]; -1 is playlist order. */
    object Column {
        const val NONE = -1
        const val TRACK = 1
        const val TITLE = 2
        const val ARTIST = 3
        const val ALBUM = 4
        const val LENGTH = 5
    }

    /** One playlist, as [playlists] lists them. */
    data class PlaylistInfo(val id: Long, val title: String, val playing: Boolean, val shown: Boolean, val count: Int)

    fun playlistList(): List<PlaylistInfo> = playlists().toList().chunked(5).map {
        PlaylistInfo(it[0].toLong(), it[1], it[2] == "1", it[3] == "1", it[4].toIntOrNull() ?: 0)
    }

    /** Label and value, one pair after another. */
    fun infoRows(row: Int): List<Pair<String, String>> = info(row).toList().chunked(2).map { it[0] to it[1] }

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

    /** Five strings per playlist: id, title, playing, shown, count. */
    external fun playlists(): Array<String>
    external fun showPlaylist(id: Long)
    /** Blank [name] takes the next "Playlist N"; [row] 0 or more starts it with that row's track. */
    external fun newPlaylist(name: String, row: Int)
    external fun renamePlaylist(id: Long, name: String)
    external fun deletePlaylist(id: Long)
    external fun movePlaylist(id: Long, position: Int)
    external fun copyToPlaylist(row: Int, target: Long)
    external fun setFilter(text: String)
    external fun setSort(column: Int, ascending: Boolean)
    external fun sortColumn(): Int
    /** Only in playlist order with no search. */
    external fun moveRow(from: Int, to: Int)
    external fun reloadTags()
    external fun info(row: Int): Array<String>

    /** How many rows, in every playlist, play each of these files. */
    external fun rowsHolding(paths: Array<String>): IntArray

    /** Takes the rows that play this file out of every playlist. */
    external fun forgetFile(path: String)
}
