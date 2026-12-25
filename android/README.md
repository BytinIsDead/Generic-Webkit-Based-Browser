# WebKit Browser for Android (WPE WebKit)

An Android browser in Kotlin that renders with the **WPE WebKit Android port** (`org.wpewebkit.wpeview`), not Android System WebView and not Chromium. It uses the same shared web resources as the desktop and iOS apps (`resources/js/*.js`, `resources/content-blocker.json`, sample Manifest V2 extensions) and the old iPhone Safari UI: a steel-blue glossy two-row top bar (page title, `+`, rounded white URL field with lock/warning and Reader, Stop/Reload), a thin Safari-blue progress line, an old-Safari tab strip below the chrome when two or more tabs are open, and a fixed glossy bottom toolbar with Back, Forward, Share, Bookmarks, Pages (tab count) and Menu.

## Engine dependency

| Item | Value |
| --- | --- |
| Artifact | `org.wpewebkit.wpeview:wpeview:0.3.3` (Maven Central, published 2026-03-17, WPE WebKit 2.50.x line) |
| Java API used | `org.wpewebkit.wpeview.WPEView`, `WPEContext`, `WPESettings`, `WPEViewClient`, `WPEChromeClient`, `WPECookieManager`, `WPEJsResult`, `WPEJsPromptResult`, `WPECallback` |
| Application base class | `org.wpewebkit.WPEApplication` (required by WPE; `BrowserApplication` extends it) |
| Native ABIs | `arm64-v8a`, `x86_64` (the AAR ships 148 native libraries per ABI) |
| minSdk / targetSdk | 31 / 35 (the 0.3.3 AAR manifest declares `minSdkVersion 31`) |

Version note: the `main` branch of Igalia/wpe-android has a newer API (`WebView`/`WebPage`/`WebContext`). That API is **not** in the published Maven artifact: `wpeview-0.3.3.aar` contains `WPEView`, `WPEContext`, `WPESettings`, `WPEViewClient` and `WPEChromeClient`. This app targets the published 0.3.3 classes exactly (the API was checked against the `wpeview-0.3.3-sources.jar` from Maven Central).

## Build and run

Prerequisites: Android Studio (Koala or newer) or Gradle 8.7+ with JDK 17, Android SDK Platform 35, and Android SDK Build-Tools. No NDK is required because the WPE native libraries come from the AAR.

```bash
cd android
# Option A: Android Studio (recommended; it generates the Gradle wrapper on first open)
#   Open the android/ folder and press Run.
# Option B: command line with a local Gradle 8.7+ installation
gradle wrapper --gradle-version 8.7   # writes gradlew + gradle-wrapper.jar once
./gradlew assembleRelease
adb install -r app/build/outputs/apk/release/app-release.apk
adb shell am start -n com.webkitbrowser.android/.MainActivity -d https://example.com
```

CI and releases build only the release APK (`assembleRelease`): it is not debuggable (ART can optimize it fully) and is signed with the Android debug keystore so it installs without a private release key.

`gradle/wrapper/gradle-wrapper.properties` is included; the binary `gradle-wrapper.jar` is intentionally not committed, so generate the wrapper with the command above or let Android Studio create it.

First run: open **Menu › Settings › Install Sample Extensions** to install the bundled Manifest V2 samples (Reading Tint, Link Collector). They appear in the overflow menu afterwards.

## Source map

```
android/app/src/main/java/com/webkitbrowser/android/
  BrowserApplication.kt      WPEApplication subclass + shared repository
  MainActivity.kt            Old iPhone Safari chrome: title strip, URL field, tab strip,
                             find bar, status link preview, glossy bottom toolbar, Pages dialog,
                             overflow menu, hardware keys
  BrowserController.kt       Tabs, WPEView clients, navigation features, extension host,
                             bridge prompts, session save/restore
  BrowserTab.kt              Per-tab state
  BrowserRepository.kt       settings.json, history.json, bookmarks.json, downloads.json,
                             session.json (JSON in filesDir)
  TabStripAdapter.kt         Old Safari tab strip (close box on the left, favicon, title)
  StartPage.kt               Top Sites / Favorites, bookmarks bar, internal links (HTML)
  UrlHelper.kt               Smart URL-vs-search rules, shortcut spec parsing/key mapping
  FaviconStore.kt            Favicon download/PNG cache + data: URLs for the start page
  ContentBlocker.kt          Content-blocker rules (CSS hide + fetch/XHR/beacon/open filter)
  BrowserDownloadManager.kt  HttpURLConnection -> MediaStore Downloads/WebKitBrowser
  HistoryActivity.kt         Searchable history viewer
  BookmarksActivity.kt       Bookmark folders + reading list manager
  DownloadsActivity.kt       Download list with live progress
  SettingsActivity.kt        Preferences (homepage, search engine, toggles, AutoFill, extensions)
  ShortcutsActivity.kt       Remappable hardware-keyboard shortcut editor
  extensions/
    ManifestParser.kt        Manifest V2 parser mirroring core/src/extensions.cpp
    ExtensionStore.kt        Unpacked extensions in filesDir/extensions + extensions-state.json
    ExtensionPages.kt        Inlined popup/background HTML, bootstrap, content-script bundles
    Mv2Runtime.kt            chrome.* API dispatch (port of core/src/extension_runtime.cpp)
app/src/main/assets/
  js/{shim,find,reader,autofill,favicon}.js   copied from resources/js
  content-blocker.json, extensions/{reading-tint,link-collector}
```

## Features

- **Unified smart search field**: URL vs. search detection mirrors `core/src/url.cpp` (scheme, localhost/IP, host:port, dotted host, otherwise search with DuckDuckGo or Google from Settings). Lock icon for HTTPS, warning icon for HTTP, globe for the start page.
- **Old iPhone Safari toolbar and tabs**: steel-blue two-row top chrome (page title strip, `+` new tab, white URL field with lock/warning and Reader button, reload/stop), thin progress bar, horizontal tab strip below the chrome shown with two or more tabs (rounded-top tabs, close box on the left, favicon, title), glossy bottom toolbar with Back, Forward, Share (system share sheet), Bookmarks, Pages (tab count; opens the tab list with New Tab) and Menu, overflow menu for history/downloads/settings/Find/Reader/AutoFill/zoom/extensions.
- **Start page / Top Sites**: Favorites grid (bookmarks bar + most-visited sites) with favicons, bookmarks bar, and quick links to History, Bookmarks, Reading List, Downloads, Settings, New Private Tab.
- **History**: searchable viewer, recorded on page load (web URLs only).
- **Bookmarks**: folders (created under the Bookmarks Bar), delete, favicons; **Reading List** with read state; both stored as JSON.
- **Downloads**: progress list backed by `Download/WebKitBrowser` in the public Downloads collection (MediaStore).
- **Find on Page**: `resources/js/find.js` injected per page; match count "n of m", next/previous, highlights through the CSS Custom Highlight API.
- **Reader**: `resources/js/reader.js` injected per page; toolbar button appears when the page has an article; overlay with themes, Back closes it.
- **Zoom**: in/out/reset (50–300 %) via CSS `zoom` on the root element, remembered per tab.
- **Private browsing**: separate `WPEContext`, never written to history, session or downloads; the section header on the start page marks private tabs; cookies are cleared on exit when private tabs were used.
- **AutoFill**: profile in Settings; `resources/js/autofill.js` fills empty form fields and reports the count.
- **Native dialogs**: `alert`, `confirm`, `prompt`, `beforeunload` and SSL certificate warnings use Android `AlertDialog`s; fullscreen video hides the chrome.
- **Popup blocking (on by default)**: `window.open` is blocked and target=_blank clicks open a new tab; a Snackbar offers **Open** to override. Disable in Settings.
- **Link preview**: hover (mouse) or long-press (touch) on a link shows its destination in the status strip above the bottom bar.
- **Dark mode**: DayNight theme; the start page and reader follow `prefers-color-scheme`.
- **Shortcuts**: hardware keyboard shortcuts with Ctrl/Alt/Meta from Settings › Keyboard Shortcuts (remappable, stored in settings.json).
- **Session restore**: open tabs and the active tab are saved to session.json and restored on relaunch when "Restore tabs on relaunch" is on.
- **Manifest V2 extensions**: see below.

## Manifest V2 extensions on Android

`wpeview 0.3.3` has no extension API, so Android uses the same approach as the Linux/Windows desktop build (option (a) of the project requirements): a Manifest V2 parser plus a `chrome.*` shim over user scripts and message handlers.

- **Parser** (`ManifestParser.kt`): `manifest_version` must be 2; reads name/description with `__MSG_key__` localization from `_locales/<default_locale>/messages.json`, version, permissions/host permissions, `background.scripts`/`background.page`, `browser_action`/`page_action` (title, popup, icon), `icons`, `content_scripts` (`matches`, `exclude_matches`, `js`, `css`, `run_at`). Chrome match patterns (`<all_urls>`, `*://*.example.com/*`, path globs) are implemented like the core.
- **IDs and storage**: unpacked directories under `filesDir/extensions/<dir>`; id = `wb` + first 14 hex digits of the FNV-1a 64 hash of the lower-cased directory name (same as the core: offset basis 1469598103934665603, prime 1099511628211). Enabled state in `extensions-state.json`; runtime state (storage.local/sync, action title/badge/badgeColor/popup/icon, installed versions) in `extension-runtime.json`.
- **Background pages** run in a hidden headless `WPEView` (`WPEView(context, true)`); action popups run in a `Dialog` with a normal `WPEView`.
- **Messaging bridge**: `resources/js/shim.js` is used unchanged with its `"webkit"` transport. A small polyfill (`ExtensionPages.polyfillJs`) implements `window.webkit.messageHandlers.safariExt.postMessage(envelope)` on top of `prompt("__safariExt__" + envelope)`. `onJsPrompt` passes the envelope to `Mv2Runtime.handleRequest` (Kotlin port of `core/src/extension_runtime.cpp`). Direct answers are delivered asynchronously as `window.__safariExtDeliver(ctx, {pendingId, ok, result|error})`; deferred answers (`runtime.sendMessage`, `tabs.sendMessage`) and events (`runtime.onMessage`, `storage.onChanged`, `tabs.on*`, `browserAction.onClicked`) arrive later through the outbound queue, evaluated in the target context's view. This gives the same asynchronous semantics as the desktop WebKitGTK script-message transport.
- **APIs**: `runtime.sendMessage/onMessage/onInstalled/onStartup/getManifest/getURL/getLastError`, `storage.local/sync get/set/remove/clear` with `onChanged`, `tabs.query/get/create/update/remove/reload/sendMessage/executeScript/insertCSS` plus tab events, `windows.create`, `browserAction`/`pageAction` (`setTitle/getTitle/setBadgeText/getBadgeText/setBadgeBackgroundColor/setIcon/setPopup/getPopup/onClicked`), `i18n.getMessage/getUILanguage`, `webRequest.onBeforeRequest` blocking-filter registration. Extension popup and background HTML is fully inlined (CSS, JS, images as data: URLs) and loaded with `loadHtml` because the 0.3.3 Java API has no custom-scheme handler.
- **Action buttons**: enabled extensions with a `browser_action`/`page_action` appear in the overflow menu with their title and badge text; tapping opens the popup (or fires `browserAction.onClicked`).

## Known limits of the 0.3.3 WPEView API (and how the app handles them)

These come from the published library, not from missing app code:

1. **No document-start user script API.** Page scripts (find, reader, autofill, link/popup/download bridge, content scripts) are injected with `evaluateJavascript` after `onPageFinished`. Content scripts for `document_start` and `document_end` therefore run after load, in the same order (`document_start`, `document_end`, `document_idle`). Inline scripts of a page that run before load finish (for example an early `window.open`) are not intercepted.
2. **No navigation interception callback** (`shouldOverrideUrlLoading`/`onCreateWindow` are absent). Popup blocking, `target=_blank` handling, downloads and start-page links go through the injected JS bridge. Links to `Download`-like URLs are detected by `a[download]` or a file extension list.
3. **No native download callback.** Downloads are started by the bridge and executed in Kotlin with `HttpURLConnection`; cookies for the current page come from `document.cookie`, the user agent from `navigator.userAgent`. `Content-Disposition` file names are honoured. `data:`/`blob:` downloads are not handled.
4. **No content-filter API.** The shared content-blocker JSON is applied as an injected script after load: `css-display-none` selectors become a `<style>` rule and matching selectors are hidden; `block` rules are enforced for `fetch`, `XMLHttpRequest`, `sendBeacon` and `window.open`, and already parsed matching resources are removed. The main document itself is not blocked. Extension `webRequest` blocking filters are registered in the runtime (`Mv2Runtime.shouldBlockUrl`) but main-frame blocking is not enforced by this library version.
5. **Shared website data store.** Two `WPEContext` instances (normal and private) exist, but 0.3.3 has no per-context ephemeral data store. Private tabs are excluded from history/session/downloads and cookies are removed on exit when private tabs were used; this also signs out the normal profile's cookies, so keep that in mind for daily use.
6. **Headless background pages.** `onPageFinished` may not fire for headless views on every build; a 1.5 s timer marks the background page ready and flushes queued events if the callback did not arrive.
7. **Reader theme** is fixed to light (the reader overlay has its own theme buttons).
8. **Prompt-based bridge**: the `chrome.*` transport relies on `window.prompt("__safariExt__…")` reaching `WPEChromeClient.onJsPrompt`, including from scripts that run without a user gesture (storage reads at content-script start). If a WPE build suppresses dialogs without a gesture, extension requests will fail with "Native extension bridge is unavailable"; check this first when testing on a device.

## Verification

This source tree was written in a Linux sandbox without the Android SDK, so the app was **not compiled or run** here. The WPEView API calls were checked against the sources of `wpeview-0.3.3-sources.jar`; XML resources were parsed for well-formedness and Kotlin `R.*` references were checked against the resource names with a script. After the old iPhone Safari UI rewrite, all 47 XML resources parse, all `@drawable`/`@color`/`@string`/`@id` references resolve, all Kotlin `R.*` references resolve (apart from framework `android.R.layout.simple_spinner_*`), and every `findViewById` id in `MainActivity` exists in the new layout; the new UI was not compiled or viewed. Expect to fix minor Kotlin compiler issues on the first Gradle build, and verify WPE runtime details (headless view callbacks, prompt handling thread) on a device or the WPE emulator (`./tools/scripts/bootstrap.py --arch=x86_64` in Igalia/wpe-android).
