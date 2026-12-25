package com.webkitbrowser.android

import android.content.Intent
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.os.Bundle
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.widget.doAfterTextChanged
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.snackbar.Snackbar

/**
 * Main browser screen in the old iPhone Safari style: two-row steel-blue top bar (page title,
 * "+", URL field, reload), tab strip below it with 2+ tabs, find bar, page container, status link
 * preview and the glossy bottom toolbar (Back, Forward, Share, Bookmarks, Pages, Menu). Browser
 * logic lives in [BrowserController].
 */
class MainActivity : AppCompatActivity(), BrowserController.Listener {
    private lateinit var repo: BrowserRepository
    private lateinit var controller: BrowserController
    private lateinit var tabAdapter: TabStripAdapter

    private lateinit var root: View
    private lateinit var topChrome: View
    private lateinit var pageTitle: TextView
    private lateinit var addressEdit: EditText
    private lateinit var securityIcon: ImageView
    private lateinit var reloadButton: ImageButton
    private lateinit var readerButton: ImageButton
    private lateinit var shareButton: ImageButton
    private lateinit var progressBar: ProgressBar
    private lateinit var tabStripRow: View
    private lateinit var tabStrip: RecyclerView
    private lateinit var newTabButton: ImageButton
    private lateinit var findBar: View
    private lateinit var findEdit: EditText
    private lateinit var findCount: TextView
    private lateinit var findPrevButton: ImageButton
    private lateinit var findNextButton: ImageButton
    private lateinit var findCloseButton: ImageButton
    private lateinit var contentContainer: FrameLayout
    private lateinit var statusPreview: TextView
    private lateinit var bottomBar: View
    private lateinit var backButton: ImageButton
    private lateinit var forwardButton: ImageButton
    private lateinit var bookmarksButton: ImageButton
    private lateinit var tabsButton: ImageButton
    private lateinit var tabCount: TextView
    private lateinit var menuButton: ImageButton

    private var fullscreenMode = false
    private var statusHideRunnable: Runnable? = null
    private var lastAddressText = ""
    private var suppressFindEvents = false

    private val screenLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val url = result.data?.getStringExtra(EXTRA_RESULT_URL)
        if (!url.isNullOrEmpty()) controller.openInNewTab(url, false, true)
        controller.syncSettings()
        controller.syncExtensions()
        refreshChrome()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        val app = application as BrowserApplication
        repo = app.repository
        controller = BrowserController(this, repo)
        controller.listener = this

        bindViews()
        applyInsets()
        controller.contentContainer = contentContainer

        tabAdapter = TabStripAdapter(controller.favicons, { id -> controller.tabById(id)?.let { controller.selectTab(it) } }, { id -> controller.closeTab(id) })
        tabStrip.layoutManager = LinearLayoutManager(this, RecyclerView.HORIZONTAL, false)
        tabStrip.adapter = tabAdapter

        wireControls()
        wireBackHandling()

        val launchUrl = intent?.takeIf { it.action == Intent.ACTION_VIEW }?.dataString
        controller.start(launchUrl)
        refreshChrome()
    }

    private fun bindViews() {
        root = findViewById(R.id.root)
        topChrome = findViewById(R.id.topChrome)
        pageTitle = findViewById(R.id.pageTitle)
        addressEdit = findViewById(R.id.addressEdit)
        securityIcon = findViewById(R.id.securityIcon)
        reloadButton = findViewById(R.id.reloadButton)
        readerButton = findViewById(R.id.readerButton)
        shareButton = findViewById(R.id.shareButton)
        progressBar = findViewById(R.id.progressBar)
        tabStripRow = findViewById(R.id.tabStripRow)
        tabStrip = findViewById(R.id.tabStrip)
        newTabButton = findViewById(R.id.newTabButton)
        findBar = findViewById(R.id.findBar)
        findEdit = findViewById(R.id.findEdit)
        findCount = findViewById(R.id.findCount)
        findPrevButton = findViewById(R.id.findPrevButton)
        findNextButton = findViewById(R.id.findNextButton)
        findCloseButton = findViewById(R.id.findCloseButton)
        contentContainer = findViewById(R.id.contentContainer)
        statusPreview = findViewById(R.id.statusPreview)
        bottomBar = findViewById(R.id.bottomBar)
        backButton = findViewById(R.id.backButton)
        forwardButton = findViewById(R.id.forwardButton)
        bookmarksButton = findViewById(R.id.bookmarksButton)
        tabsButton = findViewById(R.id.tabsButton)
        tabCount = findViewById(R.id.tabCount)
        menuButton = findViewById(R.id.menuButton)
    }

    private fun applyInsets() {
        ViewCompat.setOnApplyWindowInsetsListener(root) { view, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
            val ime = insets.getInsets(WindowInsetsCompat.Type.ime())
            view.setPadding(bars.left, bars.top, bars.right, maxOf(bars.bottom, ime.bottom))
            insets
        }
        val night = (resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES
        WindowCompat.getInsetsController(window, root).apply {
            isAppearanceLightStatusBars = !night
            isAppearanceLightNavigationBars = !night
        }
    }

    private fun wireControls() {
        addressEdit.setOnEditorActionListener { _, actionId, event ->
            val isEnter = actionId == EditorInfo.IME_ACTION_GO || actionId == EditorInfo.IME_ACTION_DONE ||
                actionId == EditorInfo.IME_ACTION_SEARCH || actionId == EditorInfo.IME_ACTION_NEXT ||
                (event != null && event.keyCode == KeyEvent.KEYCODE_ENTER && event.action == KeyEvent.ACTION_DOWN)
            if (isEnter) {
                controller.submitAddress(addressEdit.text.toString())
                hideKeyboard()
                addressEdit.clearFocus()
                true
            } else {
                false
            }
        }
        addressEdit.setOnFocusChangeListener { _, hasFocus ->
            if (hasFocus) {
                val tab = controller.activeTab()
                val url = when {
                    tab == null -> ""
                    tab.startPage || UrlHelper.isStartUrl(tab.url) -> ""
                    else -> tab.url
                }
                lastAddressText = url
                if (addressEdit.text.toString() != url) addressEdit.setText(url)
                addressEdit.selectAll()
                showKeyboard(addressEdit)
            } else {
                hideKeyboard()
                syncAddressBar()
            }
        }
        reloadButton.setOnClickListener { controller.stopOrReload() }
        readerButton.setOnClickListener { controller.toggleReader() }
        shareButton.setOnClickListener { shareCurrentPage() }
        newTabButton.setOnClickListener { controller.newTab() }
        backButton.setOnClickListener { controller.goBack() }
        forwardButton.setOnClickListener { controller.goForward() }
        bookmarksButton.setOnClickListener { launchScreen(BookmarksActivity::class.java, null) }
        tabsButton.setOnClickListener { showTabsDialog() }
        menuButton.setOnClickListener { showOverflowMenu() }
        applyChromeTints()

        findEdit.doAfterTextChanged { text ->
            if (suppressFindEvents) return@doAfterTextChanged
            val q = text?.toString() ?: ""
            if (q.isEmpty()) controller.find("", true) else controller.find(q, true)
        }
        findEdit.setOnEditorActionListener { _, actionId, event ->
            if (actionId == EditorInfo.IME_ACTION_SEARCH || (event != null && event.keyCode == KeyEvent.KEYCODE_ENTER && event.action == KeyEvent.ACTION_DOWN)) {
                controller.find(findEdit.text.toString(), true)
                true
            } else {
                false
            }
        }
        findPrevButton.setOnClickListener { controller.find(findEdit.text.toString(), false) }
        findNextButton.setOnClickListener { controller.find(findEdit.text.toString(), true) }
        findCloseButton.setOnClickListener { closeFindBar() }
    }

    private fun wireBackHandling() {
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (fullscreenMode) {
                    controller.exitCustomView()
                    return
                }
                if (findBar.visibility == View.VISIBLE) {
                    closeFindBar()
                    return
                }
                val tab = controller.activeTab()
                if (tab != null && tab.readerActive) {
                    controller.goBack()
                    return
                }
                if (tab?.view?.canGoBack() == true) {
                    controller.goBack()
                    return
                }
                moveTaskToBack(true)
            }
        })
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        if (intent.action == Intent.ACTION_VIEW) {
            intent.dataString?.takeIf { it.isNotEmpty() }?.let { controller.openInNewTab(it, false, true) }
        }
    }

    override fun onResume() {
        super.onResume()
        controller.syncSettings()
        controller.syncExtensions()
        refreshChrome()
    }

    override fun onPageUnresponsive(tab: BrowserTab) {
        if (tab.id != controller.activeTabId) return
        Snackbar.make(root, "This page is not responding.", Snackbar.LENGTH_INDEFINITE)
            .setAction("Reload") { controller.recoverTab(tab) }
            .show()
    }

    override fun onPause() {
        super.onPause()
        controller.saveSession()
    }

    override fun onDestroy() {
        controller.listener = null
        controller.shutdown()
        super.onDestroy()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
            val token = UrlHelper.keyTokenFor(event)
            if (token != null) {
                val ctrl = event.isCtrlPressed
                val alt = event.isAltPressed
                val shift = event.isShiftPressed
                val meta = event.isMetaPressed
                if ((ctrl || alt || meta || token == "Escape") && controller.handleKeyEvent(token, ctrl, alt, shift, meta)) {
                    return true
                }
            }
        }
        return super.dispatchKeyEvent(event)
    }

    // =======================================================================================
    // Chrome updates
    // =======================================================================================

    private fun refreshChrome() {
        val tab = controller.activeTab()
        tabAdapter.submit(controller.tabs, controller.activeTabId)
        updateTopChrome(tab)
        syncAddressBar()
        updateSecurityIcon(tab)
        updateReaderButton(tab)
        updateNavButtons(tab)
        updateProgress(tab)
    }

    /** Old iOS Safari chrome: page title, tab count badge and the tab strip (shown with 2+ tabs). */
    private fun updateTopChrome(tab: BrowserTab?) {
        pageTitle.text = tab?.displayTitle() ?: "Start Page"
        tabStripRow.visibility = if (controller.tabs.size > 1) View.VISIBLE else View.GONE
        tabCount.text = controller.tabs.size.coerceAtLeast(1).toString()
    }

    private fun applyChromeTints() {
        val tint = ColorStateList.valueOf(getColor(R.color.ios_icon))
        val buttons = listOf(newTabButton, reloadButton, backButton, forwardButton, shareButton, bookmarksButton, tabsButton, menuButton)
        for (button in buttons) button.imageTintList = tint
    }

    private fun syncAddressBar() {
        val tab = controller.activeTab()
        val text = when {
            tab == null -> ""
            tab.startPage || UrlHelper.isStartUrl(tab.url) -> ""
            else -> UrlHelper.displayUrl(tab.url)
        }
        if (addressEdit.hasFocus()) return
        if (addressEdit.text.toString() != text) addressEdit.setText(text)
        lastAddressText = text
    }

    private fun updateSecurityIcon(tab: BrowserTab?) {
        val url = tab?.url ?: ""
        when {
            tab == null || tab.startPage || UrlHelper.isStartUrl(url) -> {
                securityIcon.setImageResource(R.drawable.ic_globe)
                securityIcon.imageTintList = android.content.res.ColorStateList.valueOf(getColor(R.color.wb_text_muted))
                securityIcon.contentDescription = "Start Page"
            }
            UrlHelper.isHttps(url) -> {
                securityIcon.setImageResource(R.drawable.ic_lock)
                securityIcon.imageTintList = android.content.res.ColorStateList.valueOf(getColor(R.color.wb_secure))
                securityIcon.contentDescription = "Secure connection (HTTPS)"
            }
            url.startsWith("http://", true) -> {
                securityIcon.setImageResource(R.drawable.ic_warning)
                securityIcon.imageTintList = android.content.res.ColorStateList.valueOf(getColor(R.color.wb_warning))
                securityIcon.contentDescription = "Not secure (HTTP)"
            }
            else -> {
                securityIcon.setImageResource(R.drawable.ic_globe)
                securityIcon.imageTintList = android.content.res.ColorStateList.valueOf(getColor(R.color.wb_text_muted))
                securityIcon.contentDescription = ""
            }
        }
    }

    private fun updateReaderButton(tab: BrowserTab?) {
        val show = tab != null && (tab.readerAvailable || tab.readerActive)
        readerButton.visibility = if (show) View.VISIBLE else View.GONE
        val color = if (tab?.readerActive == true) getColor(R.color.wb_accent) else getColor(R.color.wb_text_muted)
        readerButton.imageTintList = android.content.res.ColorStateList.valueOf(color)
    }

    private fun updateNavButtons(tab: BrowserTab?) {
        val canBack = tab?.view?.canGoBack() == true || tab?.readerActive == true
        val canForward = tab?.view?.canGoForward() == true
        backButton.isEnabled = canBack
        backButton.alpha = if (canBack) 1f else 0.35f
        forwardButton.isEnabled = canForward
        forwardButton.alpha = if (canForward) 1f else 0.35f
    }

    private fun updateProgress(tab: BrowserTab?) {
        val loading = tab?.loading == true && tab.progress < 100
        if (loading) {
            progressBar.visibility = View.VISIBLE
            progressBar.progress = tab?.progress ?: 0
        } else {
            progressBar.visibility = View.INVISIBLE
        }
        reloadButton.setImageResource(if (tab?.loading == true) R.drawable.ic_stop else R.drawable.ic_reload)
    }

    // =======================================================================================
    // Listener callbacks
    // =======================================================================================

    override fun onTabsChanged() {
        tabAdapter.submit(controller.tabs, controller.activeTabId)
        updateTopChrome(controller.activeTab())
    }

    override fun onActiveTabChanged(tab: BrowserTab?) {
        if (findBar.visibility == View.VISIBLE) closeFindBar()
        refreshChrome()
    }

    override fun onTabUpdated(tab: BrowserTab) {
        if (tab.id == controller.activeTabId) {
            syncAddressBar()
            updateSecurityIcon(tab)
            updateReaderButton(tab)
            updateNavButtons(tab)
            updateProgress(tab)
        }
        updateTopChrome(controller.activeTab())
        tabAdapter.submit(controller.tabs, controller.activeTabId)
    }

    override fun onProgress(tab: BrowserTab) {
        if (tab.id == controller.activeTabId) {
            updateProgress(tab)
            updateNavButtons(tab)
        }
    }

    override fun onStatus(message: String) {
        if (message.isEmpty()) return
        Snackbar.make(root, message, Snackbar.LENGTH_SHORT).show()
    }

    override fun onLinkPreview(url: String) {
        statusHideRunnable?.let { statusPreview.removeCallbacks(it) }
        if (url.isEmpty()) {
            statusPreview.visibility = View.GONE
            return
        }
        statusPreview.text = UrlHelper.displayUrl(url).ifEmpty { url }
        statusPreview.visibility = View.VISIBLE
        val runnable = Runnable { statusPreview.visibility = View.GONE }
        statusHideRunnable = runnable
        statusPreview.postDelayed(runnable, 4000)
    }

    override fun onFindResult(count: Int, index: Int) {
        findCount.text = when {
            count <= 0 -> "Not found"
            index < 0 -> "$count matches"
            else -> "${index + 1} of $count"
        }
    }

    override fun onPopupBlocked(url: String) {
        val host = UrlHelper.hostOf(url).ifEmpty { url }
        val current = controller.activeTab()
        Snackbar.make(root, "Blocked a pop-up from $host", Snackbar.LENGTH_LONG)
            .setAction("Open") { controller.openInNewTab(url, current?.privateMode ?: false, true) }
            .show()
    }

    override fun onReaderStateChanged(tab: BrowserTab) {
        if (tab.id == controller.activeTabId) updateReaderButton(tab)
    }

    override fun onExtensionsChanged() {
        // Extension buttons are rebuilt each time the overflow menu opens.
    }

    override fun onFullscreen(entered: Boolean, customView: View?) {
        fullscreenMode = entered
        val controllerInsets = WindowCompat.getInsetsController(window, root)
        if (entered && customView != null) {
            topChrome.visibility = View.GONE
            tabStripRow.visibility = View.GONE
            findBar.visibility = View.GONE
            progressBar.visibility = View.GONE
            statusPreview.visibility = View.GONE
            bottomBar.visibility = View.GONE
            controllerInsets.hide(WindowInsetsCompat.Type.systemBars())
            (customView.parent as? ViewGroup)?.removeView(customView)
            contentContainer.addView(customView, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        } else {
            topChrome.visibility = View.VISIBLE
            bottomBar.visibility = View.VISIBLE
            if (customView != null) {
                (customView.parent as? ViewGroup)?.removeView(customView)
            }
            controllerInsets.show(WindowInsetsCompat.Type.systemBars())
            refreshChrome()
        }
    }

    override fun openScreen(screen: String) {
        when (screen) {
            "history" -> launchScreen(HistoryActivity::class.java, null)
            "bookmarks" -> launchScreen(BookmarksActivity::class.java, null)
            "reading" -> launchScreen(BookmarksActivity::class.java, BookmarksActivity.EXTRA_START_READING to true)
            "downloads" -> launchScreen(DownloadsActivity::class.java, null)
            "settings" -> launchScreen(SettingsActivity::class.java, null)
            "focusAddress" -> focusAddressBar()
            "find" -> openFindBar()
            "findNext" -> {
                if (findBar.visibility == View.VISIBLE) controller.find(findEdit.text.toString(), true) else openFindBar()
            }
            "findPrevious" -> {
                if (findBar.visibility == View.VISIBLE) controller.find(findEdit.text.toString(), false) else openFindBar()
            }
            "share" -> shareCurrentPage()
        }
    }

    // =======================================================================================
    // Actions
    // =======================================================================================

    private fun launchScreen(cls: Class<*>, extras: Pair<String, Boolean>?) {
        val intent = Intent(this, cls)
        if (extras != null) intent.putExtra(extras.first, extras.second)
        screenLauncher.launch(intent)
    }

    private fun focusAddressBar() {
        addressEdit.requestFocus()
        addressEdit.selectAll()
        showKeyboard(addressEdit)
    }

    private fun openFindBar() {
        findBar.visibility = View.VISIBLE
        suppressFindEvents = true
        val tab = controller.activeTab()
        findEdit.setText(tab?.findQuery ?: "")
        suppressFindEvents = false
        findEdit.requestFocus()
        findEdit.selectAll()
        findCount.text = ""
        showKeyboard(findEdit)
    }

    private fun closeFindBar() {
        findBar.visibility = View.GONE
        controller.clearFind()
        hideKeyboard()
        controller.activeTab()?.view?.requestFocus()
    }

    /** Old iOS Safari Pages button: choose any open tab, like the page grid. */
    private fun showTabsDialog() {
        val tabs = controller.tabs.toList()
        if (tabs.isEmpty()) return
        val titles = tabs.map { tab ->
            (if (tab.privateMode) "Private · " else "") + tab.displayTitle()
        }.toTypedArray()
        val activeIndex = tabs.indexOfFirst { it.id == controller.activeTabId }
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.title_pages))
            .setSingleChoiceItems(titles, activeIndex) { dialog, which ->
                tabs.getOrNull(which)?.let { controller.selectTab(it) }
                dialog.dismiss()
            }
            .setNeutralButton("New Tab") { _, _ -> controller.newTab() }
            .setNegativeButton("Close", null)
            .show()
    }

    private fun shareCurrentPage() {
        val tab = controller.activeTab()
        val url = controller.shareUrl()
        val text = if (url.isEmpty()) "https://webkit.org/" else url
        val send = Intent(Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(Intent.EXTRA_TEXT, text)
            putExtra(Intent.EXTRA_SUBJECT, tab?.displayTitle() ?: "WebKit Browser")
        }
        try {
            startActivity(Intent.createChooser(send, "Share"))
        } catch (_: Exception) {
            Toast.makeText(this, "Nothing to share", Toast.LENGTH_SHORT).show()
        }
    }

    private fun showOverflowMenu() {
        val popup = androidx.appcompat.widget.PopupMenu(this, menuButton)
        popup.menuInflater.inflate(R.menu.menu_main, popup.menu)
        // Extension action buttons appear in the overflow menu with their badge text.
        val buttons = controller.extensionButtons()
        if (buttons.isNotEmpty()) {
            val group = 1
            popup.menu.add(android.view.Menu.NONE, 0, 0, "Extensions").isEnabled = false
            for ((index, button) in buttons.withIndex()) {
                val title = if (button.badge.isNotEmpty()) "${button.title} (${button.badge})" else button.title
                popup.menu.add(group, EXTENSION_MENU_BASE + index, index + 1, title)
            }
        }
        popup.setOnMenuItemClickListener { item ->
            val id = item.itemId
            if (id >= EXTENSION_MENU_BASE) {
                val index = id - EXTENSION_MENU_BASE
                val ext = controller.extensionButtons().getOrNull(index)
                if (ext != null) controller.onExtensionButtonClicked(ext.id)
                return@setOnMenuItemClickListener true
            }
            when (id) {
                R.id.action_new_tab -> controller.newTab()
                R.id.action_new_private_tab -> controller.newPrivateTab()
                R.id.action_reader -> controller.toggleReader()
                R.id.action_find -> openFindBar()
                R.id.action_add_bookmark -> controller.addBookmarkForActiveTab()
                R.id.action_add_reading -> controller.addReadingListForActiveTab()
                R.id.action_autofill -> controller.autofill()
                R.id.action_zoom_in -> controller.zoomIn()
                R.id.action_zoom_out -> controller.zoomOut()
                R.id.action_zoom_reset -> controller.zoomReset()
                R.id.action_bookmarks -> launchScreen(BookmarksActivity::class.java, null)
                R.id.action_history -> launchScreen(HistoryActivity::class.java, null)
                R.id.action_downloads -> launchScreen(DownloadsActivity::class.java, null)
                R.id.action_settings -> launchScreen(SettingsActivity::class.java, null)
                else -> return@setOnMenuItemClickListener false
            }
            true
        }
        popup.show()
    }

    private fun showKeyboard(view: View) {
        try {
            val imm = getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager
            imm.showSoftInput(view, InputMethodManager.SHOW_IMPLICIT)
        } catch (_: Exception) {
        }
    }

    private fun hideKeyboard() {
        try {
            val imm = getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager
            imm.hideSoftInputFromWindow(root.windowToken, 0)
        } catch (_: Exception) {
        }
    }

    companion object {
        const val EXTRA_RESULT_URL = "com.webkitbrowser.android.RESULT_URL"
        private const val EXTENSION_MENU_BASE = 2000
    }
}
