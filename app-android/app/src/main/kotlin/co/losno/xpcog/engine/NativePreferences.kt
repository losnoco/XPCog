package co.losno.xpcog.engine

/**
 * Settings, the equaliser, the ListenBrainz account and the lyrics view, from
 * libxpcog.so (app-android/jni/Preferences.cpp). Main thread only, like
 * NativeEngine, and bound by name in JNI_OnLoad the same way.
 *
 * Settings are read and written by their stored key -- the one in
 * core/include/xpcog/core/settings.def -- as text, exactly as the desktop
 * players' Advanced pages do; set() also has the engine act on the change.
 */
object NativePreferences {
    // No loadLibrary here: NativeEngine loads it before anything reaches this
    // object, and JNI_OnLoad looks this class up while the load is under way.

    external fun get(key: String): String
    external fun set(key: String, value: String)
    /** [set] without saving the settings file: for a value changed many times a second and put back. */
    external fun setQuietly(key: String, value: String)

    /** Value, label, value, label... for a setting with a closed set of values; empty otherwise. */
    external fun choices(key: String): Array<String>

    /** The interface's catalogue: the desktop players' own wording, in the chosen language. */
    external fun translate(msgid: String): String

    /** Code, name, code, name... The empty code follows the system. */
    external fun languages(): Array<String>

    /** The credits, five strings a row: section, name, licence or credit, purpose, "1" for data. */
    external fun credits(): Array<String>

    /** Key, name, type, internal ("1"/"0")... for every setting the curated pages leave out. */
    external fun advanced(): Array<String>

    external fun eqPresets(): Array<String>
    /** The preset the curve is, or empty when it is a custom one. */
    external fun eqPreset(): String
    external fun eqApply(name: String): Boolean
    external fun eqFrequencies(): DoubleArray
    external fun eqKeys(): Array<String>
    external fun eqSetBand(key: String, decibels: Double)

    /** Usable, working, connected ("1"/"0"), then the status sentence. */
    external fun listenBrainzStatus(): Array<String>
    external fun listenBrainzConnect(token: String)
    external fun listenBrainzForget()

    external fun lyricsRefresh()
    external fun lyricsRevision(): Long
    /** Heading, body, source. */
    external fun lyricsText(): Array<String>
    /** When each line of the body is sung, for timed lyrics being followed; else empty. */
    external fun lyricsTimes(): DoubleArray
}

/** The catalogue's translation of [msgid]. */
fun tr(msgid: String): String = NativePreferences.translate(msgid)

/** [tr] with each %s, %d or %zu replaced by the next of [args], in order. */
fun trf(msgid: String, vararg args: Any): String {
    var index = 0
    return Regex("%(s|d|zu)").replace(tr(msgid)) { args.getOrNull(index++)?.toString() ?: it.value }
}
