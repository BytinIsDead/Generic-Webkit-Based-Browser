package com.webkitbrowser.android

import android.view.KeyEvent
import java.net.URI
import java.util.Locale

/**
 * URL handling and keyboard-shortcut helpers.
 *
 * The smart search field rules mirror core/src/url.cpp:
 *  - input with a scheme is a URL (except single-letter "schemes" such as "a:"),
 *  - input with whitespace is a search,
 *  - localhost, IPv4/IPv6 addresses and host:port are URLs (http for local hosts, https otherwise),
 *  - a dotted host name without spaces is a URL,
 *  - everything else is a search for the configured search engine.
 */
object UrlHelper {
    const val START_URL = "about:start"

    const val UA =
        "Mozilla/5.0 (Linux; Android 14; Mobile) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.4 Mobile/15E148 Safari/604.1"

    fun isStartUrl(url: String?): Boolean = url == null || url.isEmpty() || url == START_URL || url == "about:start/"

    fun isWebUrl(url: String?): Boolean {
        if (url == null) return false
        return url.startsWith("http://", true) || url.startsWith("https://", true)
    }

    fun schemeOf(url: String): String {
        val i = url.indexOf("://")
        if (i <= 0) {
            val c = url.indexOf(':')
            if (c <= 0) return ""
            return url.substring(0, c).lowercase(Locale.US)
        }
        return url.substring(0, i).lowercase(Locale.US)
    }

    fun hostOf(url: String): String {
        var s = url.trim()
        val i = s.indexOf("://")
        if (i >= 0) s = s.substring(i + 3)
        if (s.startsWith("//")) s = s.substring(2)
        val end = s.indexOfFirst { it == '/' || it == '?' || it == '#' }
        if (end >= 0) s = s.substring(0, end)
        val at = s.lastIndexOf('@')
        if (at >= 0) s = s.substring(at + 1)
        if (s.startsWith("[")) {
            val close = s.indexOf(']')
            if (close > 0) return s.substring(0, close + 1)
        }
        val colon = s.lastIndexOf(':')
        if (colon > 0) s = s.substring(0, colon)
        return s.lowercase(Locale.US)
    }

    fun isHttps(url: String): Boolean = url.startsWith("https://", true)

    fun displayUrl(url: String): String {
        if (url.isEmpty()) return ""
        if (isStartUrl(url)) return ""
        if (!isWebUrl(url)) return url
        val host = hostOf(url)
        var rest = ""
        val i = url.indexOf("://")
        if (i >= 0) {
            val after = url.substring(i + 3)
            val slash = after.indexOf('/')
            rest = if (slash >= 0) after.substring(slash) else ""
            if (rest == "/") rest = ""
        }
        return host + rest
    }

    fun titleFromUrl(url: String): String {
        val host = hostOf(url)
        if (host.isNotEmpty()) return host
        return if (isStartUrl(url)) "Start Page" else url
    }

    fun searchUrl(query: String, engine: String): String {
        val q = java.net.URLEncoder.encode(query, "UTF-8").replace("+", "%20")
        return if (engine == "google") {
            "https://www.google.com/search?q=$q"
        } else {
            "https://duckduckgo.com/?q=$q&ia=web"
        }
    }

    /** Returns the URL to load for the text typed in the smart search field, or null for empty input. */
    fun smartInput(raw: String, searchEngine: String): String? {
        val input = raw.trim()
        if (input.isEmpty()) return null
        if (isStartUrl(input)) return START_URL
        // Explicit scheme (at least two characters, so "a: b" stays a search).
        val schemeMatch = Regex("^([a-zA-Z][a-zA-Z0-9+.\\-]+):").find(input)
        if (schemeMatch != null && !input.contains(' ')) {
            val scheme = schemeMatch.groupValues[1].lowercase(Locale.US)
            if (scheme == "http" || scheme == "https" || scheme == "file" || scheme == "about" ||
                scheme == "mailto" || scheme == "data" || scheme == "javascript" || scheme == "ftp"
            ) {
                return input
            }
        }
        if (input.any { it.isWhitespace() }) return searchUrl(input, searchEngine)
        val host = hostOf(if (input.contains("://")) input else "http://$input")
        val local = host == "localhost" || host == "127.0.0.1" || host == "::1" || host == "[::1]" || host.endsWith(".local")
        val looksLikeHost = local || Regex("^\\d{1,3}(\\.\\d{1,3}){3}$").matches(host) ||
            Regex("^\\[[0-9a-fA-F:]+]$").matches(host) || host.contains('.')
        val hasPort = Regex("^[^/]+:\\d+(/|$)").containsMatchIn(input)
        if (looksLikeHost) {
            if (input.contains("://")) return input
            return if (local || hasPort || host.matches(Regex("^\\d{1,3}(\\.\\d{1,3}){3}$"))) "http://$input" else "https://$input"
        }
        return searchUrl(input, searchEngine)
    }

    fun sanitizeFilename(name: String): String {
        val cleaned = name.replace(Regex("[\\\\/:*?\"<>|\\x00-\\x1f]"), "_").trim().trim('.')
        return if (cleaned.isEmpty()) "download" else cleaned.take(120)
    }

    fun filenameFromUrl(url: String): String {
        try {
            val path = URI(url).path ?: ""
            val last = path.substringAfterLast('/')
            if (last.isNotEmpty()) return sanitizeFilename(java.net.URLDecoder.decode(last, "UTF-8"))
        } catch (_: Exception) {
        }
        return "download"
    }

    fun domainMatches(host: String, pattern: String): Boolean {
        // Chrome-style domain pattern: "example.com", "*.example.com", "*example.com".
        val h = host.lowercase(Locale.US)
        var p = pattern.lowercase(Locale.US)
        if (p.startsWith("*.")) p = p.substring(2)
        else if (p.startsWith("*")) p = p.substring(1)
        if (p.startsWith(".")) p = p.substring(1)
        return h == p || h.endsWith(".$p")
    }

    // ---------------------------------------------------------------------------------------
    // Keyboard shortcuts
    // ---------------------------------------------------------------------------------------

    /** Shortcut actions used by the remappable shortcut editor (same ids as core/src/shortcuts.cpp). */
    val shortcutActions: List<Pair<String, String>> = listOf(
        "newTab" to "New Tab",
        "newPrivateTab" to "New Private Tab",
        "closeTab" to "Close Tab",
        "reopenTab" to "Reopen Closed Tab",
        "nextTab" to "Show Next Tab",
        "previousTab" to "Show Previous Tab",
        "focusAddress" to "Open Smart Search Field",
        "reload" to "Reload Page",
        "hardReload" to "Reload Page From Origin",
        "stop" to "Stop Loading",
        "back" to "Back",
        "forward" to "Forward",
        "find" to "Find on Page",
        "findNext" to "Find Next",
        "findPrevious" to "Find Previous",
        "zoomIn" to "Zoom In",
        "zoomOut" to "Zoom Out",
        "zoomReset" to "Actual Size",
        "addBookmark" to "Add Bookmark",
        "addToReadingList" to "Add to Reading List",
        "showHistory" to "Show History",
        "showBookmarks" to "Show Bookmarks",
        "showReadingList" to "Show Reading List",
        "showDownloads" to "Show Downloads",
        "readerMode" to "Show Reader",
        "autofill" to "AutoFill",
        "preferences" to "Settings",
        "share" to "Share",
        "home" to "Home"
    )

    val defaultShortcuts: Map<String, String> = mapOf(
        "newTab" to "Primary+T",
        "newPrivateTab" to "Primary+Shift+N",
        "closeTab" to "Primary+W",
        "reopenTab" to "Primary+Shift+T",
        "nextTab" to "Primary+Tab",
        "previousTab" to "Primary+Shift+Tab",
        "focusAddress" to "Primary+L",
        "reload" to "Primary+R",
        "hardReload" to "Primary+Alt+R",
        "stop" to "Escape",
        "back" to "Primary+[,Alt+Left",
        "forward" to "Primary+],Alt+Right",
        "find" to "Primary+F",
        "findNext" to "Primary+G",
        "findPrevious" to "Primary+Shift+G",
        "zoomIn" to "Primary+=",
        "zoomOut" to "Primary+Minus",
        "zoomReset" to "Primary+0",
        "addBookmark" to "Primary+D",
        "addToReadingList" to "Primary+Shift+D",
        "showHistory" to "Primary+Y",
        "showBookmarks" to "Primary+Alt+B",
        "showReadingList" to "Primary+Alt+L",
        "showDownloads" to "Primary+Shift+J",
        "readerMode" to "Primary+Shift+R",
        "autofill" to "Primary+Shift+A",
        "preferences" to "Primary+,",
        "share" to "Primary+Shift+S",
        "home" to "Primary+Shift+H"
    )

    /** Key token for a hardware key event, or null when the key is not a shortcut key. */
    fun keyTokenFor(event: KeyEvent): String? {
        val k = event.keyCode
        if (k >= KeyEvent.KEYCODE_A && k <= KeyEvent.KEYCODE_Z) return ('A' + (k - KeyEvent.KEYCODE_A)).toString()
        if (k >= KeyEvent.KEYCODE_0 && k <= KeyEvent.KEYCODE_9) return ('0' + (k - KeyEvent.KEYCODE_0)).toString()
        if (k >= KeyEvent.KEYCODE_F1 && k <= KeyEvent.KEYCODE_F12) return "F" + (k - KeyEvent.KEYCODE_F1 + 1)
        return when (k) {
            KeyEvent.KEYCODE_ESCAPE -> "Escape"
            KeyEvent.KEYCODE_TAB -> "Tab"
            KeyEvent.KEYCODE_DPAD_LEFT -> "Left"
            KeyEvent.KEYCODE_DPAD_RIGHT -> "Right"
            KeyEvent.KEYCODE_DPAD_UP -> "Up"
            KeyEvent.KEYCODE_DPAD_DOWN -> "Down"
            KeyEvent.KEYCODE_SPACE -> "Space"
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> "Enter"
            KeyEvent.KEYCODE_DEL -> "Backspace"
            KeyEvent.KEYCODE_FORWARD_DEL -> "Delete"
            KeyEvent.KEYCODE_MOVE_HOME -> "Home"
            KeyEvent.KEYCODE_MOVE_END -> "End"
            KeyEvent.KEYCODE_PAGE_UP -> "PageUp"
            KeyEvent.KEYCODE_PAGE_DOWN -> "PageDown"
            KeyEvent.KEYCODE_EQUALS, KeyEvent.KEYCODE_NUMPAD_EQUALS -> "="
            KeyEvent.KEYCODE_MINUS, KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> "Minus"
            KeyEvent.KEYCODE_PLUS, KeyEvent.KEYCODE_NUMPAD_ADD -> "Plus"
            KeyEvent.KEYCODE_COMMA -> ","
            KeyEvent.KEYCODE_PERIOD -> "."
            KeyEvent.KEYCODE_SLASH -> "/"
            KeyEvent.KEYCODE_SEMICOLON -> ";"
            KeyEvent.KEYCODE_APOSTROPHE -> "'"
            KeyEvent.KEYCODE_GRAVE -> "`"
            KeyEvent.KEYCODE_BACKSLASH -> "\\"
            KeyEvent.KEYCODE_LEFT_BRACKET -> "["
            KeyEvent.KEYCODE_RIGHT_BRACKET -> "]"
            else -> null
        }
    }

    fun portableSpec(token: String, ctrl: Boolean, alt: Boolean, shift: Boolean, meta: Boolean): String {
        val parts = mutableListOf<String>()
        if (ctrl) parts.add("Primary")
        if (alt) parts.add("Alt")
        if (shift) parts.add("Shift")
        if (meta) parts.add("Meta")
        parts.add(token)
        return parts.joinToString("+")
    }

    data class Binding(val key: String, val mods: Set<String>, val valid: Boolean)

    fun parseSpec(spec: String): Binding {
        val parts = spec.split("+").map { it.trim() }.filter { it.isNotEmpty() }
        if (parts.isEmpty()) return Binding("", emptySet(), false)
        val mods = mutableSetOf<String>()
        for (i in 0 until parts.size - 1) {
            when (parts[i].lowercase(Locale.US)) {
                "primary", "ctrl", "control", "cmdorctrl", "commandorcontrol", "cmd", "command" -> mods.add("Primary")
                "alt", "option", "opt" -> mods.add("Alt")
                "shift" -> mods.add("Shift")
                "meta", "super", "win" -> mods.add("Meta")
                else -> return Binding("", emptySet(), false)
            }
        }
        var key = parts.last()
        if (key == "+") key = "Plus"
        if (key == "-") key = "Minus"
        return Binding(key, mods, key.isNotEmpty())
    }

    fun shortcutMatches(bindingSpec: String, eventSpec: String): Boolean {
        val event = parseSpec(eventSpec)
        if (!event.valid) return false
        for (piece in bindingSpec.split(",")) {
            val binding = parseSpec(piece)
            if (!binding.valid || binding.key != event.key) continue
            if (binding.mods == event.mods) return true
        }
        return false
    }

    fun formatShortcutForDisplay(spec: String): String {
        val b = parseSpec(spec.substringBefore(','))
        if (!b.valid) return spec
        val parts = mutableListOf<String>()
        if (b.mods.contains("Primary")) parts.add("Ctrl")
        if (b.mods.contains("Alt")) parts.add("Alt")
        if (b.mods.contains("Shift")) parts.add("Shift")
        if (b.mods.contains("Meta")) parts.add("Meta")
        val key = when (b.key) {
            "Escape" -> "Esc"
            "Plus" -> "+"
            "Minus" -> "-"
            "Left" -> "←"
            "Right" -> "→"
            "Up" -> "↑"
            "Down" -> "↓"
            "Enter" -> "↵"
            "Backspace" -> "⌫"
            "Delete" -> "⌦"
            "Tab" -> "Tab"
            "Space" -> "Space"
            else -> b.key
        }
        parts.add(key)
        return parts.joinToString("+")
    }
}
