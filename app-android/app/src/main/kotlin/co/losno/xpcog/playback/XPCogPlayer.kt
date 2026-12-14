package co.losno.xpcog.playback

import android.os.Looper
import androidx.media3.common.MediaMetadata
import androidx.media3.common.Player
import androidx.media3.common.SimpleBasePlayer
import androidx.media3.common.util.UnstableApi
import co.losno.xpcog.engine.Engine
import com.google.common.util.concurrent.Futures
import com.google.common.util.concurrent.ListenableFuture

/**
 * The engine, as Media3 sees it: what the media session publishes to the
 * notification, the lock screen, a watch or a car, and what their buttons call.
 *
 * Media3 is not playing anything here. The engine decodes and plays through
 * AAudio by itself; this is a description of what it is doing, rebuilt whenever
 * the engine says something changed, with a live position.
 *
 * The playlist it shows is one item long -- the audible track -- rather than
 * the engine's playlist. Next and previous still work: they are the engine's
 * own, which know about shuffle, repeat, the queue and tracks that fail to
 * open, none of which a second copy of the list on this side would.
 */
@UnstableApi
class XPCogPlayer : SimpleBasePlayer(Looper.getMainLooper()) {

    private val onEngineChanged: () -> Unit = { invalidateState() }

    // The cover is read once per track, not once per state rebuild.
    private var artworkKey: String? = null
    private var artwork: ByteArray? = null

    init {
        Engine.addListener(onEngineChanged)
    }

    override fun getState(): State {
        val engine = Engine.state.value
        val commands = Player.Commands.Builder()
            .addAll(
                COMMAND_PLAY_PAUSE,
                COMMAND_STOP,
                COMMAND_SEEK_TO_NEXT,
                COMMAND_SEEK_TO_PREVIOUS,
                COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM,
                COMMAND_GET_CURRENT_MEDIA_ITEM,
                COMMAND_GET_METADATA,
                COMMAND_GET_TIMELINE,
                COMMAND_RELEASE,
            )
            .build()

        val builder = State.Builder()
            .setAvailableCommands(commands)
            .setPlayWhenReady(engine.audible, PLAY_WHEN_READY_CHANGE_REASON_USER_REQUEST)

        if (!engine.playing) {
            return builder.setPlaybackState(STATE_IDLE).build()
        }

        val key = "${engine.title}\u0000${engine.artist}\u0000${engine.album}"
        if (key != artworkKey) {
            artworkKey = key
            artwork = Engine.artwork()
        }
        val metadata = MediaMetadata.Builder()
            .setTitle(engine.title)
            .setArtist(engine.artist)
            .setAlbumTitle(engine.album)
            .apply { artwork?.let { setArtworkData(it, MediaMetadata.PICTURE_TYPE_FRONT_COVER) } }
            .build()
        val item = MediaItemData.Builder(key)
            .setMediaMetadata(metadata)
            .setDurationUs(if (engine.duration > 0) (engine.duration * 1_000_000).toLong() else androidx.media3.common.C.TIME_UNSET)
            .setIsSeekable(engine.duration > 0)
            .build()

        return builder
            .setPlaybackState(STATE_READY)
            .setPlaylist(listOf(item))
            .setCurrentMediaItemIndex(0)
            .setContentPositionMs { (Engine.state.value.position * 1000).toLong() }
            .build()
    }

    override fun handleSetPlayWhenReady(playWhenReady: Boolean): ListenableFuture<*> {
        if (playWhenReady != Engine.state.value.audible) {
            Engine.playPause()
        }
        return Futures.immediateVoidFuture()
    }

    override fun handleStop(): ListenableFuture<*> {
        Engine.stop()
        return Futures.immediateVoidFuture()
    }

    override fun handleSeek(mediaItemIndex: Int, positionMs: Long, seekCommand: Int): ListenableFuture<*> {
        when (seekCommand) {
            COMMAND_SEEK_TO_NEXT, COMMAND_SEEK_TO_NEXT_MEDIA_ITEM -> Engine.next()
            COMMAND_SEEK_TO_PREVIOUS, COMMAND_SEEK_TO_PREVIOUS_MEDIA_ITEM -> Engine.previous()
            else -> if (positionMs >= 0) Engine.seek(positionMs / 1000.0)
        }
        return Futures.immediateVoidFuture()
    }

    override fun handleRelease(): ListenableFuture<*> {
        Engine.removeListener(onEngineChanged)
        return Futures.immediateVoidFuture()
    }
}
