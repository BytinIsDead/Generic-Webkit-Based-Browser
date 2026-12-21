package com.webkitbrowser.android

import org.wpewebkit.wpeview.WPEView

/** One browser tab: a WPEView plus the UI state shown in the tab strip and toolbars. */
class BrowserTab(val id: Int, val privateMode: Boolean) {
    var view: WPEView? = null
    var url: String = ""
    var title: String = ""
    var faviconKey: String = ""
    var loading: Boolean = false
    var progress: Int = 0
    var canGoBack: Boolean = false
    var canGoForward: Boolean = false
    var readerAvailable: Boolean = false
    var readerActive: Boolean = false
    var zoomPercent: Int = 100
    var startPage: Boolean = false
    var pendingStartLoad: Boolean = false
    var pageInjected: Boolean = false
    var findQuery: String = ""
    val extContextKeys: MutableList<String> = mutableListOf()

    fun displayTitle(): String {
        if (title.isNotBlank()) return title
        if (UrlHelper.isStartUrl(url) || startPage) return "Start Page"
        return UrlHelper.titleFromUrl(url)
    }
}
