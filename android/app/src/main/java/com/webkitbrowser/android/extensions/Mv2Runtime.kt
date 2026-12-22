package com.webkitbrowser.android.extensions

import com.webkitbrowser.android.ContentBlocker
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

/**
 * Native half of the Manifest V2 extension runtime for Android. It is a Kotlin port of
 * core/src/extension_runtime.cpp and speaks the same protocol as resources/js/shim.js:
 *
 *  - The page calls window.webkit.messageHandlers.safariExt.postMessage({ext, ctx, req}).
 *    The Android polyfill (ExtensionPages.polyfillJs) implements postMessage with prompt().
 *  - handleRequest(extId, ctxId, reqJson) returns a JSON string {id, ok, result|error} for direct
 *    answers, or "" when the answer will arrive later (runtime.sendMessage / tabs.sendMessage).
 *  - Deferred answers and events are evaluated in the target context's page as
 *    window.__safariExtDeliver(ctxId, JSON.parse(message)) with {pendingId, ok, result|error}.
 *
 * The state file (extension-runtime.json) keeps storage, action state and installed versions,
 * matching the desktop layout.
 */
class Mv2Runtime(
    private val store: ExtensionStore,
    private val stateFile: File,
    private val hostCall: HostCall
) {
    fun interface HostCall {
        /**
         * Performs a browser operation for an extension. Return a JSONArray / JSONObject / null.
         * Operations: tabs.query, tabs.get, tabs.create, tabs.update, tabs.remove, tabs.reload,
         * tabs.executeScript, tabs.insertCSS, windows.create.
         */
        fun call(operation: String, args: JSONObject, extensionId: String): Any?
    }

    data class Ctx(val extensionId: String, val contextId: String, var tabId: Int, var kind: String, var url: String)
    data class Outbound(val extensionId: String, val contextId: String, val js: String)
    data class Pending(val extensionId: String, val contextId: String, val requestId: Int, val createdAt: Long)
    data class BlockFilter(val urls: List<String>, val types: List<String>)

    private val contexts = mutableListOf<Ctx>()
    private val outbound = mutableListOf<Outbound>()
    private val pending = mutableMapOf<String, Pending>()
    private val blocking = mutableMapOf<String, MutableList<BlockFilter>>()
    private var messageCounter = 0

    private var storage = JSONObject()
    private var actions = JSONObject()
    private var installed = JSONObject()

    init {
        load()
    }

    // ---------------------------------------------------------------------------------------
    // Persistence
    // ---------------------------------------------------------------------------------------
    private fun load() {
        if (!stateFile.isFile) return
        try {
            val root = JSONObject(stateFile.readText())
            storage = root.optJSONObject("storage") ?: JSONObject()
            actions = root.optJSONObject("action") ?: JSONObject()
            installed = root.optJSONObject("installed") ?: JSONObject()
        } catch (_: Exception) {
        }
    }

    @Synchronized
    fun save() {
        try {
            val root = JSONObject()
            root.put("storage", storage)
            root.put("action", actions)
            root.put("installed", installed)
            stateFile.writeText(root.toString())
        } catch (_: Exception) {
        }
    }

    // ---------------------------------------------------------------------------------------
    // Contexts
    // ---------------------------------------------------------------------------------------
    @Synchronized
    fun registerContext(extensionId: String, contextId: String, tabId: Int, kind: String, url: String) {
        for (c in contexts) {
            if (c.extensionId == extensionId && c.contextId == contextId) {
                c.tabId = tabId
                c.kind = kind
                c.url = url
                return
            }
        }
        contexts.add(Ctx(extensionId, contextId, tabId, kind, url))
        if (kind == "background") {
            val record = store.find(extensionId)
            if (record != null) {
                val previous = if (installed.has(extensionId) && !installed.isNull(extensionId)) installed.optString(extensionId, "") else null
                val version = record.manifest.version
                if (previous == null || previous != version) {
                    val details = JSONObject()
                    details.put("reason", if (previous == null) "install" else "update")
                    details.put("previousVersion", previous ?: "")
                    details.put("temporary", false)
                    installed.put(extensionId, version)
                    save()
                    enqueueEvent(extensionId, contextId, "runtime.onInstalled", details)
                }
                enqueueEvent(extensionId, contextId, "runtime.onStartup", JSONObject())
            }
        }
    }

    @Synchronized
    fun unregisterContext(extensionId: String, contextId: String) {
        contexts.removeAll { it.extensionId == extensionId && it.contextId == contextId }
    }

    @Synchronized
    fun unregisterTab(tabId: Int) {
        contexts.removeAll { it.tabId == tabId && it.kind == "content" }
        // Blocking filters are re-registered when extension background pages reload.
        blocking.clear()
    }

    @Synchronized
    fun contextsForTab(tabId: Int, kind: String = ""): List<Ctx> =
        contexts.filter { it.tabId == tabId && (kind.isEmpty() || it.kind == kind) }

    @Synchronized
    fun isRegistered(extensionId: String, contextId: String): Boolean =
        contexts.any { it.extensionId == extensionId && it.contextId == contextId }

    /** Drops contexts, queued messages and blocking filters; storage and action state are kept. */
    @Synchronized
    fun reset() {
        contexts.clear()
        outbound.clear()
        pending.clear()
        blocking.clear()
    }

    @Synchronized
    fun takeOutbound(): List<Outbound> {
        val out = outbound.toList()
        outbound.clear()
        return out
    }

    // ---------------------------------------------------------------------------------------
    // Events
    // ---------------------------------------------------------------------------------------
    private fun senderFor(sender: Ctx): JSONObject {
        val s = JSONObject()
        if (sender.kind == "content" || sender.kind == "page") {
            if (sender.tabId >= 0) {
                val tab = JSONObject()
                tab.put("id", sender.tabId)
                s.put("tab", tab)
            }
        }
        s.put("url", sender.url)
        s.put("id", sender.extensionId)
        return s
    }

    private fun enqueueEvent(extensionId: String, contextId: String, event: String, data: JSONObject) {
        val message = JSONObject()
        message.put("event", event)
        message.put("data", data)
        val js = "window.__safariExtDeliver && window.__safariExtDeliver(" + ContentBlocker.jsString(contextId) +
            ",JSON.parse(" + ContentBlocker.jsString(message.toString()) + "));"
        outbound.add(Outbound(extensionId, contextId, js))
    }

    private fun enqueueEventToExtension(extensionId: String, event: String, data: JSONObject) {
        for (c in contexts) {
            if (c.extensionId == extensionId) enqueueEvent(extensionId, c.contextId, event, data)
        }
    }

    @Synchronized
    fun tabEvent(event: String, tabId: Int, changeInfo: JSONObject?, tab: JSONObject) {
        for (c in contexts.toList()) {
            if (c.kind != "background") continue
            if (!store.isEnabled(c.extensionId)) continue
            val data = JSONObject()
            if ((event == "tabs.onUpdated" || event == "tabs.onRemoved") && changeInfo != null) {
                data.put("tabId", tabId)
                data.put("changeInfo", changeInfo)
                data.put("tab", tab)
            } else {
                val args = JSONArray()
                args.put(tabId)
                if (event == "tabs.onRemoved") {
                    val removeInfo = JSONObject()
                    removeInfo.put("windowId", tab.optInt("windowId", 1))
                    removeInfo.put("isWindowClosing", false)
                    args.put(removeInfo)
                } else if (event == "tabs.onActivated") {
                    val info = JSONObject()
                    info.put("tabId", tabId)
                    info.put("windowId", tab.optInt("windowId", 1))
                    args.put(info)
                } else if (event == "tabs.onCreated") {
                    args.put(tab)
                }
                data.put("args", args)
            }
            enqueueEvent(c.extensionId, c.contextId, event, data)
        }
    }

    @Synchronized
    fun tabRemoved(tabId: Int, tab: JSONObject) {
        tabEvent("tabs.onRemoved", tabId, null, tab)
        unregisterTab(tabId)
    }

    @Synchronized
    fun actionClicked(extensionId: String, tab: JSONObject) {
        val data = JSONObject()
        data.put("tab", tab)
        for (c in contexts) {
            if (c.extensionId == extensionId && c.kind == "background") {
                enqueueEvent(extensionId, c.contextId, "browserAction.onClicked", data)
            }
        }
    }

    // ---------------------------------------------------------------------------------------
    // Action state and blocking filters
    // ---------------------------------------------------------------------------------------
    @Synchronized
    fun actionState(extensionId: String): JSONObject {
        val state = actions.optJSONObject(extensionId) ?: JSONObject()
        if (!state.has("badgeColor")) state.put("badgeColor", "#000000")
        if (!state.has("title")) state.put("title", "")
        if (!state.has("badgeText")) state.put("badgeText", "")
        if (!state.has("popup")) state.put("popup", "")
        if (!state.has("icon")) state.put("icon", "")
        return state
    }

    @Synchronized
    fun shouldBlockUrl(url: String, pageUrl: String, resourceType: String = "document"): Boolean {
        if (!url.startsWith("http://", true) && !url.startsWith("https://", true)) return false
        for ((extId, filters) in blocking) {
            if (!store.isEnabled(extId)) continue
            for (f in filters) {
                if (f.urls.isNotEmpty() && !ManifestParser.matchesAnyPattern(f.urls, url)) continue
                if (f.types.isNotEmpty()) {
                    var match = false
                    for (t in f.types) {
                        val type = t.lowercase()
                        if (type == resourceType) match = true
                        else if (resourceType == "document" && (type == "main_frame" || type == "sub_frame")) match = true
                        else if (resourceType == "fetch" && type == "xmlhttprequest") match = true
                    }
                    if (!match) continue
                }
                return true
            }
        }
        return false
    }

    // ---------------------------------------------------------------------------------------
    // Request handling
    // ---------------------------------------------------------------------------------------
    private fun responseOk(id: Int, result: Any?): String {
        val o = JSONObject()
        o.put("id", id)
        o.put("ok", true)
        o.put("result", result ?: JSONObject.NULL)
        return o.toString()
    }

    private fun responseError(id: Int, error: String): String {
        val o = JSONObject()
        o.put("id", id)
        o.put("ok", false)
        o.put("error", error)
        return o.toString()
    }

    private fun str(o: JSONObject?, key: String, def: String = ""): String {
        if (o == null || !o.has(key) || o.isNull(key)) return def
        return o.optString(key, def)
    }

    private fun jsonStrings(value: Any?): List<String> {
        if (value is JSONArray) {
            val out = mutableListOf<String>()
            for (i in 0 until value.length()) {
                if (!value.isNull(i)) out.add(value.optString(i, ""))
            }
            return out
        }
        if (value is String) return listOf(value)
        return emptyList()
    }

    private fun storageFor(extensionId: String, area: String): JSONObject {
        val ext = storage.optJSONObject(extensionId) ?: JSONObject().also { storage.put(extensionId, it) }
        return ext.optJSONObject(area) ?: JSONObject().also { ext.put(area, it) }
    }

    private fun storageGetArea(extensionId: String, area: String, keys: Any?): JSONObject {
        val all = storageFor(extensionId, area)
        val out = JSONObject()
        when (keys) {
            null, JSONObject.NULL -> {
                for (key in all.keys()) out.put(key, all.get(key))
            }
            is String -> if (all.has(keys)) out.put(keys, all.get(keys))
            is JSONArray -> {
                for (key in jsonStrings(keys)) if (all.has(key)) out.put(key, all.get(key))
            }
            is JSONObject -> {
                for (key in keys.keys()) {
                    if (all.has(key)) out.put(key, all.get(key)) else out.put(key, keys.get(key))
                }
            }
        }
        return out
    }

    private fun colorToString(value: Any?): String {
        if (value is String) return value
        if (value is JSONArray && value.length() >= 3) {
            val r = value.optInt(0, 0).coerceIn(0, 255)
            val g = value.optInt(1, 0).coerceIn(0, 255)
            val b = value.optInt(2, 0).coerceIn(0, 255)
            return String.format("#%02x%02x%02x", r, g, b)
        }
        return ""
    }

    private fun iconPathFrom(icon: Any?): String {
        if (icon is String) return ManifestParser.safeRelativePath(icon)
        if (icon is JSONObject) {
            var best = ""
            var bestSize = -1
            for (key in icon.keys()) {
                val rel = ManifestParser.safeRelativePath(icon.optString(key, ""))
                val size = key.toIntOrNull() ?: 0
                if (rel.isNotEmpty() && size > bestSize) {
                    best = rel
                    bestSize = size
                }
            }
            return best
        }
        return ""
    }

    private fun filterTabs(tabs: JSONArray, queryInfo: JSONObject): JSONArray {
        fun optBool(o: JSONObject, key: String): Boolean? = if (o.has(key) && !o.isNull(key)) o.optBoolean(key, false) else null
        val result = JSONArray()
        for (i in 0 until tabs.length()) {
            val tab = tabs.optJSONObject(i) ?: continue
            if (optBool(queryInfo, "active") != null && tab.optBoolean("active", false) != optBool(queryInfo, "active")) continue
            if (optBool(queryInfo, "highlighted") != null && tab.optBoolean("highlighted", tab.optBoolean("active", false)) != optBool(queryInfo, "highlighted")) continue
            if (optBool(queryInfo, "pinned") != null && tab.optBoolean("pinned", false) != optBool(queryInfo, "pinned")) continue
            if (optBool(queryInfo, "incognito") != null && tab.optBoolean("incognito", false) != optBool(queryInfo, "incognito")) continue
            if (queryInfo.has("status") && !queryInfo.isNull("status") && tab.optString("status", "") != queryInfo.optString("status", "")) continue
            if (queryInfo.has("windowId") && !queryInfo.isNull("windowId") && tab.optInt("windowId", 1) != queryInfo.optInt("windowId", 1)) continue
            if (queryInfo.has("index") && !queryInfo.isNull("index") && tab.optInt("index", 0) != queryInfo.optInt("index", 0)) continue
            val titleQuery = str(queryInfo, "title", "")
            if (queryInfo.has("title") && !queryInfo.isNull("title") && !tab.optString("title", "").contains(titleQuery, ignoreCase = true)) continue
            if (queryInfo.has("url") && !queryInfo.isNull("url")) {
                val tabUrl = tab.optString("url", "")
                val urlQuery = queryInfo.opt("url")
                val matched = when (urlQuery) {
                    is String -> ManifestParser.matchPattern(urlQuery, tabUrl) || tabUrl.contains(urlQuery)
                    is JSONArray -> jsonStrings(urlQuery).any { ManifestParser.matchPattern(it, tabUrl) || tabUrl.contains(it) }
                    else -> true
                }
                if (!matched) continue
            }
            result.put(tab)
        }
        return result
    }

    @Synchronized
    fun handleRequest(extensionId: String, contextId: String, requestJson: String, nowMs: Long = System.currentTimeMillis()): String {
        val request = try {
            JSONObject(requestJson)
        } catch (_: Exception) {
            return responseError(0, "Invalid extension request")
        }
        val id = request.optInt("id", 0)
        val method = request.optString("method", "")
        val params = request.optJSONObject("params") ?: JSONObject()

        val record = store.find(extensionId) ?: return responseError(id, "Unknown extension: $extensionId")
        if (!record.enabled) return responseError(id, "Extension is disabled: ${record.manifest.name}")
        val sender = contexts.firstOrNull { it.extensionId == extensionId && it.contextId == contextId }
            ?: return responseError(id, "Unknown extension context: $contextId")
        val manifest = record.manifest

        // ---- messaging -----------------------------------------------------------
        if (method == "runtime.sendMessage") {
            val targets = contexts.filter { it.extensionId == extensionId && it.contextId != contextId }.map { it.contextId }
            if (targets.isEmpty()) return responseOk(id, null)
            val messageId = "m" + (++messageCounter)
            pending[messageId] = Pending(extensionId, contextId, id, nowMs)
            val eventData = JSONObject()
            eventData.put("message", params.opt("message") ?: JSONObject.NULL)
            eventData.put("messageId", messageId)
            eventData.put("sender", senderFor(sender))
            for (target in targets) enqueueEvent(extensionId, target, "runtime.onMessage", eventData)
            return ""
        }

        if (method == "runtime._respond") {
            val messageId = str(params, "messageId")
            val p = pending.remove(messageId) ?: return ""
            val message = JSONObject()
            message.put("pendingId", p.requestId)
            message.put("ok", true)
            message.put("result", params.opt("response") ?: JSONObject.NULL)
            val js = "window.__safariExtDeliver && window.__safariExtDeliver(" + ContentBlocker.jsString(p.contextId) +
                ",JSON.parse(" + ContentBlocker.jsString(message.toString()) + "));"
            outbound.add(Outbound(p.extensionId, p.contextId, js))
            return ""
        }

        // ---- storage ---------------------------------------------------------------
        if (method.startsWith("storage.local.") || method.startsWith("storage.sync.")) {
            val area = if (method.contains(".sync.")) "sync" else "local"
            val op = method.substringAfterLast('.')
            val areaNode = storageFor(extensionId, area)
            if (op == "get") return responseOk(id, storageGetArea(extensionId, area, params.opt("keys")))
            val changes = JSONObject()
            if (op == "set") {
                val items = params.optJSONObject("items")
                if (items != null) {
                    for (key in items.keys()) {
                        val change = JSONObject()
                        if (areaNode.has(key)) change.put("oldValue", areaNode.get(key))
                        change.put("newValue", items.get(key))
                        changes.put(key, change)
                        areaNode.put(key, items.get(key))
                    }
                }
            } else if (op == "remove") {
                for (key in jsonStrings(params.opt("keys"))) {
                    if (areaNode.has(key)) {
                        val change = JSONObject()
                        change.put("oldValue", areaNode.get(key))
                        changes.put(key, change)
                        areaNode.remove(key)
                    }
                }
            } else if (op == "clear") {
                for (key in areaNode.keys().asSequence().toList()) {
                    val change = JSONObject()
                    change.put("oldValue", areaNode.get(key))
                    changes.put(key, change)
                }
                val fresh = JSONObject()
                storage.optJSONObject(extensionId)?.put(area, fresh)
            }
            save()
            if (changes.length() > 0) {
                val eventData = JSONObject()
                eventData.put("changes", changes)
                eventData.put("areaName", area)
                enqueueEventToExtension(extensionId, "storage.onChanged", eventData)
            }
            return responseOk(id, null)
        }

        // ---- browserAction / pageAction ---------------------------------------------
        if (method.startsWith("browserAction.") || method.startsWith("pageAction.")) {
            val op = method.substringAfterLast('.')
            val details = params.optJSONObject("details") ?: JSONObject()
            val state = actions.optJSONObject(extensionId) ?: JSONObject().also {
                it.put("badgeColor", "#000000")
                actions.put(extensionId, it)
            }
            when (op) {
                "setTitle" -> {
                    state.put("title", str(details, "title"))
                    save()
                    return responseOk(id, null)
                }
                "getTitle" -> {
                    val title = str(state, "title")
                    return responseOk(id, title.ifEmpty { manifest.defaultTitle.ifEmpty { manifest.name } })
                }
                "setBadgeText" -> {
                    state.put("badgeText", str(details, "text"))
                    save()
                    return responseOk(id, null)
                }
                "getBadgeText" -> return responseOk(id, str(state, "badgeText"))
                "setBadgeBackgroundColor" -> {
                    val color = colorToString(details.opt("color"))
                    if (color.isNotEmpty()) {
                        state.put("badgeColor", color)
                        save()
                    }
                    return responseOk(id, null)
                }
                "setIcon" -> {
                    val icon = if (details.has("path") && !details.isNull("path")) details.opt("path") else details.opt("icon")
                    val path = iconPathFrom(icon)
                    if (path.isNotEmpty()) {
                        state.put("icon", path)
                        save()
                    }
                    return responseOk(id, null)
                }
                "setPopup" -> {
                    state.put("popup", ManifestParser.safeRelativePath(str(details, "popup")))
                    save()
                    return responseOk(id, null)
                }
                "getPopup" -> return responseOk(id, str(state, "popup").ifEmpty { manifest.popup })
                else -> return responseError(id, "Unsupported browserAction method: $op")
            }
        }

        // ---- tabs / windows ------------------------------------------------------------
        if (method == "tabs.query" || method == "tabs.get" || method == "tabs.create" || method == "tabs.update" ||
            method == "tabs.remove" || method == "tabs.reload" || method == "tabs.executeScript" ||
            method == "tabs.insertCSS" || method == "windows.create"
        ) {
            when (method) {
                "tabs.query" -> {
                    val tabs = hostCall.call("tabs.query", params, extensionId) as? JSONArray ?: JSONArray()
                    val queryInfo = params.optJSONObject("queryInfo") ?: JSONObject()
                    return responseOk(id, filterTabs(tabs, queryInfo))
                }
                "tabs.get" -> {
                    val tab = hostCall.call("tabs.get", params, extensionId) as? JSONObject
                    if (tab == null) return responseError(id, "No tab with id: " + params.optInt("tabId", -1))
                    return responseOk(id, tab)
                }
                "tabs.create", "windows.create" -> {
                    val props = if (method == "tabs.create") (params.optJSONObject("props") ?: JSONObject())
                    else (params.optJSONObject("props") ?: JSONObject())
                    val tab = hostCall.call(method, props, extensionId)
                    if (tab !is JSONObject) return responseError(id, "The browser could not create a tab")
                    return responseOk(id, tab)
                }
                "tabs.update" -> {
                    val tab = hostCall.call("tabs.update", params, extensionId) as? JSONObject ?: JSONObject.NULL
                    return responseOk(id, tab)
                }
                "tabs.executeScript" -> {
                    val details = params.optJSONObject("details") ?: JSONObject()
                    var code = str(details, "code")
                    val file = ManifestParser.safeRelativePath(str(details, "file"))
                    if (code.isEmpty() && file.isNotEmpty()) {
                        code = store.readText(record.dir, file) ?: return responseError(id, "Script file not found: $file")
                    }
                    if (code.isEmpty()) return responseError(id, "tabs.executeScript needs code or file")
                    val args = JSONObject()
                    args.put("tabId", params.optInt("tabId", -1))
                    args.put("code", code)
                    args.put("runAt", str(details, "runAt", "document_idle"))
                    hostCall.call("tabs.executeScript", args, extensionId)
                    val results = JSONArray()
                    results.put(JSONObject.NULL)
                    return responseOk(id, results)
                }
                "tabs.insertCSS" -> {
                    val details = params.optJSONObject("details") ?: JSONObject()
                    var code = str(details, "code")
                    val file = ManifestParser.safeRelativePath(str(details, "file"))
                    if (code.isEmpty() && file.isNotEmpty()) {
                        code = store.readText(record.dir, file) ?: ""
                    }
                    val args = JSONObject()
                    args.put("tabId", params.optInt("tabId", -1))
                    args.put("code", code)
                    args.put("extensionId", extensionId)
                    hostCall.call("tabs.insertCSS", args, extensionId)
                    return responseOk(id, null)
                }
                "tabs.reload", "tabs.remove" -> {
                    hostCall.call(method, params, extensionId)
                    return responseOk(id, null)
                }
            }
        }

        if (method == "tabs.sendMessage") {
            val tabId = params.optInt("tabId", -1)
            val targets = contexts.filter { it.extensionId == extensionId && it.tabId == tabId && it.kind == "content" }.map { it.contextId }
            if (targets.isEmpty()) return responseError(id, "Could not establish connection. Receiving end does not exist.")
            val messageId = "m" + (++messageCounter)
            pending[messageId] = Pending(extensionId, contextId, id, nowMs)
            val eventData = JSONObject()
            eventData.put("message", params.opt("message") ?: JSONObject.NULL)
            eventData.put("messageId", messageId)
            eventData.put("sender", senderFor(sender))
            for (target in targets) enqueueEvent(extensionId, target, "runtime.onMessage", eventData)
            return ""
        }

        // ---- webRequest (blocking filters) ------------------------------------------
        if (method == "webRequest.addBlockingListener") {
            val filter = params.optJSONObject("filter") ?: JSONObject()
            val rule = BlockFilter(jsonStrings(filter.opt("urls")), jsonStrings(filter.opt("types")))
            blocking.getOrPut(extensionId) { mutableListOf() }.add(rule)
            return responseOk(id, null)
        }

        if (method == "runtime._hello") return responseOk(id, null)

        return responseError(id, "Unsupported chrome API: $method")
    }

    /** Removes pending message entries that were never answered (tabs closed, background restarted). */
    @Synchronized
    fun expirePending(nowMs: Long, timeoutMs: Long = 5000) {
        val expired = pending.filter { nowMs - it.value.createdAt > timeoutMs }.keys.toList()
        for (id in expired) pending.remove(id)
    }
}
