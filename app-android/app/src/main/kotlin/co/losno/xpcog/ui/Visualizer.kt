package co.losno.xpcog.ui

import androidx.compose.foundation.Canvas
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.dp
import co.losno.xpcog.engine.NativeVisualizer

/** What MobileCog's Visualizer menu offers that the engine can draw. */
enum class VisualizerStyle { Spectrum, Oscilloscope }

/**
 * A spectrum or an oscilloscope, read from the playback tap once per drawn
 * frame while [playing], and empty otherwise. Bars and trace in [color], the
 * spectrum's peaks in white, as MobileCog draws them over the art.
 */
@Composable
fun Visualizer(style: VisualizerStyle, playing: Boolean, color: Color, modifier: Modifier = Modifier) {
    val levels = remember { FloatArray(256) }
    val peaks = remember { FloatArray(256) }
    val trace = remember { FloatArray(16384) }
    var count by remember { mutableIntStateOf(0) }
    // The style [count] was read for: the arrays differ in size, and a frame
    // drawn as the style changes must not read one's count into the other.
    var drawn by remember { mutableStateOf(style) }
    var frame by remember { mutableLongStateOf(0L) }

    LaunchedEffect(style, playing) {
        NativeVisualizer.reset()
        count = 0
        while (playing) {
            withFrameNanos { now ->
                val read = when (style) {
                    VisualizerStyle.Spectrum -> NativeVisualizer.spectrum(levels, peaks)
                    VisualizerStyle.Oscilloscope -> NativeVisualizer.scope(trace)
                }
                // The scope keeps its last trace when nothing new has come.
                if (read > 0 || style == VisualizerStyle.Spectrum) {
                    count = read
                    drawn = style
                }
                frame = now
            }
        }
    }

    Canvas(modifier) {
        if (frame < 0L) return@Canvas // read, so that every frame redraws
        if (count <= 0) return@Canvas
        when (drawn) {
            VisualizerStyle.Spectrum -> {
                val count = minOf(count, levels.size)
                val pitch = size.width / count
                val gap = (pitch * 0.25f).coerceAtMost(3.dp.toPx())
                val peak = 2.dp.toPx()
                for (i in 0 until count) {
                    val x = i * pitch
                    val h = levels[i].coerceIn(0f, 1f) * size.height
                    drawRect(color, Offset(x, size.height - h), Size(pitch - gap, h))
                    val p = peaks[i].coerceIn(0f, 1f) * size.height
                    if (p > 0f) drawRect(Color.White, Offset(x, size.height - p - peak), Size(pitch - gap, peak))
                }
            }
            VisualizerStyle.Oscilloscope -> {
                val count = minOf(count, trace.size)
                if (count < 2) return@Canvas
                val half = size.height / 2
                val path = Path()
                // At most a point per pixel column: more says nothing on screen.
                val step = maxOf(1, count / size.width.toInt().coerceAtLeast(1))
                var i = 0
                while (i < count) {
                    val x = i.toFloat() / (count - 1) * size.width
                    val y = half - trace[i].coerceIn(-1f, 1f) * half
                    if (i == 0) path.moveTo(x, y) else path.lineTo(x, y)
                    i += step
                }
                drawPath(path, color, style = Stroke(width = 1.5.dp.toPx()))
            }
        }
    }
}
