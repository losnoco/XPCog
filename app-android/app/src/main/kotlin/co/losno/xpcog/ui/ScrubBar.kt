package co.losno.xpcog.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChange
import androidx.compose.ui.platform.LocalViewConfiguration
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.log10

/** The playing track's shape, as the session summarises it (core's WaveformSummary). */
class Waveform(val buckets: Int, val analysed: Int, val peak: ByteArray, val rms: ByteArray) {
    companion object {
        /** NativeEngine.waveform's bytes, or null for none. */
        fun parse(bytes: ByteArray): Waveform? {
            if (bytes.size < 8) return null
            fun int(at: Int) = (0 until 4).sumOf { (bytes[at + it].toInt() and 0xFF) shl (8 * it) }
            val count = int(0)
            if (count <= 0 || bytes.size < 8 + 2 * count) return null
            return Waveform(count, int(4), bytes.copyOfRange(8, 8 + count), bytes.copyOfRange(8 + count, 8 + 2 * count))
        }
    }
}

/**
 * How fast the thumb follows the finger: slower the further the finger moves
 * from the bar, as MobileCog's ScrubbingSlider has it (after the Music app's).
 */
enum class ScrubSpeed(val factor: Float, val label: Int) {
    Full(1f, R.string.scrub_full),
    Half(0.5f, R.string.scrub_half),
    Quarter(0.25f, R.string.scrub_quarter),
    Fine(0.125f, R.string.scrub_fine);

    companion object {
        fun at(distanceDp: Float) = when {
            distanceDp < 50f -> Full
            distanceDp < 100f -> Half
            distanceDp < 150f -> Quarter
            else -> Fine
        }
    }
}

/** The GTK seek bar's log scale (app-gtk/src/SeekBar.cpp): -48 dB at the baseline. */
private const val LOG_FLOOR_DB = -48.0

private fun scale(value: Byte, logarithmic: Boolean): Float {
    val v = value.toInt() and 0xFF
    if (v == 0) return 0f
    val linear = v / 255.0
    if (!logarithmic) return linear.toFloat()
    return (1.0 - 20.0 * log10(linear) / LOG_FLOOR_DB).coerceIn(0.0, 1.0).toFloat()
}

/**
 * One level's outline across the analysed columns: along the top edge, then
 * back along the bottom unless rectified, filled in one go so there are no
 * seams between columns. The desktop's drawing, column for column.
 */
private fun outline(
    values: ByteArray, wave: Waveform, columns: Int, analysedColumns: Int,
    baseline: Float, amplitude: Float, rectified: Boolean, logarithmic: Boolean,
): Path {
    val perColumn = wave.buckets.toDouble() / columns
    val level = FloatArray(analysedColumns) { x ->
        val first = (x * perColumn).toInt()
        val last = maxOf(first, ((x + 1) * perColumn).toInt() - 1)
        var top: Byte = 0
        for (i in first..minOf(last, values.size - 1)) {
            if ((values[i].toInt() and 0xFF) > (top.toInt() and 0xFF)) top = values[i]
        }
        // A hairline at least, so silence still shows where the track is.
        maxOf(scale(top, logarithmic) * amplitude, 0.5f)
    }
    return Path().apply {
        moveTo(0f, baseline)
        for (x in 0 until analysedColumns) {
            lineTo(x.toFloat(), baseline - level[x])
            lineTo(x + 1f, baseline - level[x])
        }
        lineTo(analysedColumns.toFloat(), baseline)
        if (!rectified) {
            for (x in analysedColumns - 1 downTo 0) {
                lineTo(x + 1f, baseline + level[x])
                lineTo(x.toFloat(), baseline + level[x])
            }
        }
        close()
    }
}

/**
 * The position bar of Now Playing: the track's waveform when there is one,
 * the played part in the album's accent, or a plain bar with a thumb. A drag
 * moves the position from where it was, slower as the finger strays above or
 * below; a tap jumps. [onScrub] hears the position and speed while dragged,
 * and null at the end; [onSeek] gets where it was let go.
 */
@Composable
fun ScrubBar(
    position: Double,
    length: Double,
    waveform: Waveform?,
    logarithmic: Boolean,
    rectified: Boolean,
    onScrub: (Double?, ScrubSpeed?) -> Unit,
    onSeek: (Double) -> Unit,
    modifier: Modifier = Modifier,
) {
    var scrubbed by remember { mutableStateOf<Double?>(null) }
    val shown = scrubbed ?: position
    val enabled = length > 0
    val accent = MaterialTheme.colorScheme.primary
    val content = MaterialTheme.colorScheme.onSurface
    val currentLength by rememberUpdatedState(length)
    val currentPosition by rememberUpdatedState(position)
    val slop = LocalViewConfiguration.current.touchSlop
    val tall = waveform != null

    Canvas(
        modifier
            .fillMaxWidth()
            .height(if (tall) 44.dp else 28.dp)
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                awaitEachGesture {
                    val down = awaitFirstDown()
                    down.consume()
                    var value = currentPosition
                    var lastX = down.position.x
                    var moved = false
                    var travel = 0f
                    while (true) {
                        val event = awaitPointerEvent()
                        val change = event.changes.firstOrNull { it.id == down.id } ?: break
                        if (!change.pressed) break
                        travel += abs(change.positionChange().x) + abs(change.positionChange().y)
                        if (!moved && travel < slop) continue
                        moved = true
                        val distance = abs(change.position.y - size.height / 2f) / density
                        val speed = ScrubSpeed.at(distance)
                        val span = currentLength
                        value = (value + (change.position.x - lastX) / size.width * span * speed.factor).coerceIn(0.0, span)
                        lastX = change.position.x
                        change.consume()
                        scrubbed = value
                        onScrub(value, speed)
                    }
                    if (!moved) {
                        value = (down.position.x / size.width * currentLength).coerceIn(0.0, currentLength)
                    }
                    scrubbed = null
                    onScrub(null, null)
                    onSeek(value)
                }
            },
    ) {
        val fraction = if (length > 0) (shown / length).coerceIn(0.0, 1.0).toFloat() else 0f
        val playhead = fraction * size.width
        if (waveform != null) {
            drawWaveform(waveform, playhead, logarithmic, rectified, accent, content)
        } else {
            drawPlain(playhead, accent, content, scrubbed != null)
        }
    }
}

private fun DrawScope.drawPlain(playhead: Float, accent: Color, content: Color, active: Boolean) {
    val track = 4.dp.toPx()
    val y = size.height / 2 - track / 2
    drawRoundRect(content.copy(alpha = 0.25f), Offset(0f, y), Size(size.width, track), CornerRadius(track / 2))
    drawRoundRect(accent, Offset(0f, y), Size(playhead, track), CornerRadius(track / 2))
    drawCircle(accent, radius = (if (active) 10.dp else 7.dp).toPx(), center = Offset(playhead, size.height / 2))
}

private fun DrawScope.drawWaveform(
    wave: Waveform, playhead: Float, logarithmic: Boolean, rectified: Boolean, accent: Color, content: Color,
) {
    val columns = size.width.toInt()
    if (columns <= 0) return
    val perColumn = wave.buckets.toDouble() / columns
    val analysedColumns = floor(wave.analysed / perColumn).toInt().coerceIn(0, columns)
    val half = size.height / 2
    val baseline = if (rectified) size.height else half
    val amplitude = if (rectified) size.height else half
    val peak = outline(wave.peak, wave, columns, analysedColumns, baseline, amplitude, rectified, logarithmic)
    val rms = outline(wave.rms, wave, columns, analysedColumns, baseline, amplitude, rectified, logarithmic)
    // The plain groove where the analysis has not reached yet.
    if (analysedColumns < columns) {
        val groove = 2.dp.toPx()
        val top = if (rectified) baseline - groove else half - groove / 2
        drawRect(content.copy(alpha = 0.25f), Offset(analysedColumns.toFloat(), top), Size(size.width - analysedColumns, groove))
    }
    clipRect(right = playhead) {
        drawPath(peak, accent.copy(alpha = 0.5f))
        drawPath(rms, accent)
    }
    clipRect(left = playhead) {
        drawPath(peak, content.copy(alpha = 0.3f))
        drawPath(rms, content.copy(alpha = 0.55f))
    }
    drawRect(content, Offset(playhead - 1.dp.toPx(), 0f), Size(2.dp.toPx(), size.height))
}
