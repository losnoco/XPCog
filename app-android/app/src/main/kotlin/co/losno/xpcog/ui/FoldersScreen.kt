package co.losno.xpcog.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.storage.MusicFolder

/**
 * The folders XPCog may read, which the listener picks with the system's
 * folder picker. Everything the engine opens on shared storage is inside one
 * of these; see co.losno.xpcog.storage.MusicFolders.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun FoldersScreen(
    folders: List<MusicFolder>,
    onOpen: (MusicFolder) -> Unit,
    onRemove: (MusicFolder) -> Unit,
    onGrant: () -> Unit,
    onBack: () -> Unit,
    opened: Int = 0,
    onOpened: () -> Unit = {},
) {
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(stringResource(R.string.folders_title)) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = onGrant,
                icon = { Icon(painterResource(R.drawable.ic_add), contentDescription = null) },
                text = { Text(stringResource(R.string.folders_grant)) },
            )
        },
    ) { padding ->
        if (folders.isEmpty() && opened == 0) {
            Box(Modifier.fillMaxSize().padding(padding).padding(32.dp), contentAlignment = Alignment.Center) {
                Text(
                    stringResource(R.string.folders_empty),
                    style = MaterialTheme.typography.bodyLarge,
                    textAlign = TextAlign.Center,
                )
            }
            return@Scaffold
        }
        LazyColumn(modifier = Modifier.fillMaxSize().padding(padding)) {
            items(folders, key = { it.tree.toString() }) { folder ->
                ListItem(
                    modifier = Modifier.clickable { onOpen(folder) },
                    headlineContent = { Text(folder.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    supportingContent = { Text(folder.path, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    leadingContent = { Icon(painterResource(R.drawable.ic_folder), contentDescription = null) },
                    trailingContent = {
                        IconButton(onClick = { onRemove(folder) }) {
                            Icon(
                                painterResource(R.drawable.ic_close),
                                contentDescription = stringResource(R.string.folders_remove),
                            )
                        }
                    },
                )
            }
            // What other apps handed over, kept in XPCog's own storage.
            if (opened > 0) {
                item(key = "opened") {
                    ListItem(
                        modifier = Modifier.clickable(onClick = onOpened),
                        headlineContent = { Text(stringResource(R.string.opened_title)) },
                        supportingContent = {
                            Text(pluralStringResource(R.plurals.opened_count, opened, opened))
                        },
                        leadingContent = { Icon(painterResource(R.drawable.ic_music_note), contentDescription = null) },
                        trailingContent = { Icon(painterResource(R.drawable.ic_chevron_right), contentDescription = null) },
                    )
                }
            }
        }
    }
}
