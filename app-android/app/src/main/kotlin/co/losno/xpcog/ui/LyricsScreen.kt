package co.losno.xpcog.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePreferences
import co.losno.xpcog.engine.tr

/**
 * The playing track's lyrics: the file's own, a .lrc beside it, or LRCLIB's
 * when that is switched on. Decided by the same presenter the desktop lyrics
 * panes use (uicore/src/LyricsText.hpp), so the order of preference, the
 * wording and the timing are theirs. Timed lyrics follow the playing line.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun LyricsScreen(state: Engine.State, onBack: () -> Unit) {
    // Asked again when the track changes, and on the way in, since the
    // settings it follows may have changed while this screen was away.
    LaunchedEffect(state.currentRow, state.title, state.artist) {
        NativePreferences.lyricsRefresh()
    }
    // A LRCLIB answer arrives later; the engine's revision moves with it and
    // the position is polled anyway, so reading it on each state is enough.
    val revision = NativePreferences.lyricsRevision()
    val text = remember(revision) { NativePreferences.lyricsText() }
    val times = remember(revision) { NativePreferences.lyricsTimes() }
    val lines = remember(revision) { text[1].split('\n') }
    val current = if (times.isEmpty()) -1 else times.indexOfLast { it <= state.position }

    val list = rememberLazyListState()
    LaunchedEffect(current) {
        if (current >= 0) {
            list.animateScrollToItem((current - 3).coerceAtLeast(0))
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Text(text[0].ifEmpty { tr("Lyrics") }, maxLines = 1, overflow = TextOverflow.Ellipsis)
                },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
    ) { padding ->
        LazyColumn(
            state = list,
            modifier = Modifier.fillMaxSize().padding(padding),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            if (text[2].isNotEmpty()) {
                item {
                    Text(
                        text[2],
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp),
                    )
                }
            }
            itemsIndexed(lines) { index, line ->
                val playing = index == current
                Text(
                    line,
                    style = if (times.isEmpty()) MaterialTheme.typography.bodyLarge else MaterialTheme.typography.titleMedium,
                    fontWeight = if (playing) FontWeight.Bold else FontWeight.Normal,
                    color = when {
                        times.isEmpty() || playing -> MaterialTheme.colorScheme.onSurface
                        else -> MaterialTheme.colorScheme.onSurfaceVariant
                    },
                    modifier = Modifier.padding(horizontal = 24.dp),
                )
            }
        }
    }
}
