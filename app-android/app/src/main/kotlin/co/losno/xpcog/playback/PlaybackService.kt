package co.losno.xpcog.playback

import android.app.PendingIntent
import android.content.Intent
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaSession
import androidx.media3.session.MediaSessionService
import co.losno.xpcog.ui.MainActivity

/**
 * The media session, and the foreground service that lets the process keep
 * playing behind the screen.
 *
 * Media3 does the rest: while the player says it is playing, the service is in
 * the foreground with a media notification; when it stops, the notification
 * goes and the system may reclaim the process. The activity connects a
 * MediaController to this service while it is visible, which is what starts it.
 */
@UnstableApi
class PlaybackService : MediaSessionService() {
    private var session: MediaSession? = null

    override fun onCreate() {
        super.onCreate()
        val openPlayer = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        session = MediaSession.Builder(this, XPCogPlayer())
            .setSessionActivity(openPlayer)
            .build()
    }

    override fun onGetSession(controllerInfo: MediaSession.ControllerInfo): MediaSession? = session

    override fun onDestroy() {
        session?.run {
            player.release()
            release()
        }
        session = null
        super.onDestroy()
    }
}
