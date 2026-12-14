package co.losno.xpcog.ui

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.LruCache
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.Dp
import co.losno.xpcog.R
import co.losno.xpcog.engine.NativePlaylist
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlin.math.max
import kotlin.math.min

/**
 * Album art from the library, by the hash it is kept under, decoded at the
 * size it is drawn and cached: a playlist scrolls past the same few albums.
 */
object Artwork {
    private val cache = LruCache<String, Bitmap>(96)
    private val palettes = LruCache<String, AlbumPalette>(64)

    fun cached(hash: String, size: Int): Bitmap? = if (hash.isEmpty()) null else cache.get("$hash@$size")

    /** Read on the main thread, where the library is; decoded off it. */
    suspend fun load(hash: String, size: Int): Bitmap? {
        if (hash.isEmpty()) {
            return null
        }
        cached(hash, size)?.let { return it }
        val bytes = NativePlaylist.artwork(hash) ?: return null
        val bitmap = withContext(Dispatchers.Default) { decode(bytes, size) } ?: return null
        cache.put("$hash@$size", bitmap)
        return bitmap
    }

    suspend fun palette(hash: String): AlbumPalette? {
        if (hash.isEmpty()) {
            return null
        }
        palettes.get(hash)?.let { return it }
        val bitmap = load(hash, PALETTE_SIZE) ?: return null
        val palette = withContext(Dispatchers.Default) { AlbumPalette.of(bitmap) } ?: return null
        palettes.put(hash, palette)
        return palette
    }

    private const val PALETTE_SIZE = 48

    private fun decode(bytes: ByteArray, size: Int): Bitmap? {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
        var sample = 1
        while (min(bounds.outWidth, bounds.outHeight) / (sample * 2) >= size) {
            sample *= 2
        }
        val decoded = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, BitmapFactory.Options().apply { inSampleSize = sample })
            ?: return null
        val longest = max(decoded.width, decoded.height)
        if (longest <= size) {
            return decoded
        }
        val scale = size.toFloat() / longest
        return Bitmap.createScaledBitmap(decoded, max((decoded.width * scale).toInt(), 1), max((decoded.height * scale).toInt(), 1), true)
    }
}

/**
 * An album's colours, as MobileCog takes them from the art (ArtworkView.swift's
 * ArtworkPalette): the top and bottom halves' averages, darkened to carry
 * light text, and the most vivid hue as the accent.
 */
data class AlbumPalette(val top: Color, val bottom: Color, val accent: Color) {
    companion object {
        fun of(bitmap: Bitmap): AlbumPalette? {
            val width = bitmap.width
            val height = bitmap.height
            if (width == 0 || height == 0) {
                return null
            }
            val pixels = IntArray(width * height)
            bitmap.getPixels(pixels, 0, width, 0, 0, width, height)
            val halves = Array(2) { DoubleArray(4) }  // r, g, b, n
            val slices = Array(12) { DoubleArray(4) }  // weight, r, g, b
            val hsv = FloatArray(3)
            for (y in 0 until height) {
                for (x in 0 until width) {
                    val pixel = pixels[y * width + x]
                    val r = android.graphics.Color.red(pixel) / 255.0
                    val g = android.graphics.Color.green(pixel) / 255.0
                    val b = android.graphics.Color.blue(pixel) / 255.0
                    val half = halves[if (y < height / 2) 0 else 1]
                    half[0] += r; half[1] += g; half[2] += b; half[3] += 1.0
                    android.graphics.Color.colorToHSV(pixel, hsv)
                    if (hsv[1] <= 0.3f || hsv[2] <= 0.25f) {
                        continue
                    }
                    val slice = slices[min((hsv[0] / 360f * 12).toInt(), 11)]
                    val weight = (hsv[1] * hsv[2]).toDouble()
                    slice[0] += weight; slice[1] += r * weight; slice[2] += g * weight; slice[3] += b * weight
                }
            }
            val vivid = slices.maxBy { it[0] }
            val accent = if (vivid[0] > width * height * 0.02) {
                val (h, s, v) = hsvOf(vivid[1] / vivid[0], vivid[2] / vivid[0], vivid[3] / vivid[0])
                Color.hsv(h, s.coerceIn(0.45f, 0.85f), max(v, 0.9f))
            } else {
                Color(0.92f, 0.92f, 0.92f)
            }
            return AlbumPalette(background(halves[0]), background(halves[1]), accent)
        }

        /** An average, kept dark under light text. */
        private fun background(sum: DoubleArray): Color {
            val n = max(sum[3], 1.0)
            val (h, s, v) = hsvOf(sum[0] / n, sum[1] / n, sum[2] / n)
            return Color.hsv(h, min(s, 0.7f), min(v, 0.38f) * 0.85f + 0.06f)
        }

        private fun hsvOf(r: Double, g: Double, b: Double): Triple<Float, Float, Float> {
            val hsv = FloatArray(3)
            android.graphics.Color.RGBToHSV((r * 255).toInt(), (g * 255).toInt(), (b * 255).toInt(), hsv)
            return Triple(hsv[0], hsv[1], hsv[2])
        }
    }
}

/** The art for [hash] at [size], or null while it loads and without any. */
@Composable
fun rememberArtwork(hash: String, size: Dp): ImageBitmap? {
    val pixels = with(LocalDensity.current) { size.roundToPx() }
    val bitmap by produceState(Artwork.cached(hash, pixels), hash, pixels) {
        value = Artwork.load(hash, pixels)
    }
    return bitmap?.asImageBitmap()
}

@Composable
fun rememberPalette(hash: String): AlbumPalette? {
    val palette by produceState<AlbumPalette?>(null, hash) { value = Artwork.palette(hash) }
    return palette
}

/** The art, or a note on a tinted square where there is none. */
@Composable
fun ArtworkView(hash: String, size: Dp, corner: Dp, modifier: Modifier = Modifier) {
    val image = rememberArtwork(hash, size)
    val shape = RoundedCornerShape(corner)
    Box(modifier.size(size).clip(shape), contentAlignment = Alignment.Center) {
        if (image != null) {
            Image(image, contentDescription = null, contentScale = ContentScale.Crop, modifier = Modifier.fillMaxSize())
        } else {
            Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.surfaceVariant), contentAlignment = Alignment.Center) {
                Icon(
                    painterResource(R.drawable.ic_music_note),
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(size / 4).fillMaxSize(),
                )
            }
        }
    }
}
