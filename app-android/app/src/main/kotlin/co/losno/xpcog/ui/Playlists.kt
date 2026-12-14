package co.losno.xpcog.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.Engine
import co.losno.xpcog.engine.NativePlaylist
import co.losno.xpcog.engine.NativePlaylist.PlaylistInfo

// The playlists, after MobileCog's (iOS/App/PlaylistsView.swift): switched
// between from the playlist's title, and listed to reorder, rename and delete
// them. One plays, marked with a speaker, while any one is shown.

/** What the playlists' dialogs are doing: naming a new one or an old one, or deleting one. */
sealed interface PlaylistPrompt {
    /** A new playlist, holding a copy of [row]'s track when it is 0 or more. */
    data class New(val row: Int = -1) : PlaylistPrompt
    data class Rename(val playlist: PlaylistInfo) : PlaylistPrompt
    data class Delete(val playlist: PlaylistInfo) : PlaylistPrompt
}

/** The playlist's name as the top bar's title, opening the menu of playlists. */
@Composable
fun PlaylistTitle(revision: Long, onPrompt: (PlaylistPrompt) -> Unit, onManage: () -> Unit) {
    var open by remember { mutableStateOf(false) }
    val playlists = remember(revision) { NativePlaylist.playlistList() }
    val shown = playlists.firstOrNull { it.shown }
    Box {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            modifier = Modifier.clickable { open = true }.padding(vertical = 4.dp),
        ) {
            Text(
                shown?.title?.ifEmpty { null } ?: stringResource(R.string.playlist),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f, fill = false),
            )
            Icon(painterResource(R.drawable.ic_expand_more), contentDescription = stringResource(R.string.playlists))
        }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            playlists.forEach { playlist ->
                DropdownMenuItem(
                    text = { Text(playlist.title, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                    leadingIcon = { PlaylistIcon(playlist) },
                    trailingIcon = {
                        if (playlist.shown) Icon(painterResource(R.drawable.ic_check), contentDescription = stringResource(R.string.shown))
                    },
                    onClick = {
                        open = false
                        Engine.edit { NativePlaylist.showPlaylist(playlist.id) }
                    },
                )
            }
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text(stringResource(R.string.new_playlist)) },
                leadingIcon = { Icon(painterResource(R.drawable.ic_add), contentDescription = null) },
                onClick = {
                    open = false
                    onPrompt(PlaylistPrompt.New())
                },
            )
            if (shown != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.rename_playlist_ellipsis)) },
                    leadingIcon = { Icon(painterResource(R.drawable.ic_edit), contentDescription = null) },
                    onClick = {
                        open = false
                        onPrompt(PlaylistPrompt.Rename(shown))
                    },
                )
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.manage_playlists)) },
                    leadingIcon = { Icon(painterResource(R.drawable.ic_list), contentDescription = null) },
                    onClick = {
                        open = false
                        onManage()
                    },
                )
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.delete_playlist_ellipsis)) },
                    leadingIcon = { Icon(painterResource(R.drawable.ic_delete), contentDescription = null) },
                    enabled = playlists.size > 1,
                    onClick = {
                        open = false
                        onPrompt(PlaylistPrompt.Delete(shown))
                    },
                )
            }
        }
    }
}

/** A speaker for the one playing, a list for the rest. */
@Composable
private fun PlaylistIcon(playlist: PlaylistInfo) {
    Icon(
        painterResource(if (playlist.playing) R.drawable.ic_volume_up else R.drawable.ic_queue_music),
        contentDescription = null,
        tint = if (playlist.playing) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
    )
}

/**
 * Every playlist: a tap shows it; a hold renames, moves or deletes it. In a
 * sheet over the playlist.
 */
@OptIn(ExperimentalMaterial3Api::class, ExperimentalFoundationApi::class)
@Composable
fun ManagePlaylists(revision: Long, onPrompt: (PlaylistPrompt) -> Unit, onDismiss: () -> Unit) {
    val playlists = remember(revision) { NativePlaylist.playlistList() }
    ModalBottomSheet(onDismissRequest = onDismiss) {
        TopAppBar(
            title = { Text(stringResource(R.string.playlists)) },
            actions = {
                IconButton(onClick = { onPrompt(PlaylistPrompt.New()) }) {
                    Icon(painterResource(R.drawable.ic_add), contentDescription = stringResource(R.string.new_playlist))
                }
                TextButton(onClick = onDismiss) { Text(stringResource(R.string.done)) }
            },
            colors = TopAppBarDefaults.topAppBarColors(containerColor = Color.Transparent),
        )
        LazyColumn(Modifier.padding(bottom = 24.dp)) {
            itemsIndexed(playlists, key = { _, it -> it.id }) { index, playlist ->
                var menu by remember { mutableStateOf(false) }
                Box {
                    ListItem(
                        headlineContent = { Text(playlist.title, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                        supportingContent = {
                            Text(pluralStringResource(R.plurals.track_count, playlist.count, playlist.count))
                        },
                        leadingContent = { PlaylistIcon(playlist) },
                        trailingContent = {
                            if (playlist.shown) {
                                Icon(
                                    painterResource(R.drawable.ic_check),
                                    contentDescription = stringResource(R.string.shown),
                                    tint = MaterialTheme.colorScheme.primary,
                                )
                            }
                        },
                        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
                        modifier = Modifier.combinedClickable(
                            onClick = {
                                Engine.edit { NativePlaylist.showPlaylist(playlist.id) }
                                onDismiss()
                            },
                            onLongClick = { menu = true },
                        ),
                    )
                    DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.rename_ellipsis)) },
                            leadingIcon = { Icon(painterResource(R.drawable.ic_edit), contentDescription = null) },
                            onClick = {
                                menu = false
                                onPrompt(PlaylistPrompt.Rename(playlist))
                            },
                        )
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.move_up)) },
                            leadingIcon = { Icon(painterResource(R.drawable.ic_arrow_upward), contentDescription = null) },
                            enabled = index > 0,
                            onClick = {
                                menu = false
                                Engine.edit { NativePlaylist.movePlaylist(playlist.id, index - 1) }
                            },
                        )
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.move_down)) },
                            leadingIcon = { Icon(painterResource(R.drawable.ic_arrow_downward), contentDescription = null) },
                            enabled = index < playlists.size - 1,
                            onClick = {
                                menu = false
                                Engine.edit { NativePlaylist.movePlaylist(playlist.id, index + 1) }
                            },
                        )
                        HorizontalDivider()
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.delete_ellipsis), color = MaterialTheme.colorScheme.error) },
                            leadingIcon = {
                                Icon(painterResource(R.drawable.ic_delete), contentDescription = null, tint = MaterialTheme.colorScheme.error)
                            },
                            enabled = playlists.size > 1,
                            onClick = {
                                menu = false
                                onPrompt(PlaylistPrompt.Delete(playlist))
                            },
                        )
                    }
                }
            }
        }
    }
}

/** Naming a playlist, or confirming its deletion; nothing for a null [prompt]. */
@Composable
fun PlaylistPromptDialog(prompt: PlaylistPrompt?, onDismiss: () -> Unit) {
    when (prompt) {
        null -> {}
        is PlaylistPrompt.Delete -> {
            val playlist = prompt.playlist
            AlertDialog(
                onDismissRequest = onDismiss,
                title = { Text(stringResource(R.string.delete_playlist_question, playlist.title)) },
                text = { Text(pluralStringResource(R.plurals.delete_playlist_tracks, playlist.count, playlist.count)) },
                confirmButton = {
                    TextButton(onClick = {
                        Engine.edit { NativePlaylist.deletePlaylist(playlist.id) }
                        onDismiss()
                    }) { Text(stringResource(R.string.delete_playlist), color = MaterialTheme.colorScheme.error) }
                },
                dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } },
            )
        }
        else -> {
            val renaming = prompt as? PlaylistPrompt.Rename
            val start = renaming?.playlist?.title.orEmpty()
            var name by remember(prompt) { mutableStateOf(TextFieldValue(start, TextRange(0, start.length))) }
            val focus = remember { FocusRequester() }
            LaunchedEffect(prompt) { focus.requestFocus() }
            val commit = {
                val text = name.text.trim()
                Engine.edit {
                    when (prompt) {
                        is PlaylistPrompt.Rename -> NativePlaylist.renamePlaylist(prompt.playlist.id, text)
                        is PlaylistPrompt.New -> NativePlaylist.newPlaylist(text, prompt.row)
                        else -> {}
                    }
                }
                onDismiss()
            }
            AlertDialog(
                onDismissRequest = onDismiss,
                title = { Text(stringResource(if (renaming != null) R.string.rename_playlist else R.string.new_playlist)) },
                text = {
                    OutlinedTextField(
                        value = name,
                        onValueChange = { name = it },
                        singleLine = true,
                        placeholder = { Text(stringResource(R.string.playlist)) },
                        modifier = Modifier.fillMaxWidth().focusRequester(focus),
                    )
                },
                confirmButton = {
                    TextButton(
                        onClick = commit,
                        enabled = renaming == null || name.text.isNotBlank(),
                    ) { Text(stringResource(if (renaming != null) R.string.rename else R.string.create)) }
                },
                dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } },
            )
        }
    }
}
