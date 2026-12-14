package co.losno.xpcog.engine

import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import kotlin.math.min

/**
 * What holding Previous and Next does, as in MobileCog (iOS/App/Player.swift):
 * Previous seeks back in growing steps; Next speeds playback up, more the
 * longer it is held, and lets go of it on release -- heard, rather than
 * skipped over.
 *
 * The speed-up writes the tempo without saving the settings file, many times a
 * second, and puts the stored speed back on release.
 */
object Seeking {
    private const val MAX_TEMPO = 5.0  // uicore/src/SpeedCurve.hpp's kSpeedMax

    private val handler = Handler(Looper.getMainLooper())
    private var rewinding: Runnable? = null
    private var forwarding: Runnable? = null
    /** The engine and tempo to put back, while Next is held. */
    private var saved: Pair<String, String>? = null

    fun beginRewind() {
        if (rewinding != null || !Engine.state.value.playing) {
            return
        }
        val started = SystemClock.uptimeMillis()
        Engine.seekBy(-3.0)
        val step = object : Runnable {
            override fun run() {
                val held = (SystemClock.uptimeMillis() - started) / 1000.0
                Engine.seekBy(-min(3 + 2 * held, 30.0))
                handler.postDelayed(this, 500)
            }
        }
        rewinding = step
        handler.postDelayed(step, 500)
    }

    fun endRewind() {
        rewinding?.let(handler::removeCallbacks)
        rewinding = null
    }

    fun beginFastForward() {
        if (saved != null || !Engine.state.value.audible) {
            return
        }
        val engine = NativePreferences.get("rubberbandEngine")
        saved = engine to NativePreferences.get("tempo")
        if (engine == "disabled") {
            NativePreferences.setQuietly("rubberbandEngine", "varispeed")
            NativePreferences.setQuietly("tempo", "1")
        }
        val base = NativePreferences.get("tempo").toDoubleOrNull() ?: 1.0
        val started = SystemClock.uptimeMillis()
        val step = object : Runnable {
            override fun run() {
                val held = (SystemClock.uptimeMillis() - started) / 1000.0
                NativePreferences.setQuietly("tempo", min(base * (1 + held / 2), MAX_TEMPO).toString())
                handler.postDelayed(this, 100)
            }
        }
        forwarding = step
        handler.post(step)
    }

    fun endFastForward() {
        forwarding?.let(handler::removeCallbacks)
        forwarding = null
        val (engine, tempo) = saved ?: return
        saved = null
        NativePreferences.setQuietly("rubberbandEngine", engine)
        NativePreferences.set("tempo", tempo)
    }
}
