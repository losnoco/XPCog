package co.losno.xpcog.ui

import android.text.format.Formatter
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.storage.OpenedFiles
import java.io.File

/**
 * The files other apps handed over, as XPCog keeps them (OpenedFiles): what
 * the Files app cannot show, with whether a playlist still plays each, and a
 * way to delete one, its rows with it.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun OpenedScreen(onBack: () -> Unit) {
    val context = LocalContext.current
    val copies by OpenedFiles.copies.collectAsStateWithLifecycle()
    val state by Engine.state.collectAsStateWithLifecycle()
    LaunchedEffect(Unit) { OpenedFiles.refresh(context) }
    val rows = remember(copies, state.playlistRevision) {
        NativePlaylist.rowsHolding(copies.map { it.path }.toTypedArray())
    }
    var deleting by remember { mutableStateOf<File?>(null) }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(stringResource(R.string.opened_title)) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(painterResource(R.drawable.ic_arrow_back), contentDescription = stringResource(R.string.back))
                    }
                },
            )
        },
    ) { padding ->
        if (copies.isEmpty()) {
            Box(Modifier.fillMaxSize().padding(padding).padding(32.dp), contentAlignment = Alignment.Center) {
                Text(
                    stringResource(R.string.opened_empty),
                    style = MaterialTheme.typography.bodyLarge,
                    textAlign = TextAlign.Center,
                )
            }
            return@Scaffold
        }
        LazyColumn(modifier = Modifier.fillMaxSize().padding(padding)) {
            item {
                Text(
                    stringResource(R.string.opened_note),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
                )
            }
            items(copies.size, key = { copies[it].path }) { index ->
                val file = copies[index]
                val held = rows.getOrElse(index) { 0 } > 0
                ListItem(
                    headlineContent = { Text(file.name, maxLines = 2, overflow = TextOverflow.Ellipsis) },
                    supportingContent = {
                        Text(
                            Formatter.formatShortFileSize(context, file.length()) + " · " +
                                stringResource(if (held) R.string.opened_in_playlist else R.string.opened_unused),
                        )
                    },
                    trailingContent = {
                        IconButton(onClick = { deleting = file }) {
                            Icon(painterResource(R.drawable.ic_delete), contentDescription = stringResource(R.string.opened_delete))
                        }
                    },
                )
            }
        }
    }

    deleting?.let { file ->
        AlertDialog(
            onDismissRequest = { deleting = null },
            title = { Text(stringResource(R.string.opened_delete_title, file.name)) },
            text = { Text(stringResource(R.string.opened_delete_body)) },
            confirmButton = {
                TextButton(onClick = {
                    OpenedFiles.delete(context, file)
                    deleting = null
                }) { Text(stringResource(R.string.opened_delete)) }
            },
            dismissButton = {
                TextButton(onClick = { deleting = null }) { Text(stringResource(android.R.string.cancel)) }
            },
        )
    }
}
