package co.losno.xpcog.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import co.losno.xpcog.R
import co.losno.xpcog.storage.PlatformFiles
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

private data class Entry(val name: String, val folder: Boolean)

/**
 * A folder browser inside the folders the listener granted, by path.
 *
 * Listed through the same lookup the engine reads with (PlatformFiles), so
 * what shows here is what the engine can open. Everything is listed and the
 * engine decides what it can play; a folder added whole is scanned the way the
 * desktop players scan one.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun BrowserScreen(
    path: String,
    onOpen: (String) -> Unit,
    onBack: () -> Unit,
    onAdd: (List<String>) -> Unit,
) {
    // Off the main thread: a folder of a few thousand files is a provider query
    // long enough to be felt.
    val entries by produceState<List<Entry>?>(initialValue = null, path) {
        value = withContext(Dispatchers.IO) {
            (PlatformFiles.list(path) ?: emptyArray())
                .map { Entry(it.substring(1), it.startsWith("d")) }
                .filterNot { it.name.startsWith(".") }
                .sortedWith(compareBy<Entry>({ !it.folder }, { it.name.lowercase() }))
        }
    }
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(path.substringAfterLast('/').ifEmpty { path }, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = { onAdd(listOf(path)) },
                icon = { Icon(painterResource(R.drawable.ic_playlist_add), contentDescription = null) },
                text = { Text(stringResource(R.string.add_folder)) },
            )
        },
    ) { padding ->
        val list = entries
        if (list == null) {
            Box(Modifier.fillMaxSize().padding(padding), contentAlignment = Alignment.Center) {
                CircularProgressIndicator()
            }
            return@Scaffold
        }
        LazyColumn(modifier = Modifier.fillMaxSize().padding(padding)) {
            items(list, key = { it.name }) { entry ->
                val full = "$path/${entry.name}"
                ListItem(
                    modifier = Modifier.clickable { if (entry.folder) onOpen(full) else onAdd(listOf(full)) },
                    headlineContent = { Text(entry.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    leadingContent = {
                        Icon(
                            painterResource(if (entry.folder) R.drawable.ic_folder else R.drawable.ic_music_note),
                            contentDescription = null,
                        )
                    },
                )
            }
        }
    }
}
