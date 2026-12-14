package co.losno.xpcog.storage

import android.content.Context
import android.content.SharedPreferences
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import androidx.annotation.Keep
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * The engine's password store: platform::SecretStore on Android, called from
 * native code (app-android/jni/AndroidSecrets.cpp). It holds the ListenBrainz
 * token, as the Credential Manager does on Windows and libsecret on Linux.
 *
 * Each record is encrypted with an AES key that lives in the Android Keystore
 * and never leaves it, then kept in a private SharedPreferences file. That file
 * is outside the backup rules (res/xml), and a backup would be useless anyway:
 * the key does not travel with it, so a restored record could not be read.
 */
@Keep
object Secrets {
    private const val KEYSTORE = "AndroidKeyStore"
    private const val KEY_ALIAS = "xpcog-secrets"
    private const val FILE = "secrets"
    private const val TRANSFORMATION = "AES/GCM/NoPadding"
    private const val TAG_BITS = 128

    private lateinit var preferences: SharedPreferences

    fun init(context: Context) {
        preferences = context.applicationContext.getSharedPreferences(FILE, Context.MODE_PRIVATE)
    }

    @JvmStatic
    fun available(): Boolean = runCatching { key() }.isSuccess

    @JvmStatic
    fun save(service: String, user: String, secret: String): Boolean = runCatching {
        preferences.edit()
            .putString("$service.user", encrypt(user))
            .putString("$service.secret", encrypt(secret))
            .commit()
    }.getOrDefault(false)

    /** User and secret, or null when there is no record or it cannot be read. */
    @JvmStatic
    fun load(service: String): Array<String>? = runCatching {
        val user = preferences.getString("$service.user", null) ?: return null
        val secret = preferences.getString("$service.secret", null) ?: return null
        arrayOf(decrypt(user), decrypt(secret))
    }.getOrNull()

    @JvmStatic
    fun erase(service: String): Boolean =
        preferences.edit().remove("$service.user").remove("$service.secret").commit()

    private fun key(): SecretKey {
        val store = KeyStore.getInstance(KEYSTORE).apply { load(null) }
        (store.getKey(KEY_ALIAS, null) as? SecretKey)?.let { return it }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE)
        generator.init(
            KeyGenParameterSpec.Builder(KEY_ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build(),
        )
        return generator.generateKey()
    }

    /** The cipher's IV, then the ciphertext with its tag, in Base64. */
    private fun encrypt(text: String): String {
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.ENCRYPT_MODE, key())
        val sealed = cipher.doFinal(text.toByteArray(Charsets.UTF_8))
        return Base64.encodeToString(cipher.iv + sealed, Base64.NO_WRAP)
    }

    private fun decrypt(stored: String): String {
        val bytes = Base64.decode(stored, Base64.NO_WRAP)
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(TAG_BITS, bytes, 0, 12))
        return String(cipher.doFinal(bytes, 12, bytes.size - 12), Charsets.UTF_8)
    }
}
