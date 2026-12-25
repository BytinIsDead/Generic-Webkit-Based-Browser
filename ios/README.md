# WebKit Browser for iOS

> **Temporarily paused in CI:** the iOS job is disabled in `.github/workflows/build.yml` for now.
> The source code, Xcode project and build instructions below remain available.

A SwiftUI browser that renders with the system **WKWebView** (WebKit). It contains no
Chromium/Blink code and no third-party web engine. The interface uses the old iPhone Safari
look (pre-iOS 7): a steel-blue glossy two-row top bar with the centered page title (and a small
menu button), "+" New Tab, a rounded white URL/search field with the HTTPS lock or HTTP warning
icon and Reader button, and Stop/Reload; a thin Safari-blue progress line; a tab strip below
the chrome when two or more tabs are open; and a fixed glossy bottom toolbar with Back, Forward,
Share, Bookmarks and Pages (shows the tab count and opens a tab grid with a New Tab button).
It also has a bookmarks/reading-list sidebar, Top Sites on the start page, a native share sheet,
native JavaScript dialogs, and remappable hardware-keyboard shortcuts. History, Downloads,
Bookmarks, Reading List, Find, Reader, AutoFill, zoom and Settings are in the title-bar menu.

## Requirements

- macOS with Xcode 15 or newer (iOS 16.0+ deployment target; iOS 18.4+ enables the system
  `WKWebExtension` path).
- No CocoaPods or other package manager: all sources and resources are inside the Xcode project.

## Build and run

```sh
# Open in Xcode
open ios/WebKitBrowser.xcodeproj

# Command-line build for a connected device (automatic signing; set your team in Xcode first)
xcodebuild -project ios/WebKitBrowser.xcodeproj -scheme WebKitBrowser \
  -destination 'generic/platform=iOS' -configuration Debug build

# Simulator build
xcodebuild -project ios/WebKitBrowser.xcodeproj -scheme WebKitBrowser \
  -destination 'platform=iOS Simulator,name=iPhone 15' -configuration Debug build
```

Select the `WebKitBrowser` scheme and press Run. The scheme is shared
(`ios/WebKitBrowser.xcodeproj/xcshareddata/xcschemes/WebKitBrowser.xcscheme`).

## Source layout

| File | Purpose |
| --- | --- |
| `WebKitBrowser/BrowserApp.swift` | `@main` app, owns `BrowserStore`, handles incoming URLs |
| `WebKitBrowser/Models.swift` | Tabs, history, bookmarks/folders, reading list, downloads, settings, AutoFill profiles, shortcuts, persistence (JSON in `Application Support/WebKitBrowser`), `BrowserStore` |
| `WebKitBrowser/TabController.swift` | One `WKWebView` per tab: navigation delegate (policy, popups, new-window, redirects), UI delegate (native alerts/confirm/prompt, file upload picker, no web-popup views), `WKDownloadDelegate` (downloads with progress), script messages, `safari-start://` and `safari-ext://` scheme handlers, find-in-page, Reader, AutoFill, favicon discovery, content-script injection |
| `WebKitBrowser/ExtensionManager.swift` | Manifest V2 runtime: manifest parser (`manifest_version`, `content_scripts`, `background`, `browser_action`/`page_action`, permissions, `_locales` messages), `chrome.*` shim over `window.webkit.messageHandlers.safariExt`, storage/messaging/tabs/action/i18n handlers, background pages, action popups, content-blocker rule-list compilation with CSS fallback |
| `WebKitBrowser/WBNativeExtensions.h/.m` | Objective-C bridge to `WKWebExtension` + `WKWebExtensionContext` + `WKWebExtensionController` (iOS 18.4+) including action popups, guarded with `__has_include` and `@available` |
| `WebKitBrowser/BrowserView.swift` | Main screen in the old iPhone Safari style: steel-blue title strip with menu, `+` / white URL field / Stop-Reload row, progress bar, find bar, page content, extension buttons, glossy bottom toolbar (Back, Forward, Share, Bookmarks, Pages), Pages sheet (`TabsSheet`), sidebar overlay, sheets, hidden shortcut buttons |
| `WebKitBrowser/SidebarView.swift` | Sidebar panel, History (searchable), Bookmarks manager (folders, reading list), Downloads, Settings (general, privacy, content blocker, AutoFill profiles, Reader, extensions, shortcuts), shortcut editor, extension popup sheet |
| `WebKitBrowser/StartPage.swift` | Start page HTML (Favorites/Top Sites grid, bookmarks bar, internal links, private-mode banner) served through `safari-start://` |
| `WebKitBrowser/Support.swift` | Bundled JS loader, JS string helpers, FNV-1a extension ids, UIKit presentation helpers |
| `WebKitBrowser/WBNativeExtensions*.h/.m` | Objective-C bridge described above |
| `WebKitBrowser/Resources/` | `find.js`, `reader.js`, `autofill.js`, `favicon.js`, `shim.js`, `content-blocker.json` (copied from the shared `resources/` directory) and sample extensions `reading-tint`, `link-collector` |

## Features

- **Navigation**: back, forward, reload, reload from origin, stop, go to URL or search
  (DuckDuckGo/Google), HTTPS lock, HTTP warning, page title in the tab strip, favicons in tabs,
  history, bookmarks and start page, Top Sites/Favorites grid, session restore (JSON, private tabs
  excluded), private tabs with `WKWebsiteDataStore.nonPersistent()`.
- **Find on Page**: the shared `find.js` highlights all matches, shows the current match and
  "n of m", with next/previous and match-case.
- **Reader**: the shared `reader.js` extracts the article and shows an overlay with Light, Sepia
  and Dark themes and adjustable text size. The address bar shows the Reader button when
  `__safariReader.check()` reports an article.
- **AutoFill**: the shared `autofill.js` fills forms from the profile saved in Settings.
- **Downloads**: `WKDownloadDelegate` writes files to the download folder (Documents/Downloads by
  default), tracks progress, and lists them in the Downloads sheet with share and delete.
- **Popup blocking**: on by default. A popup without a user gesture is blocked, counted in the
  tab state and shown with a "Show Pop-up" override alert. Links with `target=_blank` open in a
  new tab.
- **Content blocker**: `content-blocker.json` is compiled to a `WKContentRuleList`; when WebKit
  rejects a rule, the `css-display-none` rules are injected as a style sheet instead.
- **Shortcuts**: `ShortcutCatalog` defines defaults (Cmd+L, Cmd+T, Cmd+W, Cmd+F, Cmd+R,
  Cmd+Shift+R/D/A, Cmd+D, Cmd+[, Cmd+], Cmd+Y, Cmd+,, and more). The Settings shortcut editor
  stores remapped definitions in `settings.json`; `BrowserView` binds each one with
  `.keyboardShortcut` using the stored spec.
- **JavaScript dialogs**: `WKUIDelegate` renders alert/confirm/prompt with `UIAlertController`.
- **File upload**: `<input type=file>` opens a `UIDocumentPickerViewController`.

## Manifest V2 extensions

- **iOS 18.4 and newer**: enabled extensions are passed to `WBNativeExtensions`, which loads
  each unpacked extension directory with `WKWebExtension(resourceBaseURL:)`,
  `WKWebExtensionContext` and `WKWebExtensionController`. Extension permissions and host match
  patterns are granted implicitly. Toolbar buttons open the system action popup
  (`WKWebExtensionContext.action(for:)` → `popupViewController`). This is the Apple-native
  extension path; `WKWebExtension` accepts Manifest V2 and V3 manifests.
- **iOS 16.0 – 18.3 (and as fallback whenever WebKit cannot load an extension)**: the built-in
  Manifest V2 runtime in `ExtensionManager.swift` parses `manifest.json`, runs background pages
  in hidden `WKWebView`s, injects content scripts (`document_start`/`document_end`/`document_idle`
  scripts run in load order), serves `safari-ext://<id>/...` pages through a scheme handler, and
  implements the `chrome.*` API surface used by the shared `shim.js`: `runtime.sendMessage`/
  `onMessage`/`_respond`, `storage.local`/`storage.sync` with `onChanged`, `tabs.query/get/create/
  update/remove/reload/sendMessage/executeScript/insertCSS`, `browserAction`/`pageAction` title,
  badge text, badge color, popup and icon state (badges appear on the toolbar buttons),
  `permissions.contains/request`, `i18n.getMessage` and `windows.create`.
- Extension ids follow the shared core rule: `wb` + the first 14 hex digits of FNV-1a 64 over the
  lowercased directory name.
- Unpacked extensions live in `Application Support/WebKitBrowser/extensions/<directory>`.
  `reading-tint` and `link-collector` are copied there from the bundle on first launch; toggles
  are in Settings → Extensions. The file sharing keys in `Info.plist` (`UIFileSharingEnabled`)
  plus the document picker path let you inspect or import extension folders.

## What is not covered

- This sandbox is Linux and has no Xcode, so the project was written against the public iOS SDK
  and has not been compiled or run here. The old iPhone Safari chrome rewrite of
  `BrowserView.swift` was only reviewed and delimiter-checked, not compiled. Compile it in Xcode
  on macOS before release.
- `tab.hoverLink` is not published by `WKWebView` on touch devices; the status-bar link preview
  is therefore only wired for future pointer support.
- `tabs.executeScript` with `allFrames` injects into the main frame only (WKWebView has no public
  frame enumeration API for script execution).
