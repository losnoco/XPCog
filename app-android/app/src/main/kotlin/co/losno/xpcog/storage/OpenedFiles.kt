package co.losno.xpcog.storage

import android.content.ContentResolver
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import android.util.Log
import androidx.core.content.IntentCompat
import co.losno.xpcog.engine.Engine
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

/**
 * Files another app hands XPCog, by "Open with" or by sharing: MobileCog's
 * MusicImporter. Such a file comes with a grant that lasts only as long as the
 * activity that received it, so it is copied into XPCog's own Music folder,
 * where it stays with the playlist that holds it, and opened from there. A
 * stream's address is opened as it is.
 *
 * What a playlist or cue sheet handed over this way refers to does not come
 * with it; the file alone is what arrives, as on iOS.
 */
object OpenedFiles {
    private const val TAG = "XPCog"
    private val scope: CoroutineScope = MainScope()
    private val mutableOutcomes = MutableSharedFlow<Outcome>(extraBufferCapacity = 4)

    /** What became of each handover, for the interface to show. */
    val outcomes: SharedFlow<Outcome> = mutableOutcomes

    sealed interface Outcome {
        /** Something was opened and is playing, or about to. */
        data object Opened : Outcome

        /** None of what was handed over is a kind of file XPCog plays. */
        data class Unsupported(val names: List<String>) : Outcome
    }

    /**
     * XPCog's own Music folder, in its internal storage, kept until the app is
     * removed. Not the external files directory: that is under /storage, and
     * the engine reads everything there through the granted folders
     * (jni/AndroidFiles.cpp), which this is not one of. Left out of backup,
     * as everything but the settings and the library is.
     */
    fun musicFolder(context: Context): File {
        val base = File(context.filesDir, "Music")
        base.mkdirs()
        return base
    }

    /** True when [intent] carries something to open; the work goes on in the background. */
    fun handle(context: Context, intent: Intent?): Boolean {
        val uris = urisOf(intent ?: return false)
        if (uris.isEmpty()) {
            return false
        }
        val app = context.applicationContext
        scope.launch {
            val streams = uris.filter { it.scheme == "http" || it.scheme == "https" }
            val files = uris - streams.toSet()
            val unsupported = mutableListOf<String>()
            val paths = withContext(Dispatchers.IO) {
                files.mapNotNull { uri ->
                    val name = displayName(app.contentResolver, uri)
                    if (!Engine.canOpen(name)) {
                        unsupported += name
                        null
                    } else {
                        keep(app, uri, name)
                    }
                }
            }
            var opened = false
            if (paths.isNotEmpty()) {
                Engine.openPaths(paths)
                opened = true
            }
            streams.forEach { opened = Engine.openUrl(it.toString()) || opened }
            mutableOutcomes.emit(if (opened) Outcome.Opened else Outcome.Unsupported(unsupported))
        }
        return true
    }

    private fun urisOf(intent: Intent): List<Uri> = when (intent.action) {
        Intent.ACTION_VIEW -> listOfNotNull(intent.data)
        Intent.ACTION_SEND -> listOfNotNull(IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java))
        Intent.ACTION_SEND_MULTIPLE ->
            IntentCompat.getParcelableArrayListExtra(intent, Intent.EXTRA_STREAM, Uri::class.java).orEmpty()
        else -> emptyList()
    }

    /** The file's name as its provider gives it, or the last part of its address. */
    private fun displayName(resolver: ContentResolver, uri: Uri): String {
        if (uri.scheme == ContentResolver.SCHEME_CONTENT) {
            runCatching {
                resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                    if (cursor.moveToFirst() && !cursor.isNull(0)) {
                        return cursor.getString(0)
                    }
                }
            }
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "track"
    }

    /**
     * Copies the file into the Music folder and returns where it went. A file
     * by the same name and of the same size is taken to be the same one,
     * handed over again, and reused; another of that name gets a number, as
     * MobileCog numbers it ("Song 2.flac").
     */
    private fun keep(context: Context, uri: Uri, name: String): String? {
        val folder = musicFolder(context)
        val safe = name.replace('/', '_').ifBlank { "track" }
        val size = runCatching {
            context.contentResolver.openAssetFileDescriptor(uri, "r")?.use { it.length }
        }.getOrNull() ?: -1L
        val stem = safe.substringBeforeLast('.', safe)
        val extension = safe.substringAfterLast('.', "").let { if (it.isEmpty()) "" else ".$it" }
        var target = File(folder, safe)
        var copy = 2
        while (target.exists()) {
            if (size >= 0 && target.length() == size) {
                return target.path
            }
            target = File(folder, "$stem $copy$extension")
            copy++
        }
        return try {
            context.contentResolver.openInputStream(uri)?.use { input ->
                target.outputStream().use { output -> input.copyTo(output) }
            } ?: return null
            target.path
        } catch (failure: Exception) {
            Log.w(TAG, "could not keep $uri", failure)
            target.delete()
            null
        }
    }
}
