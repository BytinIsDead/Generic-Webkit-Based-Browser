package com.webkitbrowser.android

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.LruCache
import android.util.Base64
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors

/**
 * Downloads, caches and decodes favicons. Icons are stored as PNG files under filesDir/favicons and
 * kept in a small in-memory cache. Network work runs on a background executor; results are posted to
 * the main thread.
 */
class FaviconStore(context: Context) {
    private val dir = File(context.filesDir, "favicons").apply { mkdirs() }
    private val memory = LruCache<String, Bitmap>(64)
    private val executor = Executors.newFixedThreadPool(2)
    private val main = android.os.Handler(android.os.Looper.getMainLooper())
    private val failedHosts = mutableSetOf<String>()

    fun cachedFile(url: String): File = File(dir, Integer.toHexString(url.hashCode()) + ".png")

    /** Loads a cached favicon from memory or disk, or null when it has not been fetched yet. */
    fun loadCached(url: String): Bitmap? {
        if (url.isEmpty()) return null
        memory.get(url)?.let { return it }
        val file = cachedFile(url)
        if (!file.exists()) return null
        val bmp = BitmapFactory.decodeFile(file.absolutePath) ?: return null
        memory.put(url, bmp)
        return bmp
    }

    /** Returns a data: URL for a cached favicon, used by the HTML start page. */
    fun dataUrl(url: String): String {
        val file = cachedFile(url)
        if (!file.exists()) return ""
        return try {
            val bytes = file.readBytes()
            "data:image/png;base64," + Base64.encodeToString(bytes, Base64.NO_WRAP)
        } catch (_: Exception) {
            ""
        }
    }

    /**
     * Fetches a favicon for pageUrl. Tries the discovered icon URLs first, then the site's
     * /favicon.ico and finally the DuckDuckGo icon service. Calls onReady with the cache key (page
     * host URL) on the main thread when an icon was stored.
     */
    fun fetch(pageUrl: String, candidates: List<String>, onReady: (String) -> Unit) {
        val host = UrlHelper.hostOf(pageUrl)
        if (host.isEmpty()) return
        val key = keyForHost(pageUrl)
        if (loadCached(key) != null) {
            onReady(key)
            return
        }
        synchronized(failedHosts) {
            if (failedHosts.contains(key)) return
        }
        val urls = mutableListOf<String>()
        urls.addAll(candidates.take(4))
        urls.add("https://$host/favicon.ico")
        urls.add("http://$host/favicon.ico")
        urls.add("https://icons.duckduckgo.com/ip3/$host.ico")
        urls.add("https://www.google.com/s2/favicons?domain=$host&sz=64")
        executor.execute {
            var saved: Bitmap? = null
            for (u in urls) {
                val bmp = downloadBitmap(u)
                if (bmp != null) {
                    try {
                        val out = ByteArrayOutputStream()
                        bmp.compress(Bitmap.CompressFormat.PNG, 100, out)
                        cachedFile(key).writeBytes(out.toByteArray())
                        saved = bmp
                    } catch (_: Exception) {
                    }
                    break
                }
            }
            if (saved != null) {
                memory.put(key, saved)
                main.post { onReady(key) }
            } else {
                synchronized(failedHosts) { failedHosts.add(key) }
            }
        }
    }

    /** Favicon cache key for a page URL: scheme + host. */
    fun keyForHost(pageUrl: String): String {
        val scheme = if (UrlHelper.isHttps(pageUrl)) "https" else "http"
        return "$scheme://" + UrlHelper.hostOf(pageUrl)
    }

    private fun downloadBitmap(url: String): Bitmap? {
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(url).openConnection() as HttpURLConnection)
            conn.connectTimeout = 6000
            conn.readTimeout = 6000
            conn.instanceFollowRedirects = true
            conn.setRequestProperty("User-Agent", UrlHelper.UA)
            conn.setRequestProperty("Accept", "image/*,*/*;q=0.8")
            if (conn.responseCode !in 200..299) return null
            val bytes = conn.inputStream.use { input ->
                val buf = ByteArrayOutputStream()
                val chunk = ByteArray(8192)
                var total = 0
                while (true) {
                    val n = input.read(chunk)
                    if (n <= 0) break
                    total += n
                    if (total > 512 * 1024) break
                    buf.write(chunk, 0, n)
                }
                buf.toByteArray()
            }
            if (bytes.isEmpty()) null else BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
        } catch (_: Exception) {
            null
        } finally {
            conn?.disconnect()
        }
    }
}
