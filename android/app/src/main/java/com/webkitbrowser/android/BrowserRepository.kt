package com.webkitbrowser.android

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

fun sanitizeUserAgent(raw: String): String =
    raw.map { if (it == '\t') ' ' else it }
        .filter { it.code >= 0x20 && it.code != 0x7f }
        .joinToString("")
        .trim()
        .take(512)

data class BrowserSettings(
    var homepage: String = UrlHelper.START_URL,
    var searchEngine: String = "duckduckgo",
    var restoreSession: Boolean = true,
    var blockPopups: Boolean = true,
    var enableExtensions: Boolean = true,
    var enableContentBlocker: Boolean = true,
    var enableAutofill: Boolean = true,
    var customUserAgent: String = "",
    var autofillLabel: String = "",
    var autofillFullName: String = "",
    var autofillEmail: String = "",
    var autofillPhone: String = "",
    var autofillOrganization: String = "",
    var autofillAddressLine: String = "",
    var autofillCity: String = "",
    var autofillPostalCode: String = "",
    var autofillCountry: String = "",
    val shortcuts: MutableMap<String, String> = mutableMapOf()
) {
    fun shortcutFor(action: String): String = shortcuts[action] ?: UrlHelper.defaultShortcuts[action] ?: ""
}

data class HistoryEntry(
    var id: Long,
    var url: String,
    var title: String,
    var visitedAt: Long,
    var visitCount: Int
)

data class BookmarkFolder(
    var id: String,
    var title: String,
    var parentId: String,
    var position: Int
)

data class BookmarkItem(
    var id: String,
    var folderId: String,
    var title: String,
    var url: String,
    var addedAt: Long,
    var position: Int
)

data class ReadingItem(
    var id: String,
    var url: String,
    var title: String,
    var excerpt: String,
    var addedAt: Long,
    var read: Boolean
)

data class DownloadEntry(
    var id: Long,
    var url: String,
    var filename: String,
    var path: String,
    var mime: String,
    var totalBytes: Long,
    var receivedBytes: Long,
    var status: String,
    var error: String,
    var startedAt: Long
) {
    val progressPercent: Int
        get() = if (totalBytes > 0) ((receivedBytes * 100) / totalBytes).toInt().coerceIn(0, 100) else if (status == "completed") 100 else 0
}

data class SavedSession(val tabs: List<Pair<String, String>>, val activeIndex: Int)

/**
 * Persistent browser state stored as JSON files in the app's private files directory.
 * Mirrors the on-disk shapes of the shared C++ core where practical (bookmarks, history, downloads).
 */
class BrowserRepository(context: Context) {
    private val dir: File = context.filesDir
    val settings = BrowserSettings()
    val history = mutableListOf<HistoryEntry>()
    val folders = mutableListOf<BookmarkFolder>()
    val bookmarks = mutableListOf<BookmarkItem>()
    val readingList = mutableListOf<ReadingItem>()
    val downloads = mutableListOf<DownloadEntry>()

    private var nextHistoryId = 1L
    private var nextBookmarkId = 1L
    private var nextFolderId = 1L
    private var nextReadingId = 1L
    private var nextDownloadId = 1L

    init {
        loadSettings()
        loadHistory()
        loadBookmarks()
        loadDownloads()
    }

    // ---------------------------------------------------------------------------------------
    // Settings
    // ---------------------------------------------------------------------------------------
    private fun loadSettings() {
        val file = File(dir, "settings.json")
        if (!file.exists()) {
            UrlHelper.defaultShortcuts.forEach { (k, v) -> settings.shortcuts[k] = v }
            return
        }
        try {
            val o = JSONObject(file.readText())
            settings.homepage = o.optString("homepage", UrlHelper.START_URL).ifEmpty { UrlHelper.START_URL }
            settings.searchEngine = o.optString("searchEngine", "duckduckgo")
            settings.restoreSession = o.optBoolean("restoreSession", true)
            settings.blockPopups = o.optBoolean("blockPopups", true)
            settings.enableExtensions = o.optBoolean("enableExtensions", true)
            settings.enableContentBlocker = o.optBoolean("enableContentBlocker", true)
            settings.enableAutofill = o.optBoolean("enableAutofill", true)
            settings.customUserAgent = sanitizeUserAgent(o.optString("customUserAgent", ""))
            settings.autofillLabel = o.optString("autofillLabel", "")
            settings.autofillFullName = o.optString("autofillFullName", "")
            settings.autofillEmail = o.optString("autofillEmail", "")
            settings.autofillPhone = o.optString("autofillPhone", "")
            settings.autofillOrganization = o.optString("autofillOrganization", "")
            settings.autofillAddressLine = o.optString("autofillAddressLine", "")
            settings.autofillCity = o.optString("autofillCity", "")
            settings.autofillPostalCode = o.optString("autofillPostalCode", "")
            settings.autofillCountry = o.optString("autofillCountry", "")
            settings.shortcuts.clear()
            UrlHelper.defaultShortcuts.forEach { (k, v) -> settings.shortcuts[k] = v }
            val sc = o.optJSONObject("shortcuts")
            if (sc != null) {
                for (key in sc.keys()) {
                    val v = sc.optString(key, "")
                    if (v.isNotEmpty()) settings.shortcuts[key] = v
                }
            }
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun saveSettings() {
        try {
            val o = JSONObject()
            o.put("homepage", settings.homepage)
            o.put("searchEngine", settings.searchEngine)
            o.put("restoreSession", settings.restoreSession)
            o.put("blockPopups", settings.blockPopups)
            o.put("enableExtensions", settings.enableExtensions)
            o.put("enableContentBlocker", settings.enableContentBlocker)
            o.put("enableAutofill", settings.enableAutofill)
            o.put("customUserAgent", settings.customUserAgent)
            o.put("autofillLabel", settings.autofillLabel)
            o.put("autofillFullName", settings.autofillFullName)
            o.put("autofillEmail", settings.autofillEmail)
            o.put("autofillPhone", settings.autofillPhone)
            o.put("autofillOrganization", settings.autofillOrganization)
            o.put("autofillAddressLine", settings.autofillAddressLine)
            o.put("autofillCity", settings.autofillCity)
            o.put("autofillPostalCode", settings.autofillPostalCode)
            o.put("autofillCountry", settings.autofillCountry)
            val sc = JSONObject()
            settings.shortcuts.forEach { (k, v) -> sc.put(k, v) }
            o.put("shortcuts", sc)
            File(dir, "settings.json").writeText(o.toString())
        } catch (_: Exception) {
        }
    }

    fun autofillProfileJson(): JSONObject {
        val p = JSONObject()
        p.put("label", settings.autofillLabel.ifEmpty { "AutoFill" })
        p.put("fullName", settings.autofillFullName)
        p.put("email", settings.autofillEmail)
        p.put("phone", settings.autofillPhone)
        p.put("organization", settings.autofillOrganization)
        p.put("addressLine", settings.autofillAddressLine)
        p.put("city", settings.autofillCity)
        p.put("postalCode", settings.autofillPostalCode)
        p.put("country", settings.autofillCountry)
        return p
    }

    fun hasAutofillProfile(): Boolean =
        settings.autofillFullName.isNotBlank() || settings.autofillEmail.isNotBlank() || settings.autofillPhone.isNotBlank() ||
            settings.autofillAddressLine.isNotBlank()

    // ---------------------------------------------------------------------------------------
    // History
    // ---------------------------------------------------------------------------------------
    private fun loadHistory() {
        val file = File(dir, "history.json")
        if (!file.exists()) return
        try {
            val o = JSONObject(file.readText())
            nextHistoryId = o.optLong("nextId", 1L)
            val arr = o.optJSONArray("entries") ?: JSONArray()
            for (i in 0 until arr.length()) {
                val e = arr.optJSONObject(i) ?: continue
                history.add(
                    HistoryEntry(
                        e.optLong("id", nextHistoryId++),
                        e.optString("url", ""),
                        e.optString("title", ""),
                        e.optLong("visitedAt", 0L),
                        e.optInt("visitCount", 1)
                    )
                )
            }
            history.sortByDescending { it.visitedAt }
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun saveHistory() {
        try {
            val o = JSONObject()
            o.put("nextId", nextHistoryId)
            val arr = JSONArray()
            for (e in history.take(2000)) {
                arr.put(JSONObject().apply {
                    put("id", e.id)
                    put("url", e.url)
                    put("title", e.title)
                    put("visitedAt", e.visitedAt)
                    put("visitCount", e.visitCount)
                })
            }
            o.put("entries", arr)
            File(dir, "history.json").writeText(o.toString())
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun addHistory(url: String, title: String) {
        if (!UrlHelper.isWebUrl(url)) return
        val existing = history.firstOrNull { it.url == url }
        if (existing != null) {
            existing.visitedAt = System.currentTimeMillis()
            existing.visitCount += 1
            if (title.isNotBlank() && title != url) existing.title = title
            history.remove(existing)
            history.add(0, existing)
        } else {
            history.add(0, HistoryEntry(nextHistoryId++, url, title.ifBlank { url }, System.currentTimeMillis(), 1))
        }
        while (history.size > 2000) history.removeAt(history.size - 1)
        saveHistory()
    }

    @Synchronized
    fun searchHistory(query: String): List<HistoryEntry> {
        val q = query.trim().lowercase()
        if (q.isEmpty()) return history.toList()
        return history.filter { it.url.lowercase().contains(q) || it.title.lowercase().contains(q) }
    }

    @Synchronized
    fun deleteHistory(id: Long) {
        history.removeAll { it.id == id }
        saveHistory()
    }

    @Synchronized
    fun clearHistory() {
        history.clear()
        saveHistory()
    }

    /** Most visited web sites for the Top Sites grid. */
    @Synchronized
    fun topSites(limit: Int): List<HistoryEntry> =
        history.filter { UrlHelper.isWebUrl(it.url) }.sortedByDescending { it.visitCount * 1000L + it.visitedAt / 1000000L }.take(limit)

    // ---------------------------------------------------------------------------------------
    // Bookmarks, folders, reading list
    // ---------------------------------------------------------------------------------------
    private fun loadBookmarks() {
        val file = File(dir, "bookmarks.json")
        if (!file.exists()) {
            folders.add(BookmarkFolder("bar", "Bookmarks Bar", "", 0))
            folders.add(BookmarkFolder("f1", "Reading", "bar", 0))
            nextFolderId = 2
            nextBookmarkId = 1
            nextReadingId = 1
            saveBookmarks()
            return
        }
        try {
            val o = JSONObject(file.readText())
            nextBookmarkId = o.optLong("nextId", 1L)
            val fa = o.optJSONArray("folders") ?: JSONArray()
            for (i in 0 until fa.length()) {
                val f = fa.optJSONObject(i) ?: continue
                folders.add(BookmarkFolder(f.optString("id"), f.optString("title"), f.optString("parentId", ""), f.optInt("position", 0)))
            }
            val ba = o.optJSONArray("bookmarks") ?: JSONArray()
            for (i in 0 until ba.length()) {
                val b = ba.optJSONObject(i) ?: continue
                bookmarks.add(
                    BookmarkItem(
                        b.optString("id"), b.optString("folderId", "bar"), b.optString("title"), b.optString("url"),
                        b.optLong("addedAt", 0L), b.optInt("position", 0)
                    )
                )
            }
            val ra = o.optJSONArray("readingList") ?: JSONArray()
            for (i in 0 until ra.length()) {
                val r = ra.optJSONObject(i) ?: continue
                readingList.add(
                    ReadingItem(
                        r.optString("id"), r.optString("url"), r.optString("title"), r.optString("excerpt", ""),
                        r.optLong("addedAt", 0L), r.optBoolean("read", false)
                    )
                )
            }
            if (folders.none { it.id == "bar" }) folders.add(0, BookmarkFolder("bar", "Bookmarks Bar", "", 0))
            nextFolderId = maxOf(nextFolderId, folders.mapNotNull { it.id.removePrefix("f").toLongOrNull() }.maxOrNull()?.plus(1) ?: 1L)
            nextBookmarkId = maxOf(nextBookmarkId, bookmarks.mapNotNull { it.id.removePrefix("b").toLongOrNull() }.maxOrNull()?.plus(1) ?: 1L)
            nextReadingId = maxOf(nextReadingId, readingList.mapNotNull { it.id.removePrefix("r").toLongOrNull() }.maxOrNull()?.plus(1) ?: 1L)
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun saveBookmarks() {
        try {
            val o = JSONObject()
            o.put("nextId", nextBookmarkId)
            o.put("nextFolderId", nextFolderId)
            o.put("nextBookmarkId", nextBookmarkId)
            o.put("nextReadingId", nextReadingId)
            val fa = JSONArray()
            for (f in folders) {
                fa.put(JSONObject().apply {
                    put("id", f.id)
                    put("title", f.title)
                    put("parentId", f.parentId)
                    put("position", f.position)
                })
            }
            val ba = JSONArray()
            for (b in bookmarks) {
                ba.put(JSONObject().apply {
                    put("id", b.id)
                    put("folderId", b.folderId)
                    put("title", b.title)
                    put("url", b.url)
                    put("addedAt", b.addedAt)
                    put("position", b.position)
                })
            }
            val ra = JSONArray()
            for (r in readingList) {
                ra.put(JSONObject().apply {
                    put("id", r.id)
                    put("url", r.url)
                    put("title", r.title)
                    put("excerpt", r.excerpt)
                    put("addedAt", r.addedAt)
                    put("read", r.read)
                })
            }
            o.put("folders", fa)
            o.put("bookmarks", ba)
            o.put("readingList", ra)
            File(dir, "bookmarks.json").writeText(o.toString())
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun addBookmark(url: String, title: String, folderId: String = "bar"): BookmarkItem? {
        if (!UrlHelper.isWebUrl(url)) return null
        val existing = bookmarks.firstOrNull { it.url == url }
        if (existing != null) return existing
        val pos = (bookmarks.filter { it.folderId == folderId }.maxOfOrNull { it.position } ?: -1) + 1
        val item = BookmarkItem("b" + nextBookmarkId++, folderId, title.ifBlank { UrlHelper.titleFromUrl(url) }, url, System.currentTimeMillis(), pos)
        bookmarks.add(item)
        saveBookmarks()
        return item
    }

    @Synchronized
    fun removeBookmark(id: String) {
        bookmarks.removeAll { it.id == id }
        saveBookmarks()
    }

    @Synchronized
    fun bookmarksInFolder(folderId: String): List<BookmarkItem> =
        bookmarks.filter { it.folderId == folderId }.sortedBy { it.position }

    @Synchronized
    fun addFolder(title: String, parentId: String = "bar"): BookmarkFolder {
        val pos = (folders.filter { it.parentId == parentId }.maxOfOrNull { it.position } ?: -1) + 1
        val folder = BookmarkFolder("f" + nextFolderId++, title.ifBlank { "Folder" }, parentId, pos)
        folders.add(folder)
        saveBookmarks()
        return folder
    }

    /** Folders below the bookmarks bar, depth-first, with a depth for indentation. */
    @Synchronized
    fun childFolders(parentId: String, depth: Int = 0): List<Pair<BookmarkFolder, Int>> {
        val out = mutableListOf<Pair<BookmarkFolder, Int>>()
        for (f in folders.filter { it.parentId == parentId }.sortedBy { it.position }) {
            out.add(f to depth)
            out.addAll(childFolders(f.id, depth + 1))
        }
        return out
    }

    @Synchronized
    fun addReadingItem(url: String, title: String, excerpt: String = ""): ReadingItem? {
        if (!UrlHelper.isWebUrl(url)) return null
        val existing = readingList.firstOrNull { it.url == url }
        if (existing != null) {
            existing.addedAt = System.currentTimeMillis()
            existing.read = false
            saveBookmarks()
            return existing
        }
        val item = ReadingItem("r" + nextReadingId++, url, title.ifBlank { UrlHelper.titleFromUrl(url) }, excerpt, System.currentTimeMillis(), false)
        readingList.add(0, item)
        saveBookmarks()
        return item
    }

    @Synchronized
    fun removeReadingItem(id: String) {
        readingList.removeAll { it.id == id }
        saveBookmarks()
    }

    @Synchronized
    fun setReadingRead(id: String, read: Boolean) {
        readingList.firstOrNull { it.id == id }?.read = read
        saveBookmarks()
    }

    // ---------------------------------------------------------------------------------------
    // Downloads
    // ---------------------------------------------------------------------------------------
    private fun loadDownloads() {
        val file = File(dir, "downloads.json")
        if (!file.exists()) return
        try {
            val o = JSONObject(file.readText())
            nextDownloadId = o.optLong("nextId", 1L)
            val arr = o.optJSONArray("entries") ?: JSONArray()
            for (i in 0 until arr.length()) {
                val d = arr.optJSONObject(i) ?: continue
                downloads.add(
                    DownloadEntry(
                        d.optLong("id", nextDownloadId++), d.optString("url"), d.optString("filename"), d.optString("path"),
                        d.optString("mime"), d.optLong("totalBytes", -1L), d.optLong("receivedBytes", 0L), d.optString("status", "completed"),
                        d.optString("error", ""), d.optLong("startedAt", 0L)
                    )
                )
            }
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun saveDownloads() {
        try {
            val o = JSONObject()
            o.put("nextId", nextDownloadId)
            val arr = JSONArray()
            for (d in downloads) {
                arr.put(JSONObject().apply {
                    put("id", d.id)
                    put("url", d.url)
                    put("filename", d.filename)
                    put("path", d.path)
                    put("mime", d.mime)
                    put("totalBytes", d.totalBytes)
                    put("receivedBytes", d.receivedBytes)
                    put("status", d.status)
                    put("error", d.error)
                    put("startedAt", d.startedAt)
                })
            }
            o.put("entries", arr)
            File(dir, "downloads.json").writeText(o.toString())
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun addDownload(url: String, filename: String, path: String, mime: String, totalBytes: Long): DownloadEntry {
        val entry = DownloadEntry(nextDownloadId++, url, filename, path, mime, totalBytes, 0L, "downloading", "", System.currentTimeMillis())
        downloads.add(0, entry)
        saveDownloads()
        return entry
    }

    @Synchronized
    fun findDownload(id: Long): DownloadEntry? = downloads.firstOrNull { it.id == id }

    @Synchronized
    fun updateDownload(id: Long, received: Long, total: Long) {
        val d = findDownload(id) ?: return
        d.receivedBytes = received
        if (total > 0) d.totalBytes = total
        // Progress ticks are persisted with the final state to keep disk writes low.
    }

    @Synchronized
    fun finishDownload(id: Long, ok: Boolean, error: String = "", path: String = "") {
        val d = findDownload(id) ?: return
        if (path.isNotEmpty()) d.path = path
        d.status = if (ok) "completed" else "failed"
        d.error = error
        if (ok) d.receivedBytes = if (d.totalBytes > 0) d.totalBytes else d.receivedBytes
        saveDownloads()
    }

    @Synchronized
    fun clearDownloads() {
        downloads.removeAll { it.status != "downloading" }
        saveDownloads()
    }

    // ---------------------------------------------------------------------------------------
    // Session
    // ---------------------------------------------------------------------------------------
    @Synchronized
    fun saveSession(tabs: List<Pair<String, String>>, activeIndex: Int) {
        try {
            val o = JSONObject()
            o.put("activeIndex", activeIndex)
            val arr = JSONArray()
            for ((url, title) in tabs) {
                arr.put(JSONObject().apply {
                    put("url", url)
                    put("title", title)
                })
            }
            o.put("tabs", arr)
            File(dir, "session.json").writeText(o.toString())
        } catch (_: Exception) {
        }
    }

    fun loadSession(): SavedSession? {
        val file = File(dir, "session.json")
        if (!file.exists()) return null
        try {
            val o = JSONObject(file.readText())
            val arr = o.optJSONArray("tabs") ?: return null
            val list = mutableListOf<Pair<String, String>>()
            for (i in 0 until arr.length()) {
                val t = arr.optJSONObject(i) ?: continue
                val url = t.optString("url", "")
                if (url.isNotEmpty()) list.add(url to t.optString("title", ""))
            }
            if (list.isEmpty()) return null
            return SavedSession(list, o.optInt("activeIndex", 0).coerceIn(0, list.size - 1))
        } catch (_: Exception) {
            return null
        }
    }
}
