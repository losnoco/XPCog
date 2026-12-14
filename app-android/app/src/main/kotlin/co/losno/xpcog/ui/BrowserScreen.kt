package co.losno.xpcog.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import co.losno.xpcog.R
import java.io.File

/**
 * A folder browser over the device's shared storage, by path.
 *
 * Not the system file picker: that hands back content:// URIs, and the engine
 * opens files by path -- including the files a cue sheet, a playlist or a
 * minipsf names beside itself, which a picked URI gives no way to reach. The
 * engine decides what it can play; everything is listed, and a folder added
 * whole is scanned the way the desktop players scan one.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun BrowserScreen(
    directory: File,
    onOpen: (File) -> Unit,
    onBack: () -> Unit,
    onAdd: (List<File>) -> Unit,
) {
    val entries = remember(directory) {
        (directory.listFiles() ?: emptyArray())
            .filterNot { it.name.startsWith(".") }
            .sortedWith(compareBy<File>({ !it.isDirectory }, { it.name.lowercase() }))
    }
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(directory.name.ifEmpty { directory.path }, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = { onAdd(listOf(directory)) },
                icon = { Icon(painterResource(R.drawable.ic_playlist_add), contentDescription = null) },
                text = { Text(stringResource(R.string.add_folder)) },
            )
        },
    ) { padding ->
        LazyColumn(modifier = Modifier.fillMaxSize().padding(padding)) {
            items(entries, key = { it.path }) { file ->
                ListItem(
                    modifier = Modifier.clickable { if (file.isDirectory) onOpen(file) else onAdd(listOf(file)) },
                    headlineContent = { Text(file.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    leadingContent = {
                        Icon(
                            painterResource(if (file.isDirectory) R.drawable.ic_folder else R.drawable.ic_music_note),
                            contentDescription = null,
                        )
                    },
                )
            }
        }
    }
}
