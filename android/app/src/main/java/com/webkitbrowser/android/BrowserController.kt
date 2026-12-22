package com.webkitbrowser.android

import android.app.AlertDialog
import android.content.DialogInterface
import android.content.res.AssetManager
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.FrameLayout
import com.webkitbrowser.android.extensions.ExtensionPages
import com.webkitbrowser.android.extensions.ExtensionStore
import com.webkitbrowser.android.extensions.Mv2Runtime
import org.json.JSONArray
import org.json.JSONObject
import org.json.JSONTokener
import org.wpewebkit.wpeview.WPEChromeClient
import org.wpewebkit.wpeview.WPEContext
import org.wpewebkit.wpeview.WPEJsPromptResult
import org.wpewebkit.wpeview.WPEJsResult
import org.wpewebkit.wpeview.WPEResourceRequest
import org.wpewebkit.wpeview.WPEResourceResponse
import org.wpewebkit.wpeview.WPEView
import org.wpewebkit.wpeview.WPEViewClient
import java.io.File
import java.util.IdentityHashMap

/**
 * Browser logic shared by the activities: tabs, WPEView clients, navigation features (find, reader,
 * autofill, content blocker, favicons, downloads), Manifest V2 extension hosting and session restore.
 * The activity implements [Listener] to update the Safari-style chrome.
 */
class BrowserController(private val activity: MainActivity, val repo: BrowserRepository) {
    interface Listener {
        fun onTabsChanged()
        fun onActiveTabChanged(tab: BrowserTab?)
        fun onTabUpdated(tab: BrowserTab)
        fun onProgress(tab: BrowserTab)
        fun onStatus(message: String)
        fun onLinkPreview(url: String)
        fun onFindResult(count: Int, index: Int)
        fun onPopupBlocked(url: String)
        fun onReaderStateChanged(tab: BrowserTab)
        fun onExtensionsChanged()
        fun onFullscreen(entered: Boolean, customView: View?)
        fun openScreen(screen: String)
        fun onPageUnresponsive(tab: BrowserTab)
    }

    var listener: Listener? = null
    var contentContainer: FrameLayout? = null

    val favicons = FaviconStore(activity)
    val blocker: ContentBlocker
    val extensions = ExtensionStore(File(activity.filesDir, "extensions"), File(activity.filesDir, "extensions-state.json"))
    val downloads: BrowserDownloadManager

    val tabs = mutableListOf<BrowserTab>()
    var activeTabId: Int = -1
        private set
    private var nextTabId = 1

    private var normalContext: WPEContext? = null
    private var privateContext: WPEContext? = null
    private var privateTabsUsed = false

    private val main = Handler(Looper.getMainLooper())
    private val viewToTab = IdentityHashMap<WPEView, BrowserTab>()
    private var closedTabs = mutableListOf<Triple<String, String, Boolean>>()
    private var restoreState: SavedSession? = null

    private var runtime: Mv2Runtime? = null
    private var runningExtensionSignature = ""
    private val contextViews = mutableMapOf<String, WPEView>()
    private val extKeyByView = IdentityHashMap<WPEView, String>()
    private val readyKeys = mutableSetOf<String>()
    private val deferredOutbound = mutableMapOf<String, MutableList<String>>()
    private val backgroundViews = mutableMapOf<String, WPEView>()
    private var popupDialog: android.app.Dialog? = null
    private var popupView: WPEView? = null
    private var popupExtId: String? = null
    private var customView: View? = null
    private var customViewCallback: WPEChromeClient.CustomViewCallback? = null

    private var sessionRunnable: Runnable? = null
    private var appliedSettingsSignature: String? = null
    private val heartbeatPending = mutableSetOf<Int>()
    private val heartbeatSent = mutableMapOf<Int, Long>()
    private val heartbeatPong = mutableMapOf<Int, Long>()
    private val hangReported = mutableSetOf<Int>()
    private var heartbeatStarted = false
    private val heartbeatRunnable = object : Runnable {
        override fun run() {
            if (!heartbeatStarted) return
            checkActiveTabResponsiveness()
            if (heartbeatStarted) main.postDelayed(this, 2000)
        }
    }

    // Page scripts bundled as assets (copied from resources/js of the repository).
    private val shimJs: String
    private val polyfillJs: String
    private val findJs: String
    private val readerJs: String
    private val autofillJs: String

    init {
        val assets = activity.assets
        blocker = ContentBlocker(readAsset(assets, "content-blocker.json"))
        shimJs = readAsset(assets, "js/shim.js")
        polyfillJs = ExtensionPages.polyfillJs()
        findJs = readAsset(assets, "js/find.js")
        readerJs = readAsset(assets, "js/reader.js")
        autofillJs = readAsset(assets, "js/autofill.js")
        downloads = BrowserDownloadManager(activity.applicationContext, repo) { entry ->
            listener?.onStatus(
                when (entry.status) {
                    "completed" -> "Downloaded ${entry.filename}"
                    "failed" -> "Download failed: ${entry.error.ifEmpty { entry.filename }}"
                    else -> "Downloading ${entry.filename}"
                }
            )
        }
    }

    private fun readAsset(assets: AssetManager, path: String): String = try {
        assets.open(path).use { it.readBytes().toString(Charsets.UTF_8) }
    } catch (_: Exception) {
        ""
    }

    private fun normal(): WPEContext {
        var ctx = normalContext
        if (ctx == null) {
            ctx = WPEContext(activity.applicationContext)
            normalContext = ctx
        }
        return ctx
    }

    private fun privateCtx(): WPEContext {
        var ctx = privateContext
        if (ctx == null) {
            ctx = WPEContext(activity.applicationContext)
            privateContext = ctx
        }
        return ctx
    }

    // =======================================================================================
    // Lifecycle
    // =======================================================================================

    /** Creates the first tab, restores the previous session or opens the configured homepage. */
    fun start(launchUrl: String?) {
        startHeartbeat()
        if (!launchUrl.isNullOrEmpty()) {
            createTab(launchUrl, false, true)
            return
        }
        if (repo.settings.restoreSession) {
            val session = repo.loadSession()
            if (session != null && session.tabs.isNotEmpty()) {
                restoreState = session
                for ((url, _) in session.tabs) createTab(url, false, false, deferSelect = true)
                val index = session.activeIndex.coerceIn(0, tabs.size - 1)
                restoreState = null
                selectTab(tabs[index])
                return
            }
        }
        val home = repo.settings.homepage.ifEmpty { UrlHelper.START_URL }
        createTab(home, false, true)
    }

    @Synchronized
    fun saveSession() {
        val saved = mutableListOf<Pair<String, String>>()
        var activeIndex = 0
        for (tab in tabs) {
            if (tab.privateMode) continue
            if (tab.id == activeTabId) activeIndex = saved.size
            val url = if (tab.url.isBlank()) UrlHelper.START_URL else tab.url
            saved.add(url to tab.title)
        }
        repo.saveSession(saved, activeIndex)
    }

    private fun scheduleSessionSave() {
        sessionRunnable?.let { main.removeCallbacks(it) }
        val runnable = Runnable { saveSession() }
        sessionRunnable = runnable
        main.postDelayed(runnable, 800)
    }

    fun shutdown() {
        heartbeatStarted = false
        main.removeCallbacks(heartbeatRunnable)
        heartbeatPending.clear()
        heartbeatSent.clear()
        heartbeatPong.clear()
        hangReported.clear()
        sessionRunnable?.let { main.removeCallbacks(it) }
        saveSession()
        closeActionPopup()
        stopExtensionHosts()
        for (tab in tabs) {
            clearTabExtensionContexts(tab)
            tab.view?.let { v ->
                try {
                    contentContainer?.removeView(v)
                } catch (_: Exception) {
                }
                try {
                    v.destroy()
                } catch (_: Exception) {
                }
            }
            tab.view = null
        }
        tabs.clear()
        viewToTab.clear()
        if (privateTabsUsed) {
            // WPEView 0.3.3 shares one website data store between contexts, so private-browsing
            // cleanup removes the cookies collected during the session.
            try {
                privateContext?.cookieManager?.removeAllCookies(null)
            } catch (_: Exception) {
            }
        }
        try {
            privateContext?.destroy()
        } catch (_: Exception) {
        }
        try {
            normalContext?.destroy()
        } catch (_: Exception) {
        }
        privateContext = null
        normalContext = null
    }

    // =======================================================================================
    // Tabs
    // =======================================================================================

    fun activeTab(): BrowserTab? = tabs.firstOrNull { it.id == activeTabId }

    fun tabById(id: Int): BrowserTab? = tabs.firstOrNull { it.id == id }

    private fun createTab(url: String, privateMode: Boolean, foreground: Boolean, deferSelect: Boolean = false): BrowserTab {
        val tab = BrowserTab(nextTabId++, privateMode)
        if (privateMode) privateTabsUsed = true
        val ctx = if (privateMode) privateCtx() else normal()
        val view = WPEView(ctx)
        applyUserAgent(view)
        tab.view = view
        view.setWPEViewClient(viewClient)
        view.setWPEChromeClient(chromeClient)
        viewToTab[view] = tab
        tabs.add(tab)
        if (foreground && !deferSelect && restoreState == null) {
            selectTab(tab)
        } else {
            listener?.onTabsChanged()
        }
        val target = url.ifEmpty { UrlHelper.START_URL }
        if (!UrlHelper.isStartUrl(target)) navigate(tab, target) else if (deferSelect) {
            tab.pendingStartLoad = true
        } else {
            loadStartPage(tab)
        }
        scheduleSessionSave()
        return tab
    }

    fun newTab() {
        createTab(UrlHelper.START_URL, false, true)
    }

    fun newPrivateTab() {
        createTab(UrlHelper.START_URL, true, true)
    }

    fun openInNewTab(url: String, privateMode: Boolean, foreground: Boolean = true): BrowserTab {
        return createTab(url, privateMode, foreground)
    }

    fun selectTab(tab: BrowserTab) {
        if (tabs.none { it.id == tab.id }) return
        val previous = activeTab()
        if (previous != null && previous.id != tab.id) {
            val container = contentContainer
            previous.view?.let { v ->
                try {
                    container?.removeView(v)
                } catch (_: Exception) {
                }
            }
        }
        activeTabId = tab.id
        resetHeartbeat(tab)
        val container = contentContainer
        val view = tab.view
        if (container != null && view != null && view.parent == null) {
            container.addView(view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        }
        view?.let { v ->
            v.requestFocus()
            if (v.canGoBack()) tab.canGoBack = true
            if (v.canGoForward()) tab.canGoForward = true
        }
        if (tab.pendingStartLoad) {
            tab.pendingStartLoad = false
            loadStartPage(tab)
        }
        listener?.onActiveTabChanged(tab)
        listener?.onTabsChanged()
        runtime?.let { rt ->
            val json = tabJson(tab)
            rt.tabEvent("tabs.onActivated", tab.id, null, json)
            flushOutbound()
        }
        scheduleSessionSave()
    }

    fun closeTab(tabId: Int) {
        val index = tabs.indexOfFirst { it.id == tabId }
        if (index < 0) return
        val tab = tabs[index]
        val wasActive = tab.id == activeTabId
        if (wasActive) {
            closeActionPopup()
            tab.view?.let { v ->
                try {
                    contentContainer?.removeView(v)
                } catch (_: Exception) {
                }
            }
        }
        val rt = runtime
        clearTabExtensionContexts(tab)
        rt?.tabRemoved(tab.id, tabJson(tab))
        flushOutbound()
        viewToTab.remove(tab.view)
        tab.view?.let { v ->
            try {
                v.destroy()
            } catch (_: Exception) {
            }
        }
        tab.view = null
        tabs.removeAt(index)
        if (!tab.privateMode && UrlHelper.isWebUrl(tab.url)) {
            closedTabs.add(Triple(tab.url, tab.title, tab.privateMode))
            if (closedTabs.size > 10) closedTabs.removeAt(0)
        }
        if (wasActive) {
            activeTabId = -1
            if (tabs.isEmpty()) {
                createTab(UrlHelper.START_URL, false, true)
                return
            }
            val next = tabs[index.coerceAtMost(tabs.size - 1)]
            selectTab(next)
        } else {
            listener?.onTabsChanged()
        }
        scheduleSessionSave()
    }

    fun closeActiveTab() {
        activeTab()?.let { closeTab(it.id) }
    }

    fun reopenClosedTab() {
        val entry = closedTabs.removeLastOrNull() ?: return
        createTab(entry.first, entry.third, true)
    }

    fun nextTab() {
        if (tabs.size < 2) return
        val index = tabs.indexOfFirst { it.id == activeTabId }
        selectTab(tabs[(index + 1) % tabs.size])
    }

    fun previousTab() {
        if (tabs.size < 2) return
        val index = tabs.indexOfFirst { it.id == activeTabId }
        selectTab(tabs[(index - 1 + tabs.size) % tabs.size])
    }

    fun tabJson(tab: BrowserTab): JSONObject {
        val index = tabs.indexOfFirst { it.id == tab.id }
        val active = tab.id == activeTabId
        val json = JSONObject()
        json.put("id", tab.id)
        json.put("windowId", 1)
        json.put("index", if (index < 0) 0 else index)
        json.put("active", active)
        json.put("highlighted", active)
        json.put("pinned", false)
        json.put("incognito", tab.privateMode)
        json.put("url", tab.url.ifEmpty { if (tab.startPage) UrlHelper.START_URL else "about:blank" })
        json.put("title", tab.displayTitle())
        json.put("status", if (tab.loading) "loading" else "complete")
        json.put("favIconUrl", "")
        json.put("selected", active)
        return json
    }

    // =======================================================================================
    // Navigation
    // =======================================================================================

    fun loadStartPage(tab: BrowserTab) {
        val view = tab.view ?: return
        tab.startPage = true
        tab.url = UrlHelper.START_URL
        tab.title = "Start Page"
        tab.loading = false
        tab.progress = 100
        tab.readerAvailable = false
        tab.readerActive = false
        tab.pageInjected = false
        tab.canGoBack = false
        tab.canGoForward = false
        clearTabExtensionContexts(tab)
        val html = StartPage.html(repo, favicons, tab.privateMode)
        view.loadHtml(html, null)
        listener?.onTabUpdated(tab)
        listener?.onTabsChanged()
    }

    fun navigate(tab: BrowserTab, rawUrl: String) {
        val view = tab.view ?: return
        val url = if (rawUrl.contains(" ")) rawUrl.replace(" ", "%20") else rawUrl
        if (UrlHelper.isStartUrl(url)) {
            loadStartPage(tab)
            return
        }
        tab.startPage = false
        tab.url = url
        tab.readerAvailable = false
        tab.readerActive = false
        tab.pageInjected = false
        tab.loading = true
        tab.progress = 5
        tab.title = UrlHelper.titleFromUrl(url)
        resetHeartbeat(tab)
        clearTabExtensionContexts(tab)
        view.loadUrl(url)
        listener?.onTabUpdated(tab)
        listener?.onTabsChanged()
        runtime?.let { rt ->
            val change = JSONObject()
            change.put("status", "loading")
            change.put("url", url)
            rt.tabEvent("tabs.onUpdated", tab.id, change, tabJson(tab))
            flushOutbound()
        }
    }

    /** Leaves fullscreen video (Back press or the app hiding the chrome). */
    fun exitCustomView() {
        val callback = customViewCallback
        customView = null
        customViewCallback = null
        try {
            callback?.onCustomViewHidden()
        } catch (_: Exception) {
        }
        listener?.onFullscreen(false, null)
    }

    /** Handles text submitted from the smart search field. */
    fun submitAddress(text: String) {
        val tab = activeTab() ?: return
        val url = UrlHelper.smartInput(text, repo.settings.searchEngine) ?: return
        navigate(tab, url)
    }

    fun goBack() {
        val tab = activeTab() ?: return
        if (tab.readerActive) {
            closeReader(tab)
            return
        }
        val view = tab.view ?: return
        if (view.canGoBack()) view.goBack()
    }

    fun goForward() {
        val tab = activeTab() ?: return
        val view = tab.view ?: return
        if (view.canGoForward()) view.goForward()
    }

    fun reload() {
        val tab = activeTab() ?: return
        if (tab.startPage || UrlHelper.isStartUrl(tab.url)) {
            loadStartPage(tab)
        } else {
            tab.view?.reload()
        }
    }

    fun stopOrReload() {
        val tab = activeTab() ?: return
        if (tab.loading) tab.view?.stopLoading() else reload()
    }

    fun home() {
        val tab = activeTab() ?: return
        val home = repo.settings.homepage.ifEmpty { UrlHelper.START_URL }
        navigate(tab, home)
    }

    fun shareUrl(): String = activeTab()?.let { tab ->
        if (tab.startPage || UrlHelper.isStartUrl(tab.url)) "https://webkit.org/" else tab.url
    } ?: ""

    // =======================================================================================
    // WPEView clients
    // =======================================================================================

    private val viewClient = object : WPEViewClient() {
        override fun onPageStarted(view: WPEView, url: String) {
            val tab = viewToTab[view]
            if (tab == null) return
            if (tab.startPage && (url.startsWith("about:") || url.startsWith("data:"))) {
                // loadHtml() reports about:blank; keep the Start Page identity.
                tab.loading = false
                return
            }
            if (url.startsWith("http://") || url.startsWith("https://")) tab.startPage = false
            tab.url = url
            tab.loading = true
            tab.progress = 5
            tab.canGoBack = view.canGoBack()
            tab.canGoForward = view.canGoForward()
            tab.readerActive = false
            tab.readerAvailable = false
            tab.pageInjected = false
            listener?.onTabUpdated(tab)
            listener?.onProgress(tab)
        }

        override fun onPageFinished(view: WPEView, url: String) {
            val tab = viewToTab[view]
            if (tab != null) {
                if (!tab.startPage && (url.startsWith("http://") || url.startsWith("https://"))) {
                    tab.url = url
                    tab.startPage = false
                }
                val reportedTitle = try {
                    view.title
                } catch (_: Exception) {
                    null
                }
                if (!reportedTitle.isNullOrBlank()) tab.title = reportedTitle
                if (tab.title.isBlank() || tab.title == UrlHelper.titleFromUrl(tab.url)) {
                    tab.title = if (tab.startPage) "Start Page" else UrlHelper.titleFromUrl(tab.url)
                }
                tab.loading = false
                tab.progress = 100
                tab.canGoBack = view.canGoBack()
                tab.canGoForward = view.canGoForward()
                if (UrlHelper.isWebUrl(tab.url)) {
                    repo.addHistory(tab.url, tab.title)
                    injectPageEnvironment(tab)
                    discoverFavicon(tab)
                }
                listener?.onTabUpdated(tab)
                listener?.onTabsChanged()
                runtime?.let { rt ->
                    val change = JSONObject()
                    change.put("status", "complete")
                    change.put("title", tab.title)
                    rt.tabEvent("tabs.onUpdated", tab.id, change, tabJson(tab))
                    flushOutbound()
                }
                listener?.onProgress(tab)
                scheduleSessionSave()
                return
            }
            // Extension background page or action popup finished loading.
            val key = extKeyByView[view]
            if (key != null) {
                readyKeys.add(key)
                flushReady(key)
            }
        }

        override fun onReceivedHttpError(view: WPEView, request: WPEResourceRequest, errorResponse: WPEResourceResponse) {
            val tab = viewToTab[view] ?: return
            if (errorResponse.statusCode >= 400 && request.url.toString().trimEnd('/') == tab.url.trimEnd('/')) {
                listener?.onStatus("HTTP ${errorResponse.statusCode}")
            }
        }

        override fun onReceivedSslError(view: WPEView, handler: WPEViewClient.SslErrorHandler, error: android.net.http.SslError) {
            val reason = when (error.primaryError) {
                android.net.http.SslError.SSL_EXPIRED -> "The certificate has expired."
                android.net.http.SslError.SSL_IDMISMATCH -> "The certificate is for a different host name."
                android.net.http.SslError.SSL_UNTRUSTED -> "The certificate is not trusted."
                android.net.http.SslError.SSL_NOTYETVALID -> "The certificate is not valid yet."
                android.net.http.SslError.SSL_DATE_INVALID -> "The certificate date is invalid."
                else -> "The certificate is not valid."
            }
            AlertDialog.Builder(activity)
                .setTitle("This Connection Is Not Private")
                .setMessage(error.url + "\n\n" + reason)
                .setPositiveButton("Continue") { _, _ -> handler.proceed() }
                .setNegativeButton("Cancel") { _, _ -> handler.cancel() }
                .setOnCancelListener { handler.cancel() }
                .show()
        }
    }

    private val chromeClient = object : WPEChromeClient {
        override fun onCloseWindow(view: WPEView) {
            val tab = viewToTab[view]
            if (tab != null) closeTab(tab.id) else if (view === popupView) closeActionPopup()
        }

        override fun onProgressChanged(view: WPEView, progress: Int) {
            val tab = viewToTab[view] ?: return
            tab.progress = progress
            listener?.onProgress(tab)
        }

        override fun onReceivedTitle(view: WPEView, title: String) {
            val tab = viewToTab[view] ?: return
            if (title.isNotBlank() && tab.title != title) {
                tab.title = title
                listener?.onTabUpdated(tab)
                listener?.onTabsChanged()
            }
        }

        override fun onShowCustomView(view: View, callback: WPEChromeClient.CustomViewCallback) {
            if (customView != null) {
                callback.onCustomViewHidden()
                return
            }
            customView = view
            customViewCallback = callback
            listener?.onFullscreen(true, view)
        }

        override fun onHideCustomView() {
            if (customView == null) return
            customView = null
            customViewCallback = null
            listener?.onFullscreen(false, null)
        }

        override fun onJsAlert(view: WPEView, url: String, message: String, result: WPEJsResult): Boolean {
            main.post {
                val builder = AlertDialog.Builder(activity)
                    .setTitle(UrlHelper.hostOf(url).ifEmpty { "JavaScript" })
                    .setMessage(message)
                    .setPositiveButton("OK") { _, _ -> result.confirm() }
                    .setOnCancelListener { result.confirm() }
                try {
                    builder.show()
                } catch (_: Exception) {
                    result.confirm()
                }
            }
            return true
        }

        override fun onJsConfirm(view: WPEView, url: String, message: String, result: WPEJsResult): Boolean {
            main.post {
                try {
                    AlertDialog.Builder(activity)
                        .setTitle(UrlHelper.hostOf(url).ifEmpty { "JavaScript" })
                        .setMessage(message)
                        .setPositiveButton("OK") { _, _ -> result.confirm() }
                        .setNegativeButton("Cancel") { _, _ -> result.cancel() }
                        .setOnCancelListener { result.cancel() }
                        .show()
                } catch (_: Exception) {
                    result.cancel()
                }
            }
            return true
        }

        override fun onJsPrompt(view: WPEView, url: String, message: String, defaultValue: String, result: WPEJsPromptResult): Boolean {
            if (message.startsWith("__safariExt__")) {
                handleExtensionEnvelope(view, message.substring("__safariExt__".length))
                result.confirm("")
                return true
            }
            if (message.startsWith("__wb")) {
                val reply = handleBridgePrompt(view, message)
                result.confirm(reply)
                return true
            }
            main.post {
                try {
                    val input = EditText(activity)
                    input.inputType = InputType.TYPE_CLASS_TEXT
                    input.setText(defaultValue)
                    input.setSelection(input.text.length)
                    AlertDialog.Builder(activity)
                        .setTitle(UrlHelper.hostOf(url).ifEmpty { "JavaScript" })
                        .setMessage(message)
                        .setView(input)
                        .setPositiveButton("OK") { _: DialogInterface, _: Int -> result.confirm(input.text.toString()) }
                        .setNegativeButton("Cancel") { _, _ -> result.cancel() }
                        .setOnCancelListener { result.cancel() }
                        .show()
                } catch (_: Exception) {
                    result.cancel()
                }
            }
            return true
        }

        override fun onJsBeforeUnload(view: WPEView, url: String, message: String, result: WPEJsResult): Boolean {
            main.post {
                try {
                    AlertDialog.Builder(activity)
                        .setTitle(UrlHelper.hostOf(url).ifEmpty { "Leave site?" })
                        .setMessage("Leave site?\nChanges you made may not be saved.")
                        .setPositiveButton("Leave") { _, _ -> result.confirm() }
                        .setNegativeButton("Stay") { _, _ -> result.cancel() }
                        .setOnCancelListener { result.cancel() }
                        .show()
                } catch (_: Exception) {
                    result.cancel()
                }
            }
            return true
        }
    }

    // =======================================================================================
    // In-page environment
    // =======================================================================================

    private fun decodeJsResult(value: String?): String? {
        if (value == null) return null
        val trimmed = value.trim()
        if (trimmed.isEmpty() || trimmed == "null" || trimmed == "undefined") return null
        return try {
            when (val parsed = JSONTokener(trimmed).nextValue()) {
                is String -> parsed
                is JSONObject -> parsed.toString()
                is JSONArray -> parsed.toString()
                JSONObject.NULL -> null
                else -> parsed.toString()
            }
        } catch (_: Exception) {
            trimmed
        }
    }

    private fun injectPageEnvironment(tab: BrowserTab) {
        val view = tab.view ?: return
        val url = tab.url
        if (!UrlHelper.isWebUrl(url)) return
        tab.pageInjected = true

        if (repo.settings.enableContentBlocker) {
            val script = blocker.scriptForPage(url)
            if (script.isNotEmpty()) evaluate(view, script)
        }
        if (tab.zoomPercent != 100) evaluate(view, "document.documentElement.style.zoom='${tab.zoomPercent / 100.0}';")
        if (findJs.isNotEmpty()) evaluate(view, findJs)
        if (readerJs.isNotEmpty()) evaluate(view, readerJs)
        if (autofillJs.isNotEmpty()) evaluate(view, autofillJs)
        evaluate(view, pageBridgeJs)

        injectContentScripts(tab)

        // Reader availability check runs after reader.js is in place.
        view.evaluateJavascript("window.__safariReader ? window.__safariReader.check() : ''") { value ->
            val json = decodeJsResult(value) ?: return@evaluateJavascript
            try {
                val o = JSONObject(json)
                tab.readerAvailable = o.optBoolean("available", false)
                if (!tab.readerAvailable) tab.readerActive = false
            } catch (_: Exception) {
            }
            main.post { listener?.onReaderStateChanged(tab) }
        }
    }

    private fun evaluate(view: WPEView, script: String) {
        try {
            view.evaluateJavascript(script, null)
        } catch (_: Exception) {
        }
    }

    /**
     * Injected at page load finish on web pages. Because WPEView 0.3.3 has no document-start user
     * script API, this runs after the page's own scripts:
     *  - window.open and target=_blank clicks are routed through the popup-blocker bridge,
     *  - links with a download attribute or common file extensions go to the download manager,
     *  - hover (mouse) and long-press (touch) on links report the destination to the status bar.
     */
    private val pageBridgeJs: String = """
(function () {
  if (window.__wbBridgeInstalled) return;
  window.__wbBridgeInstalled = true;
  function send(msg) { try { return window.prompt(msg); } catch (e) { return null; } }
  function abs(u) { try { return new URL(u, location.href).href; } catch (e) { return u || ''; } }
  try {
    window.open = function (url) {
      var u = url ? abs(String(url)) : '';
      if (u) send('__wbPopup__' + JSON.stringify({ url: u, gesture: false }));
      return null;
    };
  } catch (e) {}
  var DOWNLOAD_RE = /\.(pdf|zip|rar|7z|tar|gz|tgz|bz2|xz|dmg|apk|ipa|exe|msi|iso|txt|csv|rtf|docx?|xlsx?|pptx?|odt|epub|mp3|m4a|wav|flac|mp4|mkv|mov|webm|avi|jpg|jpeg|png|gif|webp|svg|ics)(\?|#|$)/i;
  document.addEventListener('click', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a[href]') : null;
    if (!a) return;
    var href = a.href || '';
    if (!/^https?:/i.test(href)) return;
    if (a.hasAttribute('download') || DOWNLOAD_RE.test(href)) {
      e.preventDefault();
      e.stopPropagation();
      send('__wbDownload__' + JSON.stringify({ url: href, filename: a.getAttribute('download') || '', cookie: document.cookie || '', referer: location.href, userAgent: navigator.userAgent || '' }));
      return;
    }
    if (a.target === '_blank') {
      e.preventDefault();
      e.stopPropagation();
      send('__wbPopup__' + JSON.stringify({ url: href, gesture: true }));
    }
  }, true);
  function preview(href) { send('__wbStatus__' + (href || '')); }
  document.addEventListener('mouseover', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a[href]') : null;
    preview(a ? a.href : '');
  }, true);
  document.addEventListener('mouseout', function (e) {
    if (e.target && e.target.closest && e.target.closest('a[href]')) preview('');
  }, true);
  var touchTimer = null;
  document.addEventListener('touchstart', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a[href]') : null;
    if (!a) return;
    touchTimer = setTimeout(function () {
      preview(a.href);
      setTimeout(function () { preview(''); }, 3000);
    }, 450);
  }, true);
  function cancelTouch() { if (touchTimer) { clearTimeout(touchTimer); touchTimer = null; } }
  document.addEventListener('touchend', cancelTouch, true);
  document.addEventListener('touchmove', cancelTouch, true);
  document.addEventListener('touchcancel', cancelTouch, true);
})();
""".trimIndent()

    private fun handleBridgePrompt(view: WPEView, message: String): String {
        return when {
            message.startsWith("__wbStatus__") -> {
                val url = message.substring("__wbStatus__".length)
                main.post { listener?.onLinkPreview(url) }
                ""
            }
            message.startsWith("__wbOpen__") -> {
                val json = message.substring("__wbOpen__".length)
                main.post { handleOpenAction(view, json) }
                "ok"
            }
            message.startsWith("__wbPopup__") -> {
                val json = message.substring("__wbPopup__".length)
                try {
                    val o = JSONObject(json)
                    val url = o.optString("url", "")
                    val gesture = o.optBoolean("gesture", false)
                    main.post { handlePopupRequest(url, gesture) }
                } catch (_: Exception) {
                }
                "ok"
            }
            message.startsWith("__wbDownload__") -> {
                val json = message.substring("__wbDownload__".length)
                try {
                    val o = JSONObject(json)
                    val url = o.optString("url", "")
                    val filename = o.optString("filename", "")
                    val mime = o.optString("mime", "")
                    val cookie = o.optString("cookie", "")
                    val referer = o.optString("referer", "")
                    val ua = o.optString("userAgent", "")
                    // Downloads run asynchronously; the prompt only queues the work.
                    main.post {
                        downloads.start(url, filename, mime, cookie, referer, ua)
                        listener?.onStatus("Starting download…")
                    }
                } catch (_: Exception) {
                }
                "ok"
            }
            else -> ""
        }
    }

    private fun handleOpenAction(view: WPEView, json: String) {
        val o = try {
            JSONObject(json)
        } catch (_: Exception) {
            return
        }
        val action = o.optString("action", "")
        val url = o.optString("url", "")
        when (action) {
            "history" -> listener?.openScreen("history")
            "bookmarks" -> listener?.openScreen("bookmarks")
            "reading" -> listener?.openScreen("reading")
            "downloads" -> listener?.openScreen("downloads")
            "settings" -> listener?.openScreen("settings")
            "private" -> newPrivateTab()
            else -> {
                if (url.isNotEmpty()) {
                    val tab = viewToTab[view]
                    if (tab != null) navigate(tab, url) else openInNewTab(url, false, true)
                }
            }
        }
    }

    private fun handlePopupRequest(url: String, gesture: Boolean) {
        if (!UrlHelper.isWebUrl(url)) return
        if (repo.settings.blockPopups && !gesture) {
            listener?.onPopupBlocked(url)
            return
        }
        val current = activeTab()
        openInNewTab(url, current?.privateMode ?: false, true)
    }

    // =======================================================================================
    // Find, Reader, AutoFill, Zoom
    // =======================================================================================

    fun find(query: String, forward: Boolean): Boolean {
        val tab = activeTab() ?: return false
        val view = tab.view ?: return false
        if (tab.startPage || !tab.pageInjected || query.isEmpty()) {
            if (query.isEmpty()) {
                view.evaluateJavascript("window.__safariFindClear && window.__safariFindClear()", null)
                listener?.onFindResult(0, -1)
            } else {
                listener?.onFindResult(0, -1)
            }
            return false
        }
        tab.findQuery = query
        val script = "window.__safariFind ? window.__safariFind(" + ContentBlocker.jsString(query) + "," + (if (forward) "true" else "false") + ",false) : ''"
        view.evaluateJavascript(script) { value ->
            val json = decodeJsResult(value) ?: return@evaluateJavascript
            try {
                val o = JSONObject(json)
                val count = o.optInt("count", 0)
                val index = o.optInt("index", -1)
                main.post { listener?.onFindResult(count, index) }
            } catch (_: Exception) {
            }
        }
        return true
    }

    fun clearFind() {
        val view = activeTab()?.view ?: return
        evaluate(view, "window.__safariFindClear && window.__safariFindClear()")
    }

    fun toggleReader() {
        val tab = activeTab() ?: return
        val view = tab.view ?: return
        if (tab.readerActive) {
            closeReader(tab)
            return
        }
        if (!tab.readerAvailable) {
            listener?.onStatus("Reader is not available on this page")
            return
        }
        view.evaluateJavascript("window.__safariReader ? window.__safariReader.open('light',100) : ''") { value ->
            val json = decodeJsResult(value) ?: return@evaluateJavascript
            var ok = false
            var reason = "Reader is not available on this page"
            try {
                val o = JSONObject(json)
                ok = o.optBoolean("ok", false)
                reason = o.optString("reason", reason)
            } catch (_: Exception) {
            }
            tab.readerActive = ok
            main.post {
                listener?.onReaderStateChanged(tab)
                if (!ok) listener?.onStatus(reason)
            }
        }
    }

    private fun closeReader(tab: BrowserTab) {
        val view = tab.view ?: return
        evaluate(view, "window.__safariReader && window.__safariReader.close()")
        tab.readerActive = false
        listener?.onReaderStateChanged(tab)
    }

    fun autofill() {
        val tab = activeTab() ?: return
        val view = tab.view ?: return
        if (!repo.settings.enableAutofill) {
            listener?.onStatus("AutoFill is off in Settings")
            return
        }
        if (!repo.hasAutofillProfile()) {
            listener?.onStatus("Add an AutoFill profile in Settings first")
            return
        }
        if (tab.startPage || !tab.pageInjected) {
            listener?.onStatus("AutoFill works on web forms")
            return
        }
        val profile = repo.autofillProfileJson()
        view.evaluateJavascript("window.__safariAutofill ? window.__safariAutofill.fill($profile) : ''") { value ->
            val json = decodeJsResult(value) ?: return@evaluateJavascript
            var count = 0
            try {
                count = JSONObject(json).optInt("count", 0)
            } catch (_: Exception) {
            }
            main.post {
                listener?.onStatus(if (count > 0) "Filled $count form ${if (count == 1) "field" else "fields"}" else "No empty form fields found")
            }
        }
    }

    fun zoomIn() = applyZoom((activeTab()?.zoomPercent ?: 100) + 10)

    fun zoomOut() = applyZoom((activeTab()?.zoomPercent ?: 100) - 10)

    fun zoomReset() = applyZoom(100)

    private fun applyZoom(percent: Int) {
        val tab = activeTab() ?: return
        tab.zoomPercent = percent.coerceIn(50, 300)
        val view = tab.view ?: return
        if (!tab.startPage) evaluate(view, "document.documentElement.style.zoom='${tab.zoomPercent / 100.0}';")
        listener?.onStatus("Zoom ${tab.zoomPercent}%")
    }

    // =======================================================================================
    // Bookmarks / reading list
    // =======================================================================================

    fun addBookmarkForActiveTab() {
        val tab = activeTab() ?: return
        if (tab.startPage || !UrlHelper.isWebUrl(tab.url)) {
            listener?.onStatus("Open a web page to add a bookmark")
            return
        }
        val existing = repo.bookmarks.firstOrNull { it.url == tab.url }
        if (existing != null) {
            repo.removeBookmark(existing.id)
            listener?.onStatus("Bookmark removed")
            listener?.onTabsChanged()
            return
        }
        repo.addBookmark(tab.url, tab.displayTitle(), "bar")
        listener?.onStatus("Bookmark added")
        listener?.onTabsChanged()
    }

    fun addReadingListForActiveTab(excerpt: String = "") {
        val tab = activeTab() ?: return
        if (tab.startPage || !UrlHelper.isWebUrl(tab.url)) {
            listener?.onStatus("Open a web article to add it to the Reading List")
            return
        }
        if (repo.readingList.any { it.url == tab.url }) {
            listener?.onStatus("Already in the Reading List")
            return
        }
        repo.addReadingItem(tab.url, tab.displayTitle(), excerpt)
        listener?.onStatus("Added to the Reading List")
    }

    fun isActiveBookmarked(): Boolean {
        val tab = activeTab() ?: return false
        return repo.bookmarks.any { it.url == tab.url }
    }

    // =======================================================================================
    // Favicons
    // =======================================================================================

    private fun discoverFavicon(tab: BrowserTab) {
        val view = tab.view ?: return
        if (!UrlHelper.isWebUrl(tab.url)) return
        val url = tab.url
        val script = """
(function () {
  var icons = [];
  function add(href) {
    if (!href) return;
    try {
      var abs = new URL(href, document.baseURI).href;
      if (!/^https?:|^data:/i.test(abs)) return;
      if (abs.length > 200000) return;
      if (icons.indexOf(abs) < 0) icons.push(abs);
    } catch (e) {}
  }
  var links = document.querySelectorAll('link[rel~="icon"], link[rel="shortcut icon"], link[rel="apple-touch-icon"], link[rel="apple-touch-icon-precomposed"], link[rel="mask-icon"]');
  var large = [], other = [];
  for (var i = 0; i < links.length; i++) {
    var rel = String(links[i].getAttribute('rel') || '').toLowerCase();
    var sizes = String(links[i].getAttribute('sizes') || '');
    var href = links[i].getAttribute('href');
    if (rel.indexOf('mask-icon') >= 0) continue;
    if (/%s/i.test(href || '')) continue;
    if (/(^|\s)(32x32|48x48|64x64|96x96|128x128|180x180|192x192)(\s|$)/i.test(sizes)) large.push(href); else other.push(href);
  }
  for (var a = 0; a < large.length; a++) add(large[a]);
  for (var b = 0; b < other.length; b++) add(other[b]);
  if (location.protocol === 'http:' || location.protocol === 'https:') add(location.origin + '/favicon.ico');
  return JSON.stringify({ icons: icons.slice(0, 6) });
})();
""".trimIndent()
        view.evaluateJavascript(script) { value ->
            val json = decodeJsResult(value) ?: return@evaluateJavascript
            val candidates = mutableListOf<String>()
            try {
                val arr = JSONObject(json).optJSONArray("icons")
                if (arr != null) for (i in 0 until arr.length()) candidates.add(arr.optString(i, ""))
            } catch (_: Exception) {
            }
            favicons.fetch(url, candidates) { key ->
                main.post {
                    if (tab.url == url || favicons.keyForHost(tab.url) == key) {
                        tab.faviconKey = key
                        listener?.onTabUpdated(tab)
                        listener?.onTabsChanged()
                    }
                }
            }
        }
    }

    // =======================================================================================
    // Manifest V2 extensions
    // =======================================================================================

    // =======================================================================================
    // Settings live sync, user agent and hang detection
    // =======================================================================================

    private fun applyUserAgent(view: WPEView) {
        val ua = repo.settings.customUserAgent.trim()
        try {
            view.getSettings().setUserAgentString(if (ua.isEmpty()) null else ua)
        } catch (_: Exception) {
        }
    }

    private fun applyUserAgentToViews() {
        val seen = java.util.Collections.newSetFromMap(IdentityHashMap<WPEView, Boolean>())
        for (tab in tabs) tab.view?.let { if (seen.add(it)) applyUserAgent(it) }
        for (v in backgroundViews.values) if (seen.add(v)) applyUserAgent(v)
        popupView?.let { if (seen.add(it)) applyUserAgent(it) }
    }

    /** Applies changed settings (custom user agent, content blocker) to open tabs without restarting the app. */
    fun syncSettings() {
        val sig = repo.settings.customUserAgent.trim() + "|" + repo.settings.enableContentBlocker
        val previous = appliedSettingsSignature
        appliedSettingsSignature = sig
        if (previous == null) {
            applyUserAgentToViews()
            return
        }
        if (previous == sig) return
        applyUserAgentToViews()
        for (tab in tabs) {
            if (tab.startPage || UrlHelper.isStartUrl(tab.url)) continue
            if (UrlHelper.isWebUrl(tab.url)) {
                try {
                    tab.view?.reload()
                } catch (_: Exception) {
                }
            }
        }
        resetHeartbeat(activeTab() ?: return)
    }

    private fun startHeartbeat() {
        if (heartbeatStarted) return
        heartbeatStarted = true
        main.postDelayed(heartbeatRunnable, 3000)
    }

    private fun resetHeartbeat(tab: BrowserTab) {
        val id = tab.id
        heartbeatPending.remove(id)
        heartbeatSent.remove(id)
        heartbeatPong[id] = SystemClock.uptimeMillis()
        hangReported.remove(id)
    }

    /**
     * Watches the active tab's main thread with a JavaScript ping. A frozen page stops answering
     * even if the native view still scrolls; the UI then offers a non-modal reload that recreates
     * the WPEView so the hung web process is dropped.
     */
    private fun checkActiveTabResponsiveness() {
        val tab = activeTab() ?: return
        val view = tab.view ?: return
        if (tab.startPage || UrlHelper.isStartUrl(tab.url) || tab.loading || tab.readerActive) {
            resetHeartbeat(tab)
            return
        }
        val id = tab.id
        val now = SystemClock.uptimeMillis()
        if (heartbeatPending.contains(id)) {
            if (now - (heartbeatSent[id] ?: now) >= 12000L) {
                if (hangReported.add(id)) listener?.onPageUnresponsive(tab)
            }
            return
        }
        val last = heartbeatPong[id] ?: now.also { heartbeatPong[id] = now }
        if (now - last >= 2000L) {
            heartbeatPending.add(id)
            heartbeatSent[id] = now
            try {
                view.evaluateJavascript("(function(){return 1;})()") { _ ->
                    main.post {
                        val current = tabById(id) ?: return@post
                        if (current.view !== view) return@post
                        heartbeatPending.remove(id)
                        heartbeatSent.remove(id)
                        heartbeatPong[id] = SystemClock.uptimeMillis()
                        hangReported.remove(id)
                    }
                }
            } catch (_: Exception) {
                heartbeatPending.remove(id)
            }
        }
    }

    /** Drops the current WPEView of a tab and reloads its URL in a fresh view. */
    fun recoverTab(tab: BrowserTab) {
        if (tabs.none { it.id == tab.id }) return
        val url = if (tab.startPage || UrlHelper.isStartUrl(tab.url)) {
            UrlHelper.START_URL
        } else {
            tab.url.ifEmpty { UrlHelper.START_URL }
        }
        val old = tab.view
        val ctx = if (tab.privateMode) privateCtx() else normal()
        val view = WPEView(ctx)
        applyUserAgent(view)
        view.setWPEViewClient(viewClient)
        view.setWPEChromeClient(chromeClient)
        tab.view = view
        if (old != null) {
            viewToTab.remove(old)
            try {
                contentContainer?.removeView(old)
            } catch (_: Exception) {
            }
            try {
                old.destroy()
            } catch (_: Exception) {
            }
        }
        viewToTab[view] = tab
        tab.loading = false
        tab.progress = 0
        tab.startPage = UrlHelper.isStartUrl(url)
        tab.pageInjected = false
        resetHeartbeat(tab)
        if (tab.id == activeTabId) {
            val container = contentContainer
            if (container != null && view.parent == null) {
                container.addView(view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
            }
            view.requestFocus()
        }
        if (UrlHelper.isStartUrl(url)) loadStartPage(tab) else navigate(tab, url)
        listener?.onTabUpdated(tab)
        listener?.onTabsChanged()
    }

    private fun extensionSignature(): String {
        if (!repo.settings.enableExtensions) return "off"
        extensions.loadAll()
        val list = extensions.list().filter { it.enabled }.joinToString(";") { it.id + ":" + it.manifest.version }
        return "on:" + list
    }

    /** Reloads extension background pages when the enabled extension set changed. */
    fun syncExtensions() {
        val sig = extensionSignature()
        if (sig == runningExtensionSignature) return
        stopExtensionHosts()
        startExtensionHosts()
        listener?.onExtensionsChanged()
    }

    private fun startExtensionHosts() {
        stopExtensionHosts()
        runningExtensionSignature = extensionSignature()
        if (!repo.settings.enableExtensions) return
        val rt = Mv2Runtime(extensions, File(activity.filesDir, "extension-runtime.json")) { op, args, extId -> extensionHostCall(op, args, extId) }
        runtime = rt
        for (record in extensions.list()) {
            if (!record.enabled) continue
            val manifest = record.manifest
            if (!manifest.hasBackground()) continue
            val bgRel = manifest.backgroundPage.ifEmpty { "_generated_background_page.html" }
            val bgUrl = "safari-ext://${manifest.id}/$bgRel"
            val reply = ExtensionPages.serveSchemeRequest(extensions, bgUrl, -1, shimJs, polyfillJs)
            if (!reply.found || !reply.isHtml) continue
            val bgView = WPEView(normal(), true)
            applyUserAgent(bgView)
            bgView.setWPEViewClient(viewClient)
            bgView.setWPEChromeClient(chromeClient)
            val key = manifest.id + "|bg"
            extKeyByView[bgView] = key
            contextViews[key] = bgView
            backgroundViews[manifest.id] = bgView
            rt.registerContext(manifest.id, "bg", -1, "background", bgUrl)
            bgView.loadHtml(reply.body, null)
            // Headless views may not deliver onPageFinished on every WPE build; make sure queued
            // onInstalled/onStartup events are delivered once the page had time to parse.
            main.postDelayed({
                if (runtime != null && contextViews[key] === bgView && readyKeys.add(key)) flushReady(key)
            }, 1500)
        }
        for (tab in tabs) {
            if (UrlHelper.isWebUrl(tab.url)) injectContentScripts(tab)
        }
        flushOutbound()
    }

    private fun stopExtensionHosts() {
        closeActionPopup()
        runtime?.reset()
        runtime = null
        for ((_, v) in backgroundViews) {
            try {
                v.destroy()
            } catch (_: Exception) {
            }
        }
        backgroundViews.clear()
        contextViews.clear()
        extKeyByView.clear()
        readyKeys.clear()
        deferredOutbound.clear()
        runningExtensionSignature = ""
    }

    private fun clearTabExtensionContexts(tab: BrowserTab) {
        val rt = runtime
        for (key in tab.extContextKeys) {
            val split = key.indexOf('|')
            if (split > 0) {
                val extId = key.substring(0, split)
                val ctxId = key.substring(split + 1)
                rt?.unregisterContext(extId, ctxId)
            }
            contextViews.remove(key)
            readyKeys.remove(key)
            deferredOutbound.remove(key)
        }
        tab.extContextKeys.clear()
    }

    /**
     * Injects content scripts for all stages in manifest order. WPEView 0.3.3 has no user script
     * API, so document_start and document_end scripts run after the page finished loading; the
     * injected code is the same shim/bootstrap bundle the desktop build uses.
     */
    private fun injectContentScripts(tab: BrowserTab) {
        if (!repo.settings.enableExtensions) return
        val rt = runtime ?: return
        val view = tab.view ?: return
        if (!UrlHelper.isWebUrl(tab.url)) return
        clearTabExtensionContexts(tab)
        for (stage in listOf("document_start", "document_end", "document_idle")) {
            val plan = ExtensionPages.contentScriptInjections(extensions, tab.url, tab.id, stage, shimJs, polyfillJs)
            for (injection in plan) {
                rt.registerContext(injection.extensionId, injection.contextId, tab.id, "content", tab.url)
                val key = injection.extensionId + "|" + injection.contextId
                contextViews[key] = view
                readyKeys.add(key)
                tab.extContextKeys.add(key)
                evaluate(view, injection.js)
            }
        }
        flushOutbound()
    }

    private fun flushOutbound() {
        val rt = runtime ?: return
        for (out in rt.takeOutbound()) {
            val key = out.extensionId + "|" + out.contextId
            val view = contextViews[key] ?: continue
            if (!readyKeys.contains(key)) {
                deferredOutbound.getOrPut(key) { mutableListOf() }.add(out.js)
                continue
            }
            evaluate(view, out.js)
        }
    }

    private fun flushReady(key: String) {
        val list = deferredOutbound.remove(key) ?: return
        val view = contextViews[key] ?: return
        for (js in list) evaluate(view, js)
    }

    /**
     * Called synchronously from onJsPrompt for the "__safariExt__" bridge. The request is handled
     * by [Mv2Runtime]; direct answers are delivered to the page asynchronously through
     * window.__safariExtDeliver with {pendingId, ok, result|error}, exactly like the desktop
     * WebKitGTK message handler. Deferred answers (runtime.sendMessage / tabs.sendMessage) arrive
     * later through the outbound queue.
     */
    private fun handleExtensionEnvelope(view: WPEView, envelopeJson: String) {
        val rt = runtime ?: return
        if (!repo.settings.enableExtensions) return
        val env = try {
            JSONObject(envelopeJson)
        } catch (_: Exception) {
            return
        }
        val extId = env.optString("ext", "")
        val ctxId = env.optString("ctx", "")
        if (extId.isEmpty() || ctxId.isEmpty()) return
        val request = env.optJSONObject("req") ?: env
        val reply = rt.handleRequest(extId, ctxId, request.toString())
        if (reply.isNotEmpty()) {
            val converted = toTransportReply(reply)
            if (converted != null) {
                val js = "window.__safariExtDeliver && window.__safariExtDeliver(" + ContentBlocker.jsString(ctxId) +
                    ",JSON.parse(" + ContentBlocker.jsString(converted) + "));"
                main.post { evaluate(view, js) }
            }
        }
        flushOutbound()
        main.post { listener?.onExtensionsChanged() }
    }

    /** {id, ok, result|error} -> {pendingId, ok, result|error} (the shape shim.js expects). */
    private fun toTransportReply(reply: String): String? {
        return try {
            val response = JSONObject(reply)
            if (!response.has("id")) return null
            val out = JSONObject()
            out.put("pendingId", response.opt("id"))
            out.put("ok", if (response.has("ok")) response.optBoolean("ok", true) else true)
            if (response.has("result")) out.put("result", response.opt("result"))
            if (response.has("error")) out.put("error", response.optString("error", ""))
            out.toString()
        } catch (_: Exception) {
            null
        }
    }

    private fun extensionHostCall(operation: String, args: JSONObject, extensionId: String): Any? {
        val rt = runtime
        return when (operation) {
            "tabs.query" -> {
                val arr = JSONArray()
                for (t in tabs) arr.put(tabJson(t))
                arr
            }
            "tabs.get" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                tabJson(tab)
            }
            "tabs.create", "windows.create" -> {
                val url = args.optString("url", "").ifEmpty { UrlHelper.START_URL }
                val foreground = if (args.has("active")) args.optBoolean("active", true) else true
                val tab = BrowserTab(nextTabId++, false)
                val view = WPEView(normal())
                applyUserAgent(view)
                tab.view = view
                view.setWPEViewClient(viewClient)
                view.setWPEChromeClient(chromeClient)
                viewToTab[view] = tab
                tabs.add(tab)
                tab.url = url
                tab.title = UrlHelper.titleFromUrl(url)
                main.post {
                    if (foreground) {
                        selectTab(tab)
                    } else {
                        listener?.onTabsChanged()
                    }
                    if (UrlHelper.isStartUrl(url)) loadStartPage(tab) else navigate(tab, url)
                    rt?.let { r ->
                        r.tabEvent("tabs.onCreated", tab.id, null, tabJson(tab))
                        flushOutbound()
                    }
                }
                tabJson(tab)
            }
            "tabs.update" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                val props = args.optJSONObject("props") ?: args
                val url = props.optString("url", "")
                val active = props.optBoolean("active", false)
                main.post {
                    if (url.isNotEmpty()) navigate(tab, url)
                    if (active && tab.id != activeTabId) selectTab(tab)
                    rt?.let { r ->
                        val change = JSONObject()
                        if (url.isNotEmpty()) change.put("url", url)
                        if (change.length() > 0) r.tabEvent("tabs.onUpdated", tab.id, change, tabJson(tab))
                        flushOutbound()
                    }
                }
                tabJson(tab)
            }
            "tabs.remove" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                main.post { closeTab(tab.id) }
                null
            }
            "tabs.reload" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                main.post { tab.view?.reload() }
                null
            }
            "tabs.executeScript" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                val code = args.optString("code", "")
                if (code.isNotEmpty()) tab.view?.let { evaluate(it, code) }
                null
            }
            "tabs.insertCSS" -> {
                val tab = tabById(args.optInt("tabId", -1)) ?: return null
                val code = args.optString("code", "")
                if (code.isNotEmpty()) {
                    val js = "(function(){var s=document.createElement('style');s.setAttribute('safari-ext-css','1');s.textContent=" +
                        ContentBlocker.jsString(code) + ";(document.head||document.documentElement).appendChild(s);})();"
                    tab.view?.let { evaluate(it, js) }
                }
                null
            }
            else -> null
        }
    }

    /** Extension action buttons: badge text, title and popup path for the overflow menu. */
    fun extensionButtons(): List<ExtensionButton> {
        if (!repo.settings.enableExtensions) return emptyList()
        val rt = runtime ?: return emptyList()
        val out = mutableListOf<ExtensionButton>()
        for (record in extensions.list()) {
            if (!record.enabled) continue
            val raw = record.manifest.raw
            if (!raw.has("browser_action") && !raw.has("page_action")) continue
            val state = rt.actionState(record.manifest.id)
            val title = state.optString("title", "").ifEmpty {
                record.manifest.defaultTitle.ifEmpty { record.manifest.name }
            }
            out.add(ExtensionButton(record.manifest.id, title, state.optString("badgeText", "")))
        }
        return out
    }

    data class ExtensionButton(val id: String, val title: String, val badge: String)

    fun onExtensionButtonClicked(extId: String) {
        openActionPopup(extId)
    }

    private fun activeTabIdOrMinusOne(): Int = activeTab()?.id ?: -1

    fun openActionPopup(extId: String) {
        val rt = runtime ?: return
        val manifest = extensions.enabledManifest(extId) ?: return
        val state = rt.actionState(extId)
        val popupRel = state.optString("popup", "").ifEmpty { manifest.popup }
        if (popupRel.isEmpty()) {
            rt.actionClicked(extId, activeTab()?.let { tabJson(it) } ?: JSONObject())
            flushOutbound()
            return
        }
        val popupUrl = "safari-ext://$extId/$popupRel"
        val reply = ExtensionPages.serveSchemeRequest(extensions, popupUrl, activeTabIdOrMinusOne(), shimJs, polyfillJs)
        if (!reply.found || !reply.isHtml) return
        closeActionPopup()
        val dialog = android.app.Dialog(activity)
        dialog.setContentView(R.layout.dialog_extension_popup)
        val container = dialog.findViewById<FrameLayout>(R.id.popupContainer)
        val popup = WPEView(activity)
        applyUserAgent(popup)
        popup.setWPEViewClient(viewClient)
        popup.setWPEChromeClient(chromeClient)
        val key = extId + "|page"
        extKeyByView[popup] = key
        contextViews[key] = popup
        popupDialog = dialog
        popupView = popup
        popupExtId = extId
        rt.registerContext(extId, "page", activeTabIdOrMinusOne(), "page", popupUrl)
        container.addView(popup, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        dialog.setOnDismissListener { cleanupPopup(dialog) }
        dialog.show()
        popup.loadHtml(reply.body, null)
        main.postDelayed({
            if (popupView === popup && readyKeys.add(key)) flushReady(key)
        }, 1200)
    }

    private fun cleanupPopup(dialog: android.app.Dialog) {
        if (popupDialog !== dialog) return
        val extId = popupExtId
        val view = popupView
        popupDialog = null
        popupView = null
        popupExtId = null
        if (extId != null) {
            runtime?.unregisterContext(extId, "page")
            val key = extId + "|page"
            contextViews.remove(key)
            extViewCleanup(view)
            readyKeys.remove(key)
            deferredOutbound.remove(key)
            flushOutbound()
        }
        if (view != null) {
            try {
                (view.parent as? ViewGroup)?.removeView(view)
            } catch (_: Exception) {
            }
            try {
                view.destroy()
            } catch (_: Exception) {
            }
        }
    }

    private fun extViewCleanup(view: WPEView?) {
        if (view == null) return
        extKeyByView.remove(view)
    }

    private fun closeActionPopup() {
        val dialog = popupDialog ?: return
        val extId = popupExtId
        val view = popupView
        popupDialog = null
        popupView = null
        popupExtId = null
        if (extId != null) {
            runtime?.unregisterContext(extId, "page")
            val key = extId + "|page"
            contextViews.remove(key)
            extViewCleanup(view)
            readyKeys.remove(key)
            deferredOutbound.remove(key)
        }
        try {
            dialog.setOnDismissListener(null)
            dialog.dismiss()
        } catch (_: Exception) {
        }
        if (view != null) {
            try {
                (view.parent as? ViewGroup)?.removeView(view)
            } catch (_: Exception) {
            }
            try {
                view.destroy()
            } catch (_: Exception) {
            }
        }
    }

    // =======================================================================================
    // Hardware keyboard shortcuts
    // =======================================================================================

    /** Runs the action bound to a key event, or returns false when nothing is bound. */
    fun handleKeyEvent(token: String, ctrl: Boolean, alt: Boolean, shift: Boolean, meta: Boolean): Boolean {
        val spec = UrlHelper.portableSpec(token, ctrl, alt, shift, meta)
        for ((action, label) in UrlHelper.shortcutActions) {
            val binding = repo.settings.shortcutFor(action)
            if (binding.isEmpty() || !UrlHelper.shortcutMatches(binding, spec)) continue
            return runAction(action)
        }
        return false
    }

    fun runAction(action: String): Boolean {
        when (action) {
            "newTab" -> newTab()
            "newPrivateTab" -> newPrivateTab()
            "closeTab" -> closeActiveTab()
            "reopenTab" -> reopenClosedTab()
            "nextTab" -> nextTab()
            "previousTab" -> previousTab()
            "focusAddress" -> listener?.openScreen("focusAddress")
            "reload" -> reload()
            "hardReload" -> activeTab()?.view?.reload()
            "stop" -> {
                val tab = activeTab() ?: return false
                if (tab.loading) tab.view?.stopLoading()
            }
            "back" -> goBack()
            "forward" -> goForward()
            "find" -> listener?.openScreen("find")
            "findNext" -> listener?.openScreen("findNext")
            "findPrevious" -> listener?.openScreen("findPrevious")
            "zoomIn" -> zoomIn()
            "zoomOut" -> zoomOut()
            "zoomReset" -> zoomReset()
            "addBookmark" -> addBookmarkForActiveTab()
            "addToReadingList" -> addReadingListForActiveTab()
            "showHistory" -> listener?.openScreen("history")
            "showBookmarks" -> listener?.openScreen("bookmarks")
            "showReadingList" -> listener?.openScreen("reading")
            "showDownloads" -> listener?.openScreen("downloads")
            "readerMode" -> toggleReader()
            "autofill" -> autofill()
            "preferences" -> listener?.openScreen("settings")
            "share" -> listener?.openScreen("share")
            "home" -> home()
            else -> return false
        }
        return true
    }
}
