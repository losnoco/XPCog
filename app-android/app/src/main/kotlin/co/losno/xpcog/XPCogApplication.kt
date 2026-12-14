package co.losno.xpcog

import android.app.Application
import android.util.Log
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.storage.MusicFolders
import co.losno.xpcog.storage.PlatformFiles
import co.losno.xpcog.storage.Secrets

/**
 * Starts the engine once per process, before any activity or service asks for
 * it, and on the main thread, which is the one the bridge's dispatcher posts to.
 */
class XPCogApplication : Application() {
    override fun onCreate() {
        super.onCreate()
        // Before the engine: it opens the playlist's files as it restores it,
        // and those are read through the granted folders.
        MusicFolders.init(this)
        PlatformFiles.init(this)
        // Before the engine too: the ListenBrainz account reads its token as the
        // session starts.
        Secrets.init(this)
        if (!Engine.start(this)) {
            Log.e("XPCog", "the engine did not start")
        }
    }
}
