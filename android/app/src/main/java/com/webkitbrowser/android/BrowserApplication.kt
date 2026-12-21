package com.webkitbrowser.android

import org.wpewebkit.WPEApplication

/**
 * Application entry point.
 *
 * WPE WebKit requires that an Application subclass extends [WPEApplication], so the WPE runtime can
 * track activity lifecycle (see the wpe-android documentation). The shared repository holds settings,
 * history, bookmarks, the reading list, downloads and the saved session.
 */
class BrowserApplication : WPEApplication() {
    lateinit var repository: BrowserRepository
        private set

    override fun onCreate() {
        super.onCreate()
        repository = BrowserRepository(this)
    }
}
