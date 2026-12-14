package co.losno.xpcog.ui

import androidx.activity.BackEventCompat
import androidx.activity.compose.PredictiveBackHandler
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import kotlin.coroutines.cancellation.CancellationException

/**
 * Where a back gesture has got to: how far it has been dragged, how far the
 * screen has gone once it was let go, and from which edge it came.
 */
class BackProgress {
    val drag = Animatable(0f)
    val leave = Animatable(0f)
    var fromLeft by mutableStateOf(true)

    suspend fun reset() {
        drag.snapTo(0f)
        leave.snapTo(0f)
    }
}

/**
 * Follows the system's back gesture: [progress] tracks the drag, and when the
 * gesture is completed the screen is sent on its way before [onBack]; a
 * cancelled one settles back. The three-button Back, which has no drag, goes
 * straight to the exit. [onStart] runs as a gesture begins, [onSettled] once
 * it has come to rest either way.
 */
@Composable
fun PredictiveBack(
    enabled: Boolean,
    progress: BackProgress,
    onStart: () -> Unit = {},
    onSettled: () -> Unit = {},
    resetAfterBack: Boolean = true,
    onBack: () -> Unit,
) {
    val scope = rememberCoroutineScope()
    PredictiveBackHandler(enabled = enabled) { events ->
        onStart()
        try {
            events.collect { event ->
                progress.fromLeft = event.swipeEdge != BackEventCompat.EDGE_RIGHT
                progress.drag.snapTo(event.progress)
            }
            progress.leave.animateTo(1f, tween(durationMillis = 200))
            onBack()
            // Kept where it went when what left is still animating out on
            // its own; the caller resets it before showing it again.
            if (resetAfterBack) progress.reset()
            onSettled()
        } catch (cancelled: CancellationException) {
            // This coroutine is finished; the settling runs in the screen's.
            scope.launch {
                progress.drag.animateTo(0f)
                onSettled()
            }
            throw cancelled
        }
    }
}

/**
 * Now Playing's: it shrinks and drops a little with the drag, as the sheet it
 * is in MobileCog would, then goes down off the screen.
 */
fun Modifier.leavingSheet(progress: BackProgress, height: Float): Modifier = graphicsLayer {
    val drag = progress.drag.value
    val scale = 1f - 0.1f * drag
    scaleX = scale
    scaleY = scale
    translationY = height * 0.08f * drag + height * progress.leave.value
    shape = RoundedCornerShape((28 * drag).dp)
    clip = drag > 0f
}

/**
 * Material's predictive back for a screen that leaves to reveal the one
 * under it: it shrinks a little and rounds its corners as the gesture is
 * dragged, then slides out towards the side the gesture came from.
 */
fun Modifier.leavingScreen(progress: BackProgress, width: Float): Modifier = graphicsLayer {
    val drag = progress.drag.value
    val leave = progress.leave.value
    val direction = if (progress.fromLeft) 1f else -1f
    val scale = 1f - 0.1f * drag
    scaleX = scale
    scaleY = scale
    translationX = direction * (width * 0.04f * drag + width * leave)
    alpha = 1f - leave
    shape = RoundedCornerShape((28 * drag).dp)
    clip = drag > 0f
    shadowElevation = if (drag > 0f) 8.dp.toPx() else 0f
}

/**
 * One screen of a stack, with the one under it shown behind while a back
 * gesture is under way. Each screen keeps its saved state by [keyOf], so the
 * one revealed is the one that was left, and it stays the same composition
 * when the gesture is completed and it comes to the front.
 */
@Composable
fun <T> PredictiveBackStack(
    current: T,
    previous: T?,
    keyOf: (T) -> String,
    onBack: () -> Unit,
    hasPrevious: Boolean = previous != null,
    enabled: Boolean = true,
    content: @Composable (T) -> Unit,
) {
    val holder = rememberSaveableStateHolder()
    val progress = remember { BackProgress() }
    var revealing by remember { mutableStateOf(false) }
    PredictiveBack(
        enabled = enabled && hasPrevious,
        progress = progress,
        onStart = { revealing = true },
        onSettled = { revealing = false },
        onBack = onBack,
    )
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val width = constraints.maxWidth.toFloat()
        val behind = revealing && hasPrevious
        // A null screen is a screen too (Settings' overview is no page).
        @Suppress("UNCHECKED_CAST")
        val screens = if (behind) listOf(previous as T, current) else listOf(current)
        screens.forEachIndexed { index, screen ->
            key(keyOf(screen)) {
                holder.SaveableStateProvider(keyOf(screen)) {
                    Box(
                        Modifier.fillMaxSize().then(
                            when {
                                behind && index == 1 -> Modifier.leavingScreen(progress, width)
                                behind -> Modifier.drawWithContent {
                                    drawContent()
                                    // Dimmed behind the screen that leaves, less as it goes.
                                    drawRect(Color.Black, alpha = 0.25f * (1f - progress.leave.value))
                                }
                                else -> Modifier
                            },
                        ),
                    ) { content(screen) }
                }
            }
        }
    }
}
