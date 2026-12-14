package co.losno.xpcog.engine

/**
 * A frame of the spectrum or the oscilloscope, read from the playback tap as
 * the desktop panes read it (jni/VisualizerBridge.cpp). Main thread only;
 * asked once per drawn frame.
 */
object NativeVisualizer {
    /** Levels and peaks, 0 to 1, into the arrays; returns how many bands. */
    external fun spectrum(bands: FloatArray, peaks: FloatArray): Int
    /** The trace, -1 to 1, into [out]; returns how many samples, 0 for no new frame. */
    external fun scope(out: FloatArray): Int
    /** After a stop, a seek, or coming back into view. */
    external fun reset()
}
