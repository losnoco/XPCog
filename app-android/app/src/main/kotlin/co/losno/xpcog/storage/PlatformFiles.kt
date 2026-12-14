package co.losno.xpcog.storage

import android.content.Context
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import androidx.annotation.Keep

/**
 * The engine's files under /storage, read through the granted folders. Called
 * from native code on the engine's own threads (app-android/jni/AndroidFiles.cpp):
 * each method answers for one path and never throws, since a failure there is
 * only "no such file" to the engine.
 */
@Keep
object PlatformFiles {
    private lateinit var context: Context

    fun init(context: Context) {
        this.context = context.applicationContext
    }

    /** A descriptor the caller owns and closes, or -1. */
    @JvmStatic
    fun open(path: String): Int = runCatching {
        val document = MusicFolders.documentFor(path) ?: return -1
        context.contentResolver.openFileDescriptor(document, "r")?.detachFd() ?: -1
    }.getOrDefault(-1)

    /** Kind (0 file, 1 folder, 2 other), size in bytes and modification time in seconds; null if absent. */
    @JvmStatic
    fun status(path: String): LongArray? = runCatching {
        val document = MusicFolders.documentFor(path) ?: return null
        context.contentResolver.query(
            document,
            arrayOf(Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED),
            null, null, null,
        )?.use { cursor ->
            if (!cursor.moveToFirst()) {
                return null
            }
            val kind = if (cursor.getString(0) == Document.MIME_TYPE_DIR) 1L else 0L
            longArrayOf(kind, cursor.getLong(1), cursor.getLong(2) / 1000)
        }
    }.getOrNull()

    /** Each entry of the folder at [path] as a kind letter (f or d) and its name; null if it cannot be listed. */
    @JvmStatic
    fun list(path: String): Array<String>? = runCatching {
        val document = MusicFolders.documentFor(path) ?: return null
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(
            document,
            DocumentsContract.getDocumentId(document),
        )
        context.contentResolver.query(
            children,
            arrayOf(Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE),
            null, null, null,
        )?.use { cursor ->
            Array(cursor.count) {
                cursor.moveToNext()
                val kind = if (cursor.getString(1) == Document.MIME_TYPE_DIR) "d" else "f"
                kind + cursor.getString(0)
            }
        }
    }.getOrNull()
}
