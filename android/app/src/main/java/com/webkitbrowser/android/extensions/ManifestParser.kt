package com.webkitbrowser.android.extensions

import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

data class ContentScriptRule(
    val matches: List<String>,
    val excludeMatches: List<String>,
    val js: List<String>,
    val css: List<String>,
    val runAt: String
)

/**
 * Parsed Manifest V2 extension. Field names and rules mirror core/include/browser/extensions.hpp
 * and core/src/extensions.cpp so the same unpacked extensions work on Android and on desktop.
 */
data class ExtensionManifest(
    val valid: Boolean,
    val error: String,
    val id: String,
    val directory: String,
    val manifestVersion: Int,
    val name: String,
    val version: String,
    val description: String,
    val defaultLocale: String,
    val defaultTitle: String,
    val popup: String,
    val optionsPage: String,
    val icons: Map<String, String>,
    val permissions: List<String>,
    val backgroundScripts: List<String>,
    val backgroundPage: String,
    val contentScripts: List<ContentScriptRule>,
    val raw: JSONObject,
    val messages: JSONObject
) {
    fun hasPermission(permission: String): Boolean = permissions.contains(permission)

    fun hasBackground(): Boolean = backgroundPage.isNotEmpty() || backgroundScripts.isNotEmpty()

    /** Best icon path ("48" preferred), or "" when none is declared. */
    fun iconPath(): String =
        icons["48"] ?: icons["128"] ?: icons["16"] ?: icons.values.firstOrNull() ?: ""
}

object ManifestParser {
    /** Chrome-compatible relative path guard. Leading "/" means the extension root; traversal,
     *  schemes, drive letters and control characters are rejected. */
    fun safeRelativePath(path: String): String {
        var p = path.trim().replace('\\', '/')
        if (p.isEmpty() || p.any { it.code < 0x20 || it.code == 0x7f }) return ""
        p = p.trimStart('/')
        if (p.isEmpty()) return ""
        val parts = mutableListOf<String>()
        for (part in p.split('/')) {
            if (part.isEmpty() || part == ".") continue
            if (part == ".." || part.contains(':')) return ""
            parts.add(part)
        }
        return parts.joinToString("/")
    }

    fun fnv1aHex(value: String): String {
        var hash: ULong = 1469598103934665603uL
        for (b in value.toByteArray(Charsets.UTF_8)) {
            hash = hash xor b.toULong()
            hash *= 1099511628211uL
        }
        return java.lang.Long.toHexString(hash.toLong()).padStart(16, '0')
    }

    /** Extension id: "wb" + 14 hex digits of the FNV-1a 64 hash of the lower-cased directory name. */
    fun extensionIdForDirectory(name: String): String {
        return "wb" + fnv1aHex(name.lowercase(Locale.US)).substring(0, 14)
    }

    /** Replaces __MSG_key__ placeholders with the message from _locales. */
    fun localize(input: String, messages: JSONObject, depth: Int = 0): String {
        if (depth > 4 || !input.contains("__MSG_")) return input
        var out = input
        var pos = 0
        while (true) {
            val start = out.indexOf("__MSG_", pos)
            if (start < 0) break
            val end = out.indexOf("__", start + 6)
            if (end < 0) break
            val key = out.substring(start + 6, end)
            val message = messageFor(messages, key)
            out = out.substring(0, start) + message + out.substring(end + 2)
            pos = start + message.length
        }
        return localize(out, messages, depth + 1)
    }

    private fun messageFor(messages: JSONObject, key: String): String {
        var entry = messages.optJSONObject(key)
        if (entry == null) {
            for (k in messages.keys()) {
                if (k.equals(key, ignoreCase = true)) {
                    entry = messages.optJSONObject(k)
                    break
                }
            }
        }
        return entry?.let { str(it, "message") } ?: ""
    }

    private fun str(o: JSONObject, key: String, def: String = ""): String =
        if (o.has(key) && !o.isNull(key)) o.optString(key, def) else def

    private fun stringList(arr: JSONArray?): List<String> {
        if (arr == null) return emptyList()
        val out = mutableListOf<String>()
        for (i in 0 until arr.length()) {
            if (arr.isNull(i)) continue
            val s = arr.optString(i, "")
            if (s.isNotEmpty()) out.add(s)
        }
        return out
    }

    private fun bestIconFrom(value: Any?): String {
        return when (value) {
            is String -> safeRelativePath(value)
            is JSONObject -> {
                var best = ""
                for (key in value.keys()) {
                    val rel = safeRelativePath(value.optString(key, ""))
                    if (rel.isNotEmpty() && (best.isEmpty() || key == "48" || (key.toIntOrNull() ?: 0) > (best.length))) best = rel
                }
                best
            }
            else -> ""
        }
    }

    fun parse(manifestText: String, directory: String, id: String): ExtensionManifest {
        fun fail(message: String) = ExtensionManifest(
            false, message, id, directory, 0, "", "", "", "", "", "", "", emptyMap(), emptyList(),
            emptyList(), "", emptyList(), JSONObject(), JSONObject()
        )
        val root = try {
            JSONObject(manifestText)
        } catch (e: Exception) {
            return fail("manifest.json is not valid JSON")
        }
        val version = root.optInt("manifest_version", 0)
        if (version == 0) return fail("manifest.json is missing manifest_version")
        if (version != 2) return fail("Unsupported manifest_version $version (Manifest V2 is required)")

        val defaultLocale = str(root, "default_locale")
        var messages = JSONObject()
        if (defaultLocale.isNotEmpty()) {
            // The caller-provided directory is the extension root; messages are passed in by ExtensionStore.
        }
        return parseWithMessages(root, directory, id, defaultLocale, messages)
    }

    /** Full parse with _locales messages merged in (called by ExtensionStore). */
    fun parseWithMessages(root: JSONObject, directory: String, id: String, defaultLocale: String, messages: JSONObject): ExtensionManifest {
        fun fail(message: String) = ExtensionManifest(
            false, message, id, directory, 0, "", "", "", "", "", "", "", emptyMap(), emptyList(),
            emptyList(), "", emptyList(), root, messages
        )
        val versionNumber = root.optInt("manifest_version", 0)
        if (versionNumber != 2) return fail("Unsupported manifest_version $versionNumber")

        val name = localize(str(root, "name"), messages).ifEmpty { directory.substringAfterLast('/') }
        val description = localize(str(root, "description"), messages)
        val version = str(root, "version")

        val icons = linkedMapOf<String, String>()
        root.optJSONObject("icons")?.let { ic ->
            for (key in ic.keys()) {
                val rel = safeRelativePath(ic.optString(key, ""))
                if (rel.isNotEmpty()) icons[key] = rel
            }
        }

        val permissions = mutableListOf<String>()
        permissions.addAll(stringList(root.optJSONArray("permissions")))
        permissions.addAll(stringList(root.optJSONArray("optional_permissions")))
        for (h in stringList(root.optJSONArray("host_permissions"))) if (!permissions.contains(h)) permissions.add(h)

        val backgroundScripts = mutableListOf<String>()
        var backgroundPage = ""
        root.optJSONObject("background")?.let { bg ->
            backgroundPage = safeRelativePath(str(bg, "page"))
            for (s in stringList(bg.optJSONArray("scripts"))) {
                val rel = safeRelativePath(s)
                if (rel.isNotEmpty()) backgroundScripts.add(rel)
            }
        }

        var defaultTitle = ""
        var popup = ""
        val action = root.optJSONObject("browser_action") ?: root.optJSONObject("page_action") ?: root.optJSONObject("action")
        if (action != null) {
            defaultTitle = localize(str(action, "default_title"), messages)
            popup = safeRelativePath(str(action, "default_popup"))
            val icon = bestIconFrom(action.opt("default_icon"))
            if (icon.isNotEmpty()) icons["action"] = icon
        }
        var optionsPage = safeRelativePath(str(root, "options_page"))
        if (optionsPage.isEmpty()) {
            root.optJSONObject("options_ui")?.let { optionsPage = safeRelativePath(str(it, "page")) }
        }

        val contentScripts = mutableListOf<ContentScriptRule>()
        root.optJSONArray("content_scripts")?.let { arr ->
            for (i in 0 until arr.length()) {
                val node = arr.optJSONObject(i) ?: continue
                val matches = stringList(node.optJSONArray("matches")).filter { isValidMatchPattern(it) }
                val excludeMatches = stringList(node.optJSONArray("exclude_matches")).filter { isValidMatchPattern(it) }
                val js = mutableListOf<String>()
                for (f in stringList(node.optJSONArray("js"))) {
                    val rel = safeRelativePath(f)
                    if (rel.isNotEmpty()) js.add(rel)
                }
                val css = mutableListOf<String>()
                for (f in stringList(node.optJSONArray("css"))) {
                    val rel = safeRelativePath(f)
                    if (rel.isNotEmpty()) css.add(rel)
                }
                var runAt = str(node, "run_at", "document_idle")
                if (runAt != "document_start" && runAt != "document_end" && runAt != "document_idle") runAt = "document_idle"
                if (matches.isEmpty()) continue
                contentScripts.add(ContentScriptRule(matches, excludeMatches, js, css, runAt))
            }
        }

        return ExtensionManifest(
            true, "", id, directory, versionNumber, name, version, description, defaultLocale, defaultTitle,
            popup, optionsPage, icons, permissions, backgroundScripts, backgroundPage, contentScripts, root, messages
        )
    }

    // ---------------------------------------------------------------------------------------
    // Match patterns: "<all_urls>", "*://*.example.com/*", "https://example.com/path*"
    // ---------------------------------------------------------------------------------------
    private fun validate(pattern: String): Pair<String, String>? {
        // Returns scheme and rest ("host/path") or null when invalid.
        if (pattern == "<all_urls>") return "*" to "*/*"
        val sep = pattern.indexOf("://")
        if (sep <= 0) return null
        val scheme = pattern.substring(0, sep).lowercase(Locale.US)
        if (scheme != "*" && scheme != "http" && scheme != "https" && scheme != "file" && scheme != "ftp") return null
        val rest = pattern.substring(sep + 3)
        if (!rest.contains('/')) return null
        return scheme to rest
    }

    fun isValidMatchPattern(pattern: String): Boolean = validate(pattern) != null

    private fun globToRegex(glob: String): Regex {
        val sb = StringBuilder("^")
        for (c in glob) {
            when (c) {
                '*' -> sb.append(".*")
                '?' -> sb.append(".")
                else -> sb.append(Regex.escape(c.toString()))
            }
        }
        sb.append('$')
        return Regex(sb.toString())
    }

    fun matchPattern(pattern: String, url: String): Boolean {
        val v = validate(pattern) ?: return false
        val schemePattern = v.first
        val rest = v.second
        val urlSchemeEnd = url.indexOf("://")
        val urlScheme = if (urlSchemeEnd > 0) url.substring(0, urlSchemeEnd).lowercase(Locale.US) else url.substringBefore(':').lowercase(Locale.US)
        if (schemePattern == "*") {
            if (urlScheme != "http" && urlScheme != "https" && urlScheme != "file" && urlScheme != "ftp") return false
        } else if (schemePattern != urlScheme) {
            return false
        }
        val afterScheme = if (urlSchemeEnd > 0) url.substring(urlSchemeEnd + 3) else url
        if (rest == "*/*") return true
        val slash = rest.indexOf('/')
        val hostPattern = rest.substring(0, slash).lowercase(Locale.US)
        val pathPattern = rest.substring(slash)
        val urlSlash = afterScheme.indexOf('/')
        val urlHost = (if (urlSlash >= 0) afterScheme.substring(0, urlSlash) else afterScheme).lowercase(Locale.US).substringBefore(':')
        val urlPath = if (urlSlash >= 0) afterScheme.substring(urlSlash) else "/"
        val hostOk = when {
            hostPattern == "*" -> true
            hostPattern.startsWith("*.") -> {
                val domain = hostPattern.substring(2)
                urlHost == domain || urlHost.endsWith(".$domain")
            }
            else -> urlHost == hostPattern
        }
        if (!hostOk) return false
        return globToRegex(pathPattern).matches(urlPath)
    }

    fun matchesAnyPattern(patterns: List<String>, url: String): Boolean = patterns.any { matchPattern(it, url) }

    fun excludedByPatterns(patterns: List<String>, url: String): Boolean = matchesAnyPattern(patterns, url)
}
