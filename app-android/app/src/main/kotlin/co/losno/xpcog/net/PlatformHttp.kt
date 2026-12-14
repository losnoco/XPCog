package co.losno.xpcog.net

import android.os.SystemClock
import java.io.IOException
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

/**
 * The engine's HTTP requests, made by the platform's own stack.
 *
 * HttpURLConnection is what honours the system's proxy, the certificates the
 * user installed and the app's network security config, none of which libcurl
 * knows about. The engine's transport (app-android/jni/AndroidHttp.cpp) calls
 * [perform] on whichever native thread wants a request, and the answer goes
 * back as it arrives: the status, the header lines, the body in chunks.
 *
 * Both halves bind each other by name -- the native side finds [perform] and
 * registers the `external` callbacks in JNI_OnLoad -- so proguard-rules.pro
 * keeps this class whole.
 */
object PlatformHttp {
    private const val CHUNK = 16 * 1024
    private const val WATCH_MS = 250L

    /** One request in flight, as the watchdog sees it. */
    private class Transfer(val handle: Long, val deadline: Long) {
        @Volatile var connection: HttpURLConnection? = null
        @Volatile var cancelled = false
        @Volatile var timedOut = false
        @Volatile var done = false
    }

    private val transfers = mutableSetOf<Transfer>()

    /**
     * A blocked read does not return to ask whether it should stop: a radio
     * server that goes silent leaves it waiting, and so does a stream the
     * engine has already moved on from. So every 250 ms this asks each request's
     * sink, and disconnects the ones that should end -- disconnect() from
     * another thread is what makes a blocked read throw.
     *
     * The registry's lock is held across the call into native code, so a
     * request cannot finish, and its handle go stale, in the middle of one.
     */
    private val watchdog = Executors.newSingleThreadScheduledExecutor { runnable ->
        Thread(runnable, "XPCog HTTP watchdog").apply { isDaemon = true }
    }.also {
        it.scheduleWithFixedDelay(::watch, WATCH_MS, WATCH_MS, TimeUnit.MILLISECONDS)
    }

    private fun watch() {
        val now = SystemClock.elapsedRealtime()
        synchronized(transfers) {
            for (transfer in transfers) {
                if (transfer.done) continue
                if (now > transfer.deadline) {
                    transfer.timedOut = true
                } else if (isCancelled(transfer.handle)) {
                    transfer.cancelled = true
                } else {
                    continue
                }
                transfer.connection?.disconnect()
            }
        }
    }

    /**
     * Makes one request. Returns null when the response was read to its end, an
     * empty string when the sink stopped it, and otherwise why it failed.
     *
     * [headers] alternates names and values. Redirects are followed here rather
     * than by HttpURLConnection, which will not follow one from http to https --
     * the commonest kind a radio station's URL has.
     */
    @JvmStatic
    fun perform(
        method: String,
        url: String,
        headers: Array<String>,
        body: ByteArray?,
        connectTimeoutMs: Int,
        timeoutMs: Int,
        maxRedirects: Int,
        httpsRedirectsOnly: Boolean,
        handle: Long,
    ): String? {
        val deadline = if (timeoutMs > 0) SystemClock.elapsedRealtime() + timeoutMs else Long.MAX_VALUE
        val transfer = Transfer(handle, deadline)
        synchronized(transfers) { transfers += transfer }
        try {
            return run(transfer, method, url, headers, body, connectTimeoutMs, maxRedirects, httpsRedirectsOnly)
        } catch (e: IOException) {
            return when {
                transfer.cancelled -> ""
                transfer.timedOut -> "the request timed out"
                else -> e.toString()
            }
        } catch (e: RuntimeException) {
            // Malformed URLs and the like, which HttpURLConnection reports as
            // unchecked exceptions; a failed request either way.
            return e.toString()
        } finally {
            synchronized(transfers) {
                transfer.done = true
                transfers -= transfer
            }
            transfer.connection?.disconnect()
        }
    }

    private fun run(
        transfer: Transfer,
        firstMethod: String,
        firstUrl: String,
        headers: Array<String>,
        firstBody: ByteArray?,
        connectTimeoutMs: Int,
        maxRedirects: Int,
        httpsRedirectsOnly: Boolean,
    ): String? {
        var method = firstMethod
        var body = firstBody
        var url = URL(firstUrl)
        var redirects = 0

        while (true) {
            val connection = url.openConnection() as HttpURLConnection
            transfer.connection = connection
            connection.instanceFollowRedirects = false
            connection.useCaches = false
            connection.connectTimeout = connectTimeoutMs
            // No read timeout: a paused stream reads nothing for as long as the
            // pause lasts. The watchdog ends what should end.
            connection.readTimeout = 0
            connection.requestMethod = method
            for (i in 0 until headers.size - 1 step 2) {
                connection.setRequestProperty(headers[i], headers[i + 1])
            }
            if (body != null) {
                connection.doOutput = true
                connection.setFixedLengthStreamingMode(body.size)
                connection.outputStream.use { it.write(body) }
            }

            val status = connection.responseCode
            if (status in 300..399 && status != 304) {
                val location = connection.getHeaderField("Location")
                if (location != null) {
                    if (redirects >= maxRedirects) {
                        return "too many redirects"
                    }
                    val next = URL(url, location)
                    if (httpsRedirectsOnly && next.protocol != "https") {
                        return "refused a redirect to ${next.protocol}"
                    }
                    // What curl does by default: a POST redirected by 301, 302 or
                    // 303 is repeated as a GET.
                    if (method == "POST" && status in 301..303) {
                        method = "GET"
                        body = null
                    }
                    connection.disconnect()
                    url = next
                    redirects++
                    continue
                }
            }

            onStatus(transfer.handle, status)
            if (!sendHeaders(transfer.handle, connection)) return ""

            val stream: InputStream = (if (status >= 400) connection.errorStream else connection.inputStream)
                ?: return null
            stream.use { input ->
                val buffer = ByteArray(CHUNK)
                while (true) {
                    val read = input.read(buffer)
                    if (read < 0) return null
                    if (read > 0 && !onBody(transfer.handle, buffer, read)) return ""
                }
            }
        }
    }

    /**
     * The final response's header block as lines, the way the engine's ICY
     * parser and every other transport hand them over: the status line, each
     * header, then an empty line.
     */
    private fun sendHeaders(handle: Long, connection: HttpURLConnection): Boolean {
        val statusLine = connection.getHeaderField(0) ?: "HTTP/1.1 ${connection.responseCode}"
        if (!onHeader(handle, statusLine)) return false
        var i = 1
        while (true) {
            val name = connection.getHeaderFieldKey(i) ?: break
            val value = connection.getHeaderField(i) ?: ""
            if (!onHeader(handle, "$name: $value")) return false
            i++
        }
        return onHeader(handle, "")
    }

    @JvmStatic private external fun onStatus(handle: Long, status: Int)
    @JvmStatic private external fun onHeader(handle: Long, line: String): Boolean
    @JvmStatic private external fun onBody(handle: Long, data: ByteArray, length: Int): Boolean
    @JvmStatic private external fun isCancelled(handle: Long): Boolean
}
