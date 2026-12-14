package co.losno.xpcog.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePreferences

/**
 * The playing track's lyrics: the file's own, a .lrc beside it, or LRCLIB's
 * when that is switched on. Decided by the same presenter the desktop lyrics
 * panes use (uicore/src/LyricsText.hpp), so the order of preference, the
 * wording and the timing are theirs. Timed lyrics follow the playing line.
 * Opened from Now Playing in a sheet, as MobileCog's are.
 */
@Composable
fun LyricsPanel(state: Engine.State) {
    // Asked again when the track changes, and on the way in, since the
    // settings it follows may have changed while the sheet was closed.
    LaunchedEffect(state.title, state.artist, state.album) {
        NativePreferences.lyricsRefresh()
    }
    // A LRCLIB answer arrives later. The state changes with every tick of the
    // position, so reading the revision here is enough to see it.
    val revision = NativePreferences.lyricsRevision()
    val text = remember(revision) { NativePreferences.lyricsText() }
    val times = remember(revision) { NativePreferences.lyricsTimes() }
    val lines = remember(revision) { text.getOrElse(1) { "" }.split('\n') }
    val current = if (times.isEmpty()) -1 else times.indexOfLast { it <= state.position }

    val list = rememberLazyListState()
    LaunchedEffect(current) {
        if (current >= 0) {
            list.animateScrollToItem((current - 3).coerceAtLeast(0))
        }
    }

    LazyColumn(
        state = list,
        modifier = Modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        item {
            Text(
                text.getOrElse(0) { "" },
                style = MaterialTheme.typography.titleMedium,
                modifier = Modifier.padding(horizontal = 24.dp),
            )
        }
        if (text.getOrElse(2) { "" }.isNotEmpty()) {
            item {
                Text(
                    text[2],
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 24.dp, vertical = 4.dp),
                )
            }
        }
        itemsIndexed(lines) { index, line ->
            val playing = index == current
            Text(
                line,
                style = if (times.isEmpty()) MaterialTheme.typography.bodyLarge else MaterialTheme.typography.titleMedium,
                fontWeight = if (playing) FontWeight.Bold else FontWeight.Normal,
                color = if (times.isEmpty() || playing) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 24.dp),
            )
        }
        item { androidx.compose.foundation.layout.Spacer(Modifier.padding(bottom = 32.dp)) }
    }
}
