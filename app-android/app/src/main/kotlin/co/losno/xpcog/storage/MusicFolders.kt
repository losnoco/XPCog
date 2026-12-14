package co.losno.xpcog.storage

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/** A folder the listener granted, and the path the engine knows it by. */
data class MusicFolder(val tree: Uri, val path: String) {
    val name: String get() = path.substringAfterLast('/').ifEmpty { path }
}

/**
 * The folders XPCog may read: the trees the listener picked with the system's
 * folder picker, kept across restarts as persisted URI permissions.
 *
 * Only folders on the device's own storage or an SD card are taken, because
 * only there does a document have a path: the external storage provider names
 * `Music/Album/01.flac` on the phone's storage `primary:Music/Album/01.flac`,
 * so a path turns into a document and back again without asking anything.
 * That is what lets the engine keep addressing files by path -- see
 * app-android/jni/AndroidFiles.cpp.
 */
object MusicFolders {
    const val AUTHORITY = "com.android.externalstorage.documents"

    private lateinit var context: Context
    private val _folders = MutableStateFlow<List<MusicFolder>>(emptyList())
    val folders: StateFlow<List<MusicFolder>> = _folders.asStateFlow()

    fun init(context: Context) {
        this.context = context.applicationContext
        refresh()
    }

    /**
     * Keeps [tree], picked with ACTION_OPEN_DOCUMENT_TREE. False when it is not
     * a folder on the device's storage, which is the only kind that has a path.
     */
    fun add(tree: Uri): Boolean {
        if (tree.authority != AUTHORITY || pathOf(tree) == null) {
            return false
        }
        context.contentResolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        refresh()
        return true
    }

    fun remove(folder: MusicFolder) {
        // Already gone if the provider dropped it, which is the outcome wanted.
        try {
            context.contentResolver.releasePersistableUriPermission(
                folder.tree,
                Intent.FLAG_GRANT_READ_URI_PERMISSION,
            )
        } catch (_: SecurityException) {
        }
        refresh()
    }

    private fun refresh() {
        _folders.value = context.contentResolver.persistedUriPermissions
            .filter { it.isReadPermission && it.uri.authority == AUTHORITY }
            .mapNotNull { permission -> pathOf(permission.uri)?.let { MusicFolder(permission.uri, it) } }
            .sortedBy { it.path.lowercase() }
    }

    /** The path of a granted tree: `primary:Music` is /storage/emulated/0/Music. */
    private fun pathOf(tree: Uri): String? =
        runCatching { DocumentsContract.getTreeDocumentId(tree) }.getOrNull()?.let(::pathOfId)

    /**
     * The path of a document the system's file picker returned, when it is
     * inside a granted folder -- which is the only place the engine can read
     * it from -- and null otherwise.
     */
    fun pathOfDocument(document: Uri): String? {
        if (document.authority != AUTHORITY) {
            return null
        }
        val id = runCatching { DocumentsContract.getDocumentId(document) }.getOrNull() ?: return null
        return pathOfId(id)?.takeIf { documentFor(it) != null }
    }

    private fun pathOfId(id: String): String? {
        val volume = id.substringBefore(':', missingDelimiterValue = "")
        if (volume.isEmpty()) {
            return null
        }
        val root = volumeRoot(volume) ?: return null
        val relative = id.substringAfter(':').trim('/')
        return if (relative.isEmpty()) root else "$root/$relative"
    }

    /** Where a storage volume is mounted, by the name the provider gives it. */
    fun volumeRoot(volume: String): String? {
        if (volume == "primary") {
            @Suppress("DEPRECATION")
            return Environment.getExternalStorageDirectory().absolutePath
        }
        val storage = context.getSystemService(StorageManager::class.java)
        val match = storage.storageVolumes.firstOrNull { it.uuid.equals(volume, ignoreCase = true) }
        if (match != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            match.directory?.let { return it.absolutePath }
        }
        // Before Android 11 a volume does not say where it is mounted; this is
        // where every version mounts one.
        return if (match != null) "/storage/${match.uuid}" else null
    }

    /**
     * The document at [path], as a URI under the granted folder that holds it,
     * or null when no granted folder does.
     */
    fun documentFor(path: String): Uri? {
        val normal = path.replace(Regex("^/sdcard(?=/|$)"), primaryRoot()).trimEnd('/')
        val folder = _folders.value
            .filter { normal == it.path || normal.startsWith(it.path + "/") }
            .maxByOrNull { it.path.length } ?: return null
        val treeId = DocumentsContract.getTreeDocumentId(folder.tree)
        val volume = treeId.substringBefore(':')
        val root = volumeRoot(volume) ?: return null
        val relative = normal.removePrefix(root).trimStart('/')
        return DocumentsContract.buildDocumentUriUsingTree(folder.tree, "$volume:$relative")
    }

    @Suppress("DEPRECATION")
    private fun primaryRoot(): String = Environment.getExternalStorageDirectory().absolutePath
}
