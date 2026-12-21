package com.webkitbrowser.android.extensions

import android.util.Base64
import com.webkitbrowser.android.ContentBlocker
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

/**
 * HTML/JS generation for extension pages, content scripts and the chrome.* shim bootstrap.
 * Mirrors core/src/extension_pages.cpp; pages are fully inlined (CSS, JS and images) because
 * WPEView 0.3.3 has no custom URL scheme handler, and the generated HTML is loaded with loadHtml().
 */
object ExtensionPages {
    const val EXTENSION_SCHEME = "safari-ext"

    data class Injection(val extensionId: String, val contextId: String, val runAt: String, val js: String)

    data class SchemeReply(val found: Boolean, val mime: String, val body: String, val isHtml: Boolean)

    /**
     * Bridge polyfill for the "webkit" transport of resources/js/shim.js:
     * window.webkit.messageHandlers.safariExt.postMessage(envelope) is implemented on top of a
     * synchronous prompt() call that the native onJsPrompt handler intercepts. Responses and events
     * are delivered asynchronously through window.__safariExtDeliver, exactly like the desktop
     * WebKitGTK script message handler.
     */
    fun polyfillJs(): String = """
;(function () {
  if (window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.safariExt) return;
  window.webkit = window.webkit || {};
  window.webkit.messageHandlers = window.webkit.messageHandlers || {};
  window.webkit.messageHandlers.safariExt = {
    postMessage: function (message) {
      try {
        window.prompt("__safariExt__" + (typeof message === "string" ? message : JSON.stringify(message)));
      } catch (e) {
        console.error("[safari-ext] native bridge failed:", e);
      }
    }
  };
})();
""".trimIndent()

    fun contextIdForContent(tabId: Int, extensionId: String, runAt: String): String {
        val stage = when (runAt) {
            "document_start" -> "s"
            "document_end" -> "e"
            else -> "i"
        }
        return "cs-$tabId-$extensionId-$stage"
    }

    fun resolvedManifest(ext: ExtensionManifest): JSONObject {
        val raw = try {
            JSONObject(ext.raw.toString())
        } catch (_: Exception) {
            JSONObject()
        }
        raw.put("name", ext.name)
        if (ext.description.isNotEmpty()) raw.put("description", ext.description)
        return raw
    }

    fun bootstrapJs(ext: ExtensionManifest, contextId: String, contextType: String, tabId: Int, pageUrl: String, shimJs: String, polyfill: String): String {
        val boot = JSONObject()
        boot.put("extId", ext.id)
        boot.put("contextId", contextId)
        boot.put("contextType", contextType)
        boot.put("tabId", tabId)
        boot.put("url", pageUrl)
        boot.put("transport", "webkit")
        boot.put("manifest", resolvedManifest(ext))
        boot.put("messages", ext.messages)
        // Extension pages (popup/background) use the chrome.* globals directly, so expose the
        // booted namespace as window.chrome as well as window.__safariExtChrome.
        return polyfill + "\n" + shimJs + "\n;(function(){var api=window.__safariExtBoot(" + boot.toString() +
            ");window.__safariExtChrome=api;window.chrome=window.chrome||api;window.browser=window.browser||api;})();"
    }

    fun contentScriptInjections(store: ExtensionStore, pageUrl: String, tabId: Int, runAt: String, shimJs: String, polyfill: String): List<Injection> {
        val injections = mutableListOf<Injection>()
        if (!com.webkitbrowser.android.UrlHelper.isWebUrl(pageUrl)) return injections
        for (record in store.list()) {
            if (!record.enabled) continue
            val manifest = record.manifest
            var hasJs = false
            var hasCss = false
            val cssBundle = StringBuilder()
            val jsBundle = StringBuilder()
            for (cs in manifest.contentScripts) {
                if (cs.runAt != runAt) continue
                if (!ManifestParser.matchesAnyPattern(cs.matches, pageUrl)) continue
                if (cs.excludeMatches.isNotEmpty() && ManifestParser.excludedByPatterns(cs.excludeMatches, pageUrl)) continue
                for (cssFile in cs.css) {
                    val css = store.readText(record.dir, cssFile) ?: continue
                    hasCss = true
                    cssBundle.append("\n/* ").append(cssFile).append(" */\n").append(css).append("\n")
                }
                for (jsFile in cs.js) {
                    val code = store.readText(record.dir, jsFile) ?: continue
                    hasJs = true
                    jsBundle.append("\n/* ").append(jsFile).append(" */\n").append(code).append("\n;\n")
                }
            }
            if (!hasJs && !hasCss) continue
            val contextId = contextIdForContent(tabId, manifest.id, runAt)
            val boot = JSONObject()
            boot.put("extId", manifest.id)
            boot.put("contextId", contextId)
            boot.put("contextType", "content")
            boot.put("tabId", tabId)
            boot.put("url", pageUrl)
            boot.put("transport", "webkit")
            boot.put("manifest", resolvedManifest(manifest))
            boot.put("messages", manifest.messages)

            val js = StringBuilder()
            js.append("(function(){\n")
            js.append(polyfill).append("\n")
            js.append(shimJs).append("\n")
            js.append("var chrome = window.__safariExtBoot(").append(boot.toString()).append(");\n")
            js.append("var browser = chrome;\n")
            js.append("(function(){\n")
            if (hasCss) {
                js.append("(function(){var s=document.createElement('style');s.setAttribute('data-safari-ext',")
                    .append(ContentBlocker.jsString(manifest.id)).append(");s.textContent=")
                    .append(ContentBlocker.jsString(cssBundle.toString()))
                    .append(";(document.head||document.documentElement).appendChild(s);})();\n")
            }
            if (hasJs) {
                js.append("try {\n").append(jsBundle).append("\n} catch (e) { console.error('[safari-ext] content script error in ")
                    .append(manifest.id).append(":', e); }\n")
            }
            js.append("}).call(window);\n})();")
            injections.add(Injection(manifest.id, contextId, runAt, js.toString()))
        }
        return injections
    }

    fun backgroundPageHtml(ext: ExtensionManifest, bootstrap: String, store: ExtensionStore, record: ExtensionRecord): String {
        val html = StringBuilder()
        html.append("<!doctype html><html><head><meta charset=\"utf-8\"><title>")
            .append(ContentBlocker.jsString(ext.name).trim('"')).append(" (background)</title></head><body>")
        html.append("<script>").append(bootstrap.replace("</script", "<\\/script")).append("</script>")
        for (script in ext.backgroundScripts) {
            val code = store.readText(record.dir, script) ?: continue
            html.append("<script data-from=\"").append(escapeAttr(script)).append("\">")
                .append(code.replace("</script", "<\\/script")).append("</script>")
        }
        html.append("</body></html>")
        return html.toString()
    }

    /** Generates the page for a safari-ext:// URL, or a reply with found=false. */
    fun serveSchemeRequest(store: ExtensionStore, url: String, tabId: Int, shimJs: String, polyfill: String): SchemeReply {
        if (!url.startsWith("$EXTENSION_SCHEME://")) return SchemeReply(false, "", "", false)
        var rest = url.substring("$EXTENSION_SCHEME://".length)
        val cut = rest.indexOfFirst { it == '?' || it == '#' }
        if (cut >= 0) rest = rest.substring(0, cut)
        val slash = rest.indexOf('/')
        val extId = if (slash >= 0) rest.substring(0, slash) else rest
        val path = if (slash >= 0) rest.substring(slash) else "/"
        val record = store.list().firstOrNull { it.id == extId && it.enabled } ?: return SchemeReply(false, "", "", false)
        val manifest = record.manifest
        var rel = ManifestParser.safeRelativePath(path.removePrefix("/"))
        if (path != "/" && rel.isEmpty()) return SchemeReply(true, "text/plain", "Not found", false)

        if (rel == "_generated_background_page.html" || ((path == "/" || rel.isEmpty()) && manifest.hasBackground() && manifest.backgroundPage.isEmpty())) {
            val bootstrap = bootstrapJs(manifest, "bg", "background", -1, url, shimJs, polyfill)
            return SchemeReply(true, "text/html", backgroundPageHtml(manifest, bootstrap, store, record), true)
        }
        if (rel.isEmpty()) {
            // Root of the extension: serve the background page when present, otherwise the popup.
            if (manifest.hasBackground() && manifest.backgroundPage.isEmpty()) {
                val bootstrap = bootstrapJs(manifest, "bg", "background", -1, url, shimJs, polyfill)
                return SchemeReply(true, "text/html", backgroundPageHtml(manifest, bootstrap, store, record), true)
            }
            rel = manifest.popup
            if (rel.isEmpty()) return SchemeReply(false, "", "", false)
        }
        val content = store.readText(record.dir, rel) ?: return SchemeReply(false, "", "", false)
        val extension = rel.substringAfterLast('.', "").lowercase(Locale.US)
        if (extension == "html" || extension == "htm") {
            val bootstrap = bootstrapJs(manifest, "page", "page", tabId, url, shimJs, polyfill)
            val inlined = inlineHtmlResources(store, record, content, rel)
            return SchemeReply(true, "text/html", injectBootstrap(inlined, bootstrap), true)
        }
        return SchemeReply(true, mimeForExtension(extension), content, false)
    }

    fun injectBootstrap(html: String, bootstrap: String): String {
        val tag = "<script data-safari-ext-bootstrap=\"1\">" + bootstrap.replace("</script", "<\\/script") + "</script>"
        val lower = html.lowercase(Locale.US)
        val head = findTag(lower, "head", 0)
        if (head >= 0) {
            val end = lower.indexOf('>', head)
            if (end >= 0) return html.substring(0, end + 1) + tag + html.substring(end + 1)
        }
        return tag + html
    }

    private fun inlineHtmlResources(store: ExtensionStore, record: ExtensionRecord, html: String, htmlRel: String): String {
        val directory = htmlRel.substringBeforeLast('/', "")
        // Style sheets: <link rel="stylesheet" href="..."> -> <style>...</style>
        var result = replaceTags(html) { lower, tagStart, tagEnd, source ->
            val tag = source.substring(tagStart, tagEnd + 1)
            val rel = attrValue(tag, "rel").lowercase(Locale.US)
            val href = attrValue(tag, "href")
            if (rel.contains("stylesheet") && href.isNotEmpty()) {
                val r = localReference(directory, href)
                val css = if (r.isEmpty()) null else store.readText(record.dir, r)
                if (css != null) return@replaceTags "<style data-from=\"" + escapeAttr(href) + "\">" + css.replace("</style", "<\\/style") + "</style>"
            }
            null
        }
        // Scripts: <script src="..."></script> -> <script>...</script>
        result = replaceScripts(result) { tag, source ->
            val src = attrValue(tag, "src")
            if (src.isNotEmpty()) {
                val r = localReference(directory, src)
                val code = if (r.isEmpty()) null else store.readText(record.dir, r)
                if (code != null) return@replaceScripts "<script data-from=\"" + escapeAttr(src) + "\">" + code.replace("</script", "<\\/script") + "</script>"
            }
            null
        }
        // Images: <img src="..."> -> data: URL
        result = replaceTags(result) { _, tagStart, tagEnd, source ->
            val tag = source.substring(tagStart, tagEnd + 1)
            val src = attrValue(tag, "src")
            if (src.isNotEmpty()) {
                val r = localReference(directory, src)
                val bytes = if (r.isEmpty()) null else store.readBytes(record.dir, r)
                if (bytes != null) return@replaceTags tag.replace(src, dataUrl(mimeForExtension(r.substringAfterLast('.', "").lowercase(Locale.US)), bytes))
            }
            null
        }
        return result
    }

    private fun replaceTags(html: String, tagName: String = "", replacer: (String, Int, Int, String) -> String?): String {
        // When tagName is empty the replacer receives the actual tag name in the first argument.
        val out = StringBuilder()
        var pos = 0
        val lower = html.lowercase(Locale.US)
        while (true) {
            val start = findAnyTag(lower, pos)
            if (start < 0) break
            val name = tagNameAt(lower, start)
            if (tagName.isNotEmpty() && name != tagName) {
                pos = start + 1
                continue
            }
            val tagEnd = lower.indexOf('>', start)
            if (tagEnd < 0) break
            out.append(html, pos, start)
            val replacement = replacer(name, start, tagEnd, html)
            out.append(replacement ?: html.substring(start, tagEnd + 1))
            pos = tagEnd + 1
        }
        out.append(html, pos, html.length)
        return out.toString()
    }

    private fun replaceScripts(html: String, replacer: (String, String) -> String?): String {
        val out = StringBuilder()
        var pos = 0
        val lower = html.lowercase(Locale.US)
        while (true) {
            val start = findTag(lower, "script", pos)
            if (start < 0) break
            val tagEnd = lower.indexOf('>', start)
            if (tagEnd < 0) break
            val closePos = lower.indexOf("</script", tagEnd)
            if (closePos < 0) break
            out.append(html, pos, start)
            val tag = html.substring(start, tagEnd + 1)
            val replacement = replacer(tag, html)
            if (replacement != null) out.append(replacement)
            else out.append(html, start, closePos)
            pos = closePos
        }
        out.append(html, pos, html.length)
        return out.toString()
    }

    private fun isTagBoundary(c: Char): Boolean = c.isWhitespace() || c == '>' || c == '/'

    private fun findTag(lower: String, tag: String, from: Int): Int {
        var pos = from
        while (true) {
            val idx = lower.indexOf("<$tag", pos)
            if (idx < 0) return -1
            val after = idx + 1 + tag.length
            if (after >= lower.length || isTagBoundary(lower[after])) return idx
            pos = idx + 1
        }
    }

    private fun tagNameAt(lower: String, start: Int): String {
        var i = start + 1
        while (i < lower.length && (lower[i].isLetterOrDigit())) i++
        return lower.substring(start + 1, i)
    }

    /** Finds the next opening tag of any inline-resource candidate (link, script, img). */
    private fun findAnyTag(lower: String, from: Int): Int {
        var best = -1
        for (name in arrayOf("link", "img", "script")) {
            val idx = findTag(lower, name, from)
            if (idx >= 0 && (best < 0 || idx < best)) best = idx
        }
        return best
    }

    private fun attrValue(tag: String, name: String): String {
        val lower = tag.lowercase(Locale.US)
        var pos = 0
        while (true) {
            val idx = lower.indexOf(name.lowercase(Locale.US), pos)
            if (idx < 0) return ""
            val before = if (idx == 0) ' ' else lower[idx - 1]
            if (!before.isWhitespace()) {
                pos = idx + 1
                continue
            }
            var i = idx + name.length
            while (i < lower.length && lower[i].isWhitespace()) i++
            if (i >= lower.length || lower[i] != '=') {
                pos = idx + 1
                continue
            }
            i++
            while (i < lower.length && lower[i].isWhitespace()) i++
            if (i >= lower.length) return ""
            val quote = lower[i]
            if (quote == '"' || quote == '\'') {
                val end = lower.indexOf(quote, i + 1)
                if (end < 0) return ""
                return tag.substring(i + 1, end).trim()
            }
            var end = i
            while (end < lower.length && !lower[end].isWhitespace() && lower[end] != '>') end++
            return tag.substring(i, end).trim()
        }
    }

    private fun localReference(directory: String, ref: String): String {
        var r = ref.trim()
        if (r.isEmpty()) return ""
        if (r.contains("://") || r.startsWith("//") || r.startsWith("data:") || r.startsWith("#") || r.startsWith("javascript:")) return ""
        val cut = r.indexOfFirst { it == '?' || it == '#' }
        if (cut >= 0) r = r.substring(0, cut)
        if (r.startsWith("/")) return ManifestParser.safeRelativePath(r.substring(1))
        val joined = if (directory.isEmpty()) r else "$directory/$r"
        return ManifestParser.safeRelativePath(joined)
    }

    fun mimeForExtension(extension: String): String = when (extension.lowercase(Locale.US)) {
        "html", "htm" -> "text/html"
        "css" -> "text/css"
        "js", "mjs" -> "text/javascript"
        "json" -> "application/json"
        "svg" -> "image/svg+xml"
        "png" -> "image/png"
        "jpg", "jpeg" -> "image/jpeg"
        "gif" -> "image/gif"
        "webp" -> "image/webp"
        "ico" -> "image/x-icon"
        "txt" -> "text/plain"
        else -> "application/octet-stream"
    }

    fun dataUrl(mime: String, bytes: ByteArray): String =
        "data:$mime;base64," + Base64.encodeToString(bytes, Base64.NO_WRAP)

    private fun escapeAttr(value: String): String =
        value.replace("&", "&amp;").replace("\"", "&quot;").replace("<", "&lt;").replace(">", "&gt;")
}
