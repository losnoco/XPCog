package co.losno.xpcog

import android.app.Application
import android.util.Log
import co.losno.xpcog.engine.Engine

/**
 * Starts the engine once per process, before any activity or service asks for
 * it, and on the main thread, which is the one the bridge's dispatcher posts to.
 */
class XPCogApplication : Application() {
    override fun onCreate() {
        super.onCreate()
        if (!Engine.start(this)) {
            Log.e("XPCog", "the engine did not start")
        }
    }
}
