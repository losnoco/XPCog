package co.losno.xpcog.engine

import android.content.Context
import android.util.Log
import java.io.File
import java.io.IOException

/**
 * The files XPCog ships beside itself on other platforms -- the SoundFont bank
 * and the equaliser's preset library -- copied out of the APK.
 *
 * The engine opens them by path (core/include/xpcog/core/AssetPath.hpp), and an
 * APK's assets are not files. So they are copied once per install or update
 * into the app's no-backup storage, with the subdirectory layout the engine
 * expects; the bank's list file names the banks beside it, so the layout is
 * what keeps it working. A stamp written last says which install the copy came
 * from, so a copy cut short is made again rather than trusted.
 */
object ShippedAssets {
    private val DIRECTORIES = listOf("soundfonts", "equalizer")
    private const val STAMP = ".installed-from"

    /** The directory holding the copy, or null when it could not be made. */
    fun extract(context: Context): File? {
        val target = File(context.noBackupFilesDir, "assets")
        val stamp = File(target, STAMP)
        val info = context.packageManager.getPackageInfo(context.packageName, 0)
        val install = "${info.longVersionCode}:${info.lastUpdateTime}"
        if (stamp.isFile && stamp.readText() == install) {
            return target
        }
        return try {
            target.deleteRecursively()
            for (directory in DIRECTORIES) {
                val names = context.assets.list(directory) ?: continue
                val into = File(target, directory)
                into.mkdirs()
                for (name in names) {
                    context.assets.open("$directory/$name").use { input ->
                        File(into, name).outputStream().use { input.copyTo(it) }
                    }
                }
            }
            stamp.writeText(install)
            target
        } catch (e: IOException) {
            Log.e("XPCog", "could not copy the shipped assets", e)
            null
        }
    }
}
