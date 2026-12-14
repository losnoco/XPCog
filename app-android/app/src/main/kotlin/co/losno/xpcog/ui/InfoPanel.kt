package co.losno.xpcog.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.NativePlaylist

/**
 * A track's details, as MobileCog's Info view and the desktop players' Info
 * panel give them: the same fields in the same wording (uicore's TrackText),
 * those with nothing to say left out. Sheet content; [row] is a view row, or
 * -1 for what plays. [revision] reads them again when the track changes.
 */
@Composable
fun InfoPanel(row: Int, revision: Long, artHash: String) {
    val rows = remember(row, revision) { NativePlaylist.infoRows(row) }
    LazyColumn(Modifier.fillMaxWidth().padding(bottom = 32.dp)) {
        item {
            Text(
                stringResource(R.string.info),
                style = MaterialTheme.typography.titleLarge,
                fontWeight = FontWeight.Bold,
                modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp),
            )
        }
        if (artHash.isNotEmpty()) {
            item {
                Box(Modifier.fillMaxWidth().padding(16.dp), contentAlignment = Alignment.Center) {
                    ArtworkView(artHash, 240.dp, 8.dp)
                }
            }
        }
        items(rows) { (label, value) ->
            // The name above the value: either can be long.
            Column(
                Modifier.fillMaxWidth().padding(horizontal = 24.dp, vertical = 8.dp),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Text(label, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                SelectionContainer { Text(value, style = MaterialTheme.typography.bodyLarge) }
            }
        }
    }
}
