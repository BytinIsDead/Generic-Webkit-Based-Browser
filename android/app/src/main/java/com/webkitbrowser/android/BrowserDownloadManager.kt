package com.webkitbrowser.android

import android.content.ContentValues
import android.content.Context
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors

/**
 * Download manager for Android.
 *
 * WPEView 0.3.3 has no native download callback, so downloads are started from the injected page
 * bridge (links with a download attribute or common file extensions call prompt("__wbDownload__…")).
 * Each download runs on a background thread with HttpURLConnection and is written into the public
 * Downloads collection under Download/WebKitBrowser through MediaStore (API 29+; minSdk is 31).
 * Progress is reported to [onChanged] on the main thread and stored in the repository.
 */
class BrowserDownloadManager(
    private val context: Context,
    private val repo: BrowserRepository,
    private val onChanged: (DownloadEntry) -> Unit
) {
    private val executor = Executors.newFixedThreadPool(2)
    private val main = Handler(Looper.getMainLooper())

    fun start(url: String, suggestedName: String, mime: String, cookie: String, referer: String, userAgent: String) {
        if (!UrlHelper.isWebUrl(url)) return
        val name = UrlHelper.sanitizeFilename(suggestedName.ifEmpty { UrlHelper.filenameFromUrl(url) })
        executor.execute {
            var conn: HttpURLConnection? = null
            var entry: DownloadEntry? = null
            var uri: android.net.Uri? = null
            try {
                conn = (URL(url).openConnection() as HttpURLConnection)
                conn.connectTimeout = 15000
                conn.readTimeout = 30000
                conn.instanceFollowRedirects = true
                conn.setRequestProperty("User-Agent", userAgent.ifEmpty { UrlHelper.UA })
                conn.setRequestProperty("Accept", "*/*")
                if (cookie.isNotEmpty()) conn.setRequestProperty("Cookie", cookie)
                if (referer.isNotEmpty()) conn.setRequestProperty("Referer", referer)
                conn.connect()
                val code = conn.responseCode
                if (code !in 200..299) throw IllegalStateException("HTTP $code")
                val contentType = conn.contentType ?: mime.ifEmpty { "application/octet-stream" }
                val cleanMime = contentType.substringBefore(';').trim().ifEmpty { "application/octet-stream" }
                val disposition = conn.getHeaderField("Content-Disposition") ?: ""
                val finalName = UrlHelper.sanitizeFilename(dispositionName(disposition) ?: name)
                val total = conn.contentLengthLong

                val values = ContentValues().apply {
                    put(MediaStore.Downloads.DISPLAY_NAME, finalName)
                    put(MediaStore.Downloads.MIME_TYPE, cleanMime)
                    put(MediaStore.Downloads.RELATIVE_PATH, "Download/WebKitBrowser")
                    put(MediaStore.Downloads.IS_PENDING, 1)
                }
                val resolver = context.contentResolver
                uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                    ?: throw IllegalStateException("Cannot create the download file")
                val newEntry = repo.addDownload(url, finalName, "Download/WebKitBrowser/$finalName", cleanMime, total)
                entry = newEntry
                main.post { onChanged(newEntry) }

                val out = resolver.openOutputStream(uri!!) ?: throw IllegalStateException("Cannot open the download file")
                out.use { output ->
                    conn.inputStream.use { input ->
                        val buf = ByteArray(16384)
                        var received = 0L
                        var lastTick = 0L
                        while (true) {
                            val n = input.read(buf)
                            if (n <= 0) break
                            output.write(buf, 0, n)
                            received += n
                            repo.updateDownload(newEntry.id, received, total)
                            val now = System.currentTimeMillis()
                            if (now - lastTick > 200) {
                                lastTick = now
                                val snapshot = repo.findDownload(newEntry.id)
                                if (snapshot != null) main.post { onChanged(snapshot) }
                            }
                        }
                    }
                }
                val done = ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }
                resolver.update(uri!!, done, null, null)
                repo.finishDownload(newEntry.id, true)
                repo.findDownload(newEntry.id)?.let { final -> main.post { onChanged(final) } }
            } catch (e: Exception) {
                val failedEntry = entry
                if (failedEntry != null) {
                    repo.finishDownload(failedEntry.id, false, e.message ?: "Download failed")
                    repo.findDownload(failedEntry.id)?.let { final -> main.post { onChanged(final) } }
                } else {
                    val failed = repo.addDownload(url, name, "", mime, -1L)
                    repo.finishDownload(failed.id, false, e.message ?: "Download failed")
                    repo.findDownload(failed.id)?.let { final -> main.post { onChanged(final) } }
                }
                try {
                    if (uri != null) context.contentResolver.delete(uri!!, null, null)
                } catch (_: Exception) {
                }
            } finally {
                conn?.disconnect()
            }
        }
    }

    private fun dispositionName(header: String): String? {
        if (header.isEmpty()) return null
        val star = Regex("filename\\*\\s*=\\s*[^']*'[^']*'([^;]+)", RegexOption.IGNORE_CASE).find(header)
        if (star != null) {
            try {
                return java.net.URLDecoder.decode(star.groupValues[1].trim().trim('"'), "UTF-8")
            } catch (_: Exception) {
                return star.groupValues[1].trim().trim('"')
            }
        }
        val plain = Regex("filename\\s*=\\s*\"?([^\";]+)\"?", RegexOption.IGNORE_CASE).find(header)
        return plain?.groupValues?.get(1)?.trim()
    }

    /** Converts a completed download to a shareable content URI (unused placeholder guard removed). */
    fun localHint(entry: DownloadEntry): String = entry.path
}
