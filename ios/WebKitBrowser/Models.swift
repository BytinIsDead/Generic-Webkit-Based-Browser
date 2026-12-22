import Foundation
import SwiftUI
import Combine

// MARK: - Model types

struct TabItem: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var url: String = BrowserStore.startPageURL
    var title: String = "Start Page"
    var faviconURL: String = ""
    var isPrivate: Bool = false
    var isLoading: Bool = false
    var progress: Double = 0
    var canGoBack: Bool = false
    var canGoForward: Bool = false
    var readerAvailable: Bool = false
    var readerActive: Bool = false
    var zoom: Double = 1.0
    var popupBlockedCount: Int = 0
}

struct HistoryEntry: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var url: String
    var title: String
    var visitedAt: Date = Date()
    var visitCount: Int = 1
}

struct BookmarkFolder: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var title: String
    var parentId: UUID? = nil
}

struct Bookmark: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var folderId: UUID? = nil
    var title: String
    var url: String
    var addedAt: Date = Date()
}

struct ReadingItem: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var url: String
    var title: String
    var excerpt: String = ""
    var addedAt: Date = Date()
    var read: Bool = false
}

struct DownloadItem: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var filename: String
    var url: String = ""
    var path: String = ""
    var received: Int64 = 0
    var total: Int64 = -1
    var finished: Bool = false
    var ok: Bool = true
    var error: String = ""
    var startedAt: Date = Date()
}

struct AutofillProfile: Codable, Equatable, Identifiable {
    var id: UUID = UUID()
    var label: String = "Home"
    var fullName: String = ""
    var email: String = ""
    var phone: String = ""
    var organization: String = ""
    var addressLine: String = ""
    var city: String = ""
    var postalCode: String = ""
    var country: String = ""

    var isEmpty: Bool {
        fullName.isEmpty && email.isEmpty && phone.isEmpty && addressLine.isEmpty
    }

    var jsonObject: [String: Any] {
        [
            "label": label, "fullName": fullName, "email": email, "phone": phone,
            "organization": organization, "addressLine": addressLine, "city": city,
            "postalCode": postalCode, "country": country
        ]
    }
}

struct InstalledExtension: Identifiable, Codable, Equatable {
    var id: String
    var name: String
    var version: String
    var manifestDescription: String
    var enabled: Bool = true
    var directoryName: String
    var hasAction: Bool = false
    var actionTitle: String = ""
    var actionPopup: String = ""
    var usesNativeWebExtension: Bool = false
}

struct ExtensionActionState: Codable, Equatable {
    var title: String = ""
    var badgeText: String = ""
    var badgeColor: String = "#d64545"
    var popup: String = ""
    var icon: String = ""
}

struct BrowserSettings: Codable, Equatable {
    var homepage: String = "about:start"
    var searchEngine: String = "duckduckgo"
    var downloadDirectory: String = ""
    var restoreSession: Bool = true
    var blockPopups: Bool = true
    var enableExtensions: Bool = true
    var enableContentBlocker: Bool = true
    var enableAutofill: Bool = true
    var saveHistory: Bool = true
    var customUserAgent: String = ""
    var sidebarVisible: Bool = true
    var readerTheme: String = "light"
    var readerFontSizePercent: Int = 100
    var shortcuts: [String: String] = ShortcutCatalog.defaults

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = BrowserSettings()
        homepage = try c.decodeIfPresent(String.self, forKey: .homepage) ?? d.homepage
        searchEngine = try c.decodeIfPresent(String.self, forKey: .searchEngine) ?? d.searchEngine
        downloadDirectory = try c.decodeIfPresent(String.self, forKey: .downloadDirectory) ?? d.downloadDirectory
        restoreSession = try c.decodeIfPresent(Bool.self, forKey: .restoreSession) ?? d.restoreSession
        blockPopups = try c.decodeIfPresent(Bool.self, forKey: .blockPopups) ?? d.blockPopups
        enableExtensions = try c.decodeIfPresent(Bool.self, forKey: .enableExtensions) ?? d.enableExtensions
        enableContentBlocker = try c.decodeIfPresent(Bool.self, forKey: .enableContentBlocker) ?? d.enableContentBlocker
        enableAutofill = try c.decodeIfPresent(Bool.self, forKey: .enableAutofill) ?? d.enableAutofill
        saveHistory = try c.decodeIfPresent(Bool.self, forKey: .saveHistory) ?? d.saveHistory
        customUserAgent = BrowserSettings.sanitizeUserAgent(try c.decodeIfPresent(String.self, forKey: .customUserAgent) ?? "")
        sidebarVisible = try c.decodeIfPresent(Bool.self, forKey: .sidebarVisible) ?? d.sidebarVisible
        readerTheme = try c.decodeIfPresent(String.self, forKey: .readerTheme) ?? d.readerTheme
        readerFontSizePercent = try c.decodeIfPresent(Int.self, forKey: .readerFontSizePercent) ?? d.readerFontSizePercent
        let storedShortcuts = try c.decodeIfPresent([String: String].self, forKey: .shortcuts) ?? [:]
        var merged = ShortcutCatalog.defaults
        for (key, value) in storedShortcuts where ShortcutCatalog.all.contains(where: { $0.id == key }) {
            if ShortcutCatalog.isValid(value) {
                merged[key] = ShortcutCatalog.normalize(value)
            }
        }
        shortcuts = merged
    }

    var searchEngineDisplayName: String {
        searchEngine == "google" ? "Google" : "DuckDuckGo"
    }

    /// Strips control characters and limits the length. Empty means the WebKit default user agent.
    static func sanitizeUserAgent(_ raw: String) -> String {
        var cleaned = ""
        for scalar in raw.unicodeScalars {
            if scalar == "\t" {
                cleaned.append(" ")
            } else if scalar.value >= 0x20 && scalar.value != 0x7f {
                cleaned.unicodeScalars.append(scalar)
            }
        }
        let trimmed = cleaned.trimmingCharacters(in: .whitespacesAndNewlines)
        return String(trimmed.prefix(512))
    }
}

// MARK: - Shortcuts

struct ShortcutDefinition: Identifiable {
    let id: String
    let title: String
    let defaultSpec: String
}

struct ParsedShortcut {
    var key: String
    var command: Bool = false
    var shift: Bool = false
    var option: Bool = false
    var control: Bool = false
}

enum ShortcutCatalog {
    static let all: [ShortcutDefinition] = [
        ShortcutDefinition(id: "newTab", title: "New Tab", defaultSpec: "cmd+t"),
        ShortcutDefinition(id: "newPrivateTab", title: "New Private Tab", defaultSpec: "cmd+shift+n"),
        ShortcutDefinition(id: "closeTab", title: "Close Tab", defaultSpec: "cmd+w"),
        ShortcutDefinition(id: "reopenTab", title: "Reopen Closed Tab", defaultSpec: "cmd+shift+t"),
        ShortcutDefinition(id: "focusAddress", title: "Open Smart Search Field", defaultSpec: "cmd+l"),
        ShortcutDefinition(id: "reload", title: "Reload Page", defaultSpec: "cmd+r"),
        ShortcutDefinition(id: "hardReload", title: "Reload Page From Origin", defaultSpec: "cmd+option+r"),
        ShortcutDefinition(id: "stop", title: "Stop Loading", defaultSpec: "escape"),
        ShortcutDefinition(id: "back", title: "Back", defaultSpec: "cmd+["),
        ShortcutDefinition(id: "forward", title: "Forward", defaultSpec: "cmd+]"),
        ShortcutDefinition(id: "find", title: "Find on Page", defaultSpec: "cmd+f"),
        ShortcutDefinition(id: "reader", title: "Show Reader", defaultSpec: "cmd+shift+r"),
        ShortcutDefinition(id: "bookmark", title: "Add Bookmark", defaultSpec: "cmd+d"),
        ShortcutDefinition(id: "addReadingList", title: "Add to Reading List", defaultSpec: "cmd+shift+d"),
        ShortcutDefinition(id: "autofill", title: "AutoFill Forms", defaultSpec: "cmd+shift+a"),
        ShortcutDefinition(id: "share", title: "Share", defaultSpec: "cmd+shift+s"),
        ShortcutDefinition(id: "zoomIn", title: "Zoom In", defaultSpec: "cmd+="),
        ShortcutDefinition(id: "zoomOut", title: "Zoom Out", defaultSpec: "cmd+-"),
        ShortcutDefinition(id: "zoomReset", title: "Actual Size", defaultSpec: "cmd+0"),
        ShortcutDefinition(id: "history", title: "Show History", defaultSpec: "cmd+y"),
        ShortcutDefinition(id: "bookmarks", title: "Show Bookmarks", defaultSpec: "cmd+option+b"),
        ShortcutDefinition(id: "readingList", title: "Show Reading List", defaultSpec: "cmd+option+l"),
        ShortcutDefinition(id: "downloads", title: "Show Downloads", defaultSpec: "cmd+option+j"),
        ShortcutDefinition(id: "settings", title: "Settings", defaultSpec: "cmd+,"),
        ShortcutDefinition(id: "toggleSidebar", title: "Show/Hide Sidebar", defaultSpec: "cmd+shift+l")
    ]

    static let defaults: [String: String] = {
        var result: [String: String] = [:]
        for def in all { result[def.id] = normalize(def.defaultSpec) }
        return result
    }()

    static func normalize(_ spec: String) -> String {
        let parsed = parse(spec)
        var parts: [String] = []
        if parsed.control { parts.append("ctrl") }
        if parsed.option { parts.append("option") }
        if parsed.shift { parts.append("shift") }
        if parsed.command { parts.append("cmd") }
        parts.append(parsed.key)
        return parts.joined(separator: "+")
    }

    static func isValid(_ spec: String) -> Bool {
        let parsed = parse(spec)
        return !parsed.key.isEmpty
    }

    static func parse(_ spec: String) -> ParsedShortcut {
        let pieces = spec.lowercased().split(separator: "+").map { String($0).trimmingCharacters(in: .whitespaces) }
        var key = ""
        var result = ParsedShortcut(key: "")
        for (index, piece) in pieces.enumerated() {
            if index == pieces.count - 1 {
                key = piece
                continue
            }
            switch piece {
            case "cmd", "command", "primary": result.command = true
            case "shift": result.shift = true
            case "option", "alt", "opt": result.option = true
            case "ctrl", "control": result.control = true
            default: break
            }
        }
        if key == "plus" || key == "+" { key = "=" }
        if key == "minus" { key = "-" }
        if key == "return" { key = "enter" }
        if key == "esc" { key = "escape" }
        result.key = key
        return result
    }

    static func display(_ spec: String) -> String {
        let parsed = parse(spec)
        var out = ""
        if parsed.control { out += "\u{2303}" }
        if parsed.option { out += "\u{2325}" }
        if parsed.shift { out += "\u{21E7}" }
        if parsed.command { out += "\u{2318}" }
        switch parsed.key {
        case "escape": out += "\u{238B}"
        case "enter": out += "\u{21A9}"
        case "tab": out += "\u{21E5}"
        case "space": out += "Space"
        default: out += parsed.key.uppercased()
        }
        return out
    }

    static func eventModifiers(_ parsed: ParsedShortcut) -> EventModifiers {
        var modifiers: EventModifiers = []
        if parsed.command { modifiers.insert(.command) }
        if parsed.shift { modifiers.insert(.shift) }
        if parsed.option { modifiers.insert(.option) }
        if parsed.control { modifiers.insert(.control) }
        return modifiers
    }
}

// MARK: - Navigation helpers

enum BrowserURL {
    static func isStartPage(_ url: String) -> Bool {
        url.hasPrefix("safari-start://")
    }

    static func isWebURL(_ url: String) -> Bool {
        let lower = url.lowercased()
        return lower.hasPrefix("http://") || lower.hasPrefix("https://")
    }

    static func host(_ url: String) -> String {
        if let parsed = URL(string: url), let host = parsed.host {
            return host
        }
        return ""
    }

    static func isSecure(_ url: String) -> Bool {
        url.lowercased().hasPrefix("https://")
    }

    static func startPageSubpage(_ url: String) -> String? {
        guard let parsed = URL(string: url), parsed.scheme == "safari-start" else { return nil }
        let path = parsed.path.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased()
        if path == "history" || path == "bookmarks" || path == "reading" || path == "downloads" || path == "settings" || path == "private" {
            return path
        }
        return nil
    }

    static func resolveInput(_ raw: String, searchEngine: String) -> URL? {
        let text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if text.isEmpty { return nil }
        if text == "about:start" || text == "safari-start://start" || text == "safari-start://start/" {
            return URL(string: BrowserStore.startPageURL)
        }
        let lower = text.lowercased()
        if lower.hasPrefix("http://") || lower.hasPrefix("https://") || lower.hasPrefix("safari-start://") || lower.hasPrefix("about:") {
            if let url = URL(string: text), url.scheme != nil { return url }
            return nil
        }
        if lower.hasPrefix("file://") {
            return URL(string: text)
        }
        let hasSpace = text.contains(" ")
        let looksLikeHost = !hasSpace && text.contains(".") && !text.hasPrefix(".") && !text.hasSuffix(".")
        let localhost = lower == "localhost" || lower.hasPrefix("localhost:") || lower.hasPrefix("127.0.0.1")
        if (looksLikeHost || localhost) && !text.contains("@") {
            let candidate = "https://" + text
            if URL(string: candidate) != nil { return URL(string: candidate) }
        }
        if looksLikeHost && text.contains("@") {
            return URL(string: "https://" + text)
        }
        return searchURL(for: text, searchEngine: searchEngine)
    }

    static func searchURL(for query: String, searchEngine: String) -> URL? {
        var allowed = CharacterSet.urlQueryAllowed
        allowed.remove(charactersIn: "&+=?")
        let encoded = query.addingPercentEncoding(withAllowedCharacters: allowed) ?? query
        let template = searchEngine == "google"
            ? "https://www.google.com/search?q=%@"
            : "https://duckduckgo.com/?q=%@&ia=web"
        return URL(string: String(format: template, encoded))
    }
}

// MARK: - Store

final class BrowserStore: ObservableObject {
    static let startPageURL = "safari-start://start/"

    @Published var tabs: [TabItem] = []
    @Published var activeTabID: UUID? = nil
    @Published var settings: BrowserSettings = BrowserSettings() {
        didSet {
            if oldValue != settings {
                saveSettings()
                if oldValue.customUserAgent != settings.customUserAgent {
                    controllers.setUserAgent(settings.customUserAgent)
                }
            }
        }
    }
    @Published var history: [HistoryEntry] = []
    @Published var bookmarkFolders: [BookmarkFolder] = []
    @Published var bookmarks: [Bookmark] = []
    @Published var readingList: [ReadingItem] = []
    @Published var downloads: [DownloadItem] = []
    @Published var autofillProfiles: [AutofillProfile] = []
    @Published var extensions: [InstalledExtension] = []

    // Transient UI state
    @Published var showFindBar: Bool = false
    @Published var findQuery: String = ""
    @Published var findCount: Int = 0
    @Published var findIndex: Int = -1
    @Published var findMatchCase: Bool = false
    @Published var hoverLink: String = ""
    @Published var toastMessage: String = ""
    @Published var addressFocusRequest: Int = 0
    @Published var showSidebar: Bool = false
    @Published var addressText: String = ""

    let paths: AppPaths
    let controllers = TabControllerRegistry()
    let extensions_: ExtensionManager

    private var closedTabs: [TabItem] = []
    private var toastWorkItem: DispatchWorkItem?
    private var saveWorkItems: [String: DispatchWorkItem] = [:]

    init() {
        paths = AppPaths()
        extensions_ = ExtensionManager(paths: paths)
        loadAll()
        if settings.downloadDirectory.isEmpty {
            settings.downloadDirectory = paths.downloadsDir.path
        }
        showSidebar = settings.sidebarVisible
        restoreOrCreateSession()
        controllers.configure(store: self)
        extensions_.configure(store: self)
    }

    // MARK: Paths

    struct AppPaths {
        let baseDir: URL
        let extensionsDir: URL
        let documentsDir: URL
        let downloadsDir: URL

        init() {
            let fm = FileManager.default
            let support = (try? fm.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true))
                ?? fm.temporaryDirectory
            baseDir = support.appendingPathComponent("WebKitBrowser", isDirectory: true)
            extensionsDir = baseDir.appendingPathComponent("extensions", isDirectory: true)
            documentsDir = (try? fm.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: true))
                ?? fm.temporaryDirectory
            downloadsDir = documentsDir.appendingPathComponent("Downloads", isDirectory: true)
            for dir in [baseDir, extensionsDir, downloadsDir] {
                try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
            }
        }

        func file(_ name: String) -> URL { baseDir.appendingPathComponent(name) }
    }

    // MARK: Persistence

    private func loadJSON<T: Decodable>(_ type: T.Type, _ url: URL) -> T? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        return try? decoder.decode(type, from: data)
    }

    private func writeJSON<T: Encodable>(_ value: T, _ url: URL) {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        encoder.dateEncodingStrategy = .iso8601
        guard let data = try? encoder.encode(value) else { return }
        try? data.write(to: url, options: .atomic)
    }

    private func scheduleSave(_ key: String, _ work: @escaping () -> Void) {
        saveWorkItems[key]?.cancel()
        let item = DispatchWorkItem { [weak self] in
            guard self != nil else { return }
            work()
        }
        saveWorkItems[key] = item
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.35, execute: item)
    }

    func saveSettings() { writeJSON(settings, paths.file("settings.json")) }
    func saveHistory() {
        let snapshot = history
        let url = paths.file("history.json")
        scheduleSave("history") { Self.write(snapshot, url) }
    }
    func saveBookmarks() {
        let payload = BookmarkPayload(bookmarks: bookmarks, folders: bookmarkFolders, readingList: readingList)
        writeJSON(payload, paths.file("bookmarks.json"))
    }
    func saveDownloads() { writeJSON(downloads, paths.file("downloads.json")) }
    func saveAutofill() { writeJSON(autofillProfiles, paths.file("autofill.json")) }
    func saveExtensions() { writeJSON(extensions, paths.file("extensions.json")) }

    private static func write<T: Encodable>(_ value: T, _ url: URL) {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        encoder.dateEncodingStrategy = .iso8601
        if let data = try? encoder.encode(value) {
            try? data.write(to: url, options: .atomic)
        }
    }

    private struct BookmarkPayload: Codable {
        var bookmarks: [Bookmark]
        var folders: [BookmarkFolder]
        var readingList: [ReadingItem]
    }

    private struct SessionPayload: Codable {
        var tabs: [TabItem]
        var activeIndex: Int
    }

    private func loadAll() {
        if let s = loadJSON(BrowserSettings.self, paths.file("settings.json")) { settings = s }
        history = loadJSON([HistoryEntry].self, paths.file("history.json")) ?? []
        if let payload = loadJSON(BookmarkPayload.self, paths.file("bookmarks.json")) {
            bookmarks = payload.bookmarks
            bookmarkFolders = payload.folders
            readingList = payload.readingList
        }
        downloads = loadJSON([DownloadItem].self, paths.file("downloads.json")) ?? []
        autofillProfiles = loadJSON([AutofillProfile].self, paths.file("autofill.json")) ?? []
        extensions = loadJSON([InstalledExtension].self, paths.file("extensions.json")) ?? []
    }

    func saveSession() {
        let saved = tabs.filter { !$0.isPrivate }
        let activeIndex = tabs.firstIndex(where: { $0.id == activeTabID }).map { idx -> Int in
            var count = 0
            for i in 0..<min(idx, tabs.count) where !tabs[i].isPrivate { count += 1 }
            return count
        } ?? 0
        let payload = SessionPayload(tabs: saved, activeIndex: activeIndex)
        writeJSON(payload, paths.file("session.json"))
    }

    private func restoreOrCreateSession() {
        if settings.restoreSession, let payload = loadJSON(SessionPayload.self, paths.file("session.json")), !payload.tabs.isEmpty {
            tabs = payload.tabs.map { var t = $0; t.isLoading = false; t.progress = 0; t.isPrivate = false; return t }
            let idx = max(0, min(payload.activeIndex, tabs.count - 1))
            activeTabID = tabs[idx].id
        } else {
            let tab = TabItem()
            tabs = [tab]
            activeTabID = tab.id
        }
    }

    // MARK: Tabs

    var activeTab: TabItem? {
        get { tabs.first(where: { $0.id == activeTabID }) }
        set {
            guard let newValue = newValue, let idx = tabs.firstIndex(where: { $0.id == newValue.id }) else { return }
            tabs[idx] = newValue
        }
    }

    var activeTabIndex: Int {
        tabs.firstIndex(where: { $0.id == activeTabID }) ?? 0
    }

    @discardableResult
    func newTab(url: String = BrowserStore.startPageURL, privateMode: Bool = false, select: Bool = true) -> UUID {
        let tab = TabItem(url: url, title: BrowserURL.isStartPage(url) ? "Start Page" : "", isPrivate: privateMode)
        tabs.append(tab)
        if select {
            activeTabID = tab.id
        }
        if !BrowserURL.isStartPage(url) {
            loadTab(tab.id, urlString: url)
        } else if select {
            addressText = ""
        }
        if !privateMode { saveSession() }
        return tab.id
    }

    func selectTab(_ id: UUID) {
        guard tabs.contains(where: { $0.id == id }) else { return }
        activeTabID = id
        if let tab = tabs.first(where: { $0.id == id }) {
            addressText = BrowserURL.isStartPage(tab.url) ? "" : displayURL(tab.url)
        }
        hoverLink = ""
        saveSession()
    }

    func closeTab(_ id: UUID) {
        guard let idx = tabs.firstIndex(where: { $0.id == id }) else { return }
        let closed = tabs[idx]
        if !closed.isPrivate {
            closedTabs.append(closed)
            if closedTabs.count > 20 { closedTabs.removeFirst() }
        }
        controllers.remove(id)
        tabs.remove(at: idx)
        if tabs.isEmpty {
            let tab = TabItem()
            tabs = [tab]
            activeTabID = tab.id
        } else if activeTabID == id {
            let newIndex = min(idx, tabs.count - 1)
            activeTabID = tabs[newIndex].id
        }
        if let active = activeTab {
            addressText = BrowserURL.isStartPage(active.url) ? "" : displayURL(active.url)
        }
        saveSession()
    }

    func reopenClosedTab() {
        guard let tab = closedTabs.popLast() else { return }
        var restored = tab
        restored.id = UUID()
        tabs.append(restored)
        activeTabID = restored.id
        if !BrowserURL.isStartPage(restored.url) {
            loadTab(restored.id, urlString: restored.url)
        }
        saveSession()
    }

    func updateTab(_ id: UUID, _ mutate: (inout TabItem) -> Void) {
        guard let idx = tabs.firstIndex(where: { $0.id == id }) else { return }
        mutate(&tabs[idx])
    }

    func mutateActiveTab(_ mutate: (inout TabItem) -> Void) {
        guard let id = activeTabID else { return }
        updateTab(id, mutate)
    }

    func displayURL(_ url: String) -> String {
        if url.isEmpty { return "" }
        if let parsed = URL(string: url), let host = parsed.host {
            var out = host
            if let port = parsed.port, port != 80, port != 443 { out += ":\(port)" }
            let path = parsed.path
            if !path.isEmpty && path != "/" { out += path }
            if let query = parsed.query, !query.isEmpty { out += "?" + query }
            return out
        }
        return url
    }

    // MARK: Navigation

    func submitAddress(_ text: String) {
        guard let url = BrowserURL.resolveInput(text, searchEngine: settings.searchEngine) else { return }
        guard let id = activeTabID else { return }
        navigateActive(to: url.absoluteString)
        _ = id
    }

    func navigateActive(to url: String) {
        guard let id = activeTabID else { return }
        loadTab(id, urlString: url)
    }

    func loadTab(_ id: UUID, urlString: String) {
        guard let url = URL(string: urlString) else { return }
        if BrowserURL.isStartPage(urlString) {
            updateTab(id) { $0.url = urlString; $0.title = "Start Page"; $0.isLoading = false; $0.progress = 0; $0.readerAvailable = false; $0.readerActive = false; $0.popupBlockedCount = 0; $0.faviconURL = "" }
            controllers.controller(for: id, createIfNeeded: true)?.loadStartPage(urlString)
            if activeTabID == id { addressText = "" }
            return
        }
        if let sub = BrowserURL.startPageSubpage(urlString) {
            handleInternalLink(sub)
            return
        }
        if urlString.lowercased().hasPrefix("mailto:") || urlString.lowercased().hasPrefix("tel:") {
            UIApplication.shared.open(url)
            return
        }
        controllers.controller(for: id, createIfNeeded: true)?.load(url: url)
        if activeTabID == id {
            addressText = displayURL(urlString)
        }
    }

    func handleInternalLink(_ sub: String) {
        switch sub {
        case "private":
            newTab(url: BrowserStore.startPageURL, privateMode: true, select: true)
        case "history":
            NotificationCenter.default.post(name: .wbOpenHistory, object: nil)
        case "bookmarks":
            NotificationCenter.default.post(name: .wbOpenBookmarks, object: nil)
        case "reading":
            NotificationCenter.default.post(name: .wbOpenReadingList, object: nil)
        case "downloads":
            NotificationCenter.default.post(name: .wbOpenDownloads, object: nil)
        case "settings":
            NotificationCenter.default.post(name: .wbOpenSettings, object: nil)
        default:
            break
        }
    }

    func goBack() { activeTabID.flatMap { controllers.controller(for: $0)?.goBack() } }
    func goForward() { activeTabID.flatMap { controllers.controller(for: $0)?.goForward() } }
    func reload() {
        guard let tab = activeTab else { return }
        if BrowserURL.isStartPage(tab.url) {
            controllers.controller(for: tab.id)?.loadStartPage(tab.url)
        } else {
            controllers.controller(for: tab.id)?.reload()
        }
    }
    func hardReload() {
        guard let tab = activeTab else { return }
        if BrowserURL.isStartPage(tab.url) {
            controllers.controller(for: tab.id)?.loadStartPage(tab.url)
        } else {
            controllers.controller(for: tab.id)?.reloadFromOrigin()
        }
    }
    func stopLoading() {
        guard let tab = activeTab else { return }
        if tab.isLoading {
            controllers.controller(for: tab.id)?.stopLoading()
        } else if showFindBar {
            closeFind()
        }
    }

    // MARK: Zoom

    func zoomIn() { zoomActive(by: 1.1) }
    func zoomOut() { zoomActive(by: 1 / 1.1) }
    func zoomReset() { setZoom(1.0) }

    private func zoomActive(by factor: Double) {
        guard let tab = activeTab else { return }
        let next = min(3.0, max(0.5, tab.zoom * factor))
        setZoom(next)
    }

    func setZoom(_ zoom: Double) {
        guard let id = activeTabID else { return }
        updateTab(id) { $0.zoom = zoom }
        controllers.controller(for: id)?.setZoom(zoom)
    }

    // MARK: History

    func recordVisit(url: String, title: String) {
        guard settings.saveHistory, BrowserURL.isWebURL(url) else { return }
        if let idx = history.firstIndex(where: { $0.url == url }) {
            history[idx].visitedAt = Date()
            history[idx].visitCount += 1
            if !title.isEmpty { history[idx].title = title }
            let entry = history.remove(at: idx)
            history.insert(entry, at: 0)
        } else {
            history.insert(HistoryEntry(url: url, title: title.isEmpty ? url : title), at: 0)
            if history.count > 2000 { history.removeLast(history.count - 2000) }
        }
        saveHistory()
    }

    func clearHistory() {
        history.removeAll()
        saveHistory()
    }

    // MARK: Bookmarks & Reading List

    func toggleBookmark(url: String, title: String) {
        guard BrowserURL.isWebURL(url) else { return }
        if let idx = bookmarks.firstIndex(where: { $0.url == url }) {
            bookmarks.remove(at: idx)
            showToast("Removed Bookmark")
        } else {
            bookmarks.append(Bookmark(title: title.isEmpty ? url : title, url: url))
            showToast("Bookmark Added")
        }
        saveBookmarks()
    }

    func toggleActiveBookmark() {
        guard let tab = activeTab, BrowserURL.isWebURL(tab.url) else { return }
        toggleBookmark(url: tab.url, title: tab.title)
    }

    func addReadingItem(url: String, title: String, excerpt: String = "") {
        guard BrowserURL.isWebURL(url) else { return }
        if readingList.contains(where: { $0.url == url }) {
            showToast("Already in Reading List")
            return
        }
        readingList.insert(ReadingItem(url: url, title: title.isEmpty ? url : title, excerpt: excerpt), at: 0)
        saveBookmarks()
        showToast("Added to Reading List")
    }

    func addActiveToReadingList() {
        guard let id = activeTabID, let tab = activeTab else { return }
        controllers.controller(for: id)?.captureReaderExcerpt { [weak self] excerpt in
            self?.addReadingItem(url: tab.url, title: tab.title, excerpt: excerpt)
        }
    }

    func addFolder(named title: String, parent: UUID? = nil) {
        bookmarkFolders.append(BookmarkFolder(title: title, parentId: parent))
        saveBookmarks()
    }

    func removeFolder(_ id: UUID) {
        bookmarkFolders.removeAll(where: { $0.id == id })
        for idx in bookmarkFolders.indices where bookmarkFolders[idx].parentId == id {
            bookmarkFolders[idx].parentId = nil
        }
        for idx in bookmarks.indices where bookmarks[idx].folderId == id {
            bookmarks[idx].folderId = nil
        }
        saveBookmarks()
    }

    func moveBookmark(_ id: UUID, to folder: UUID?) {
        guard let idx = bookmarks.firstIndex(where: { $0.id == id }) else { return }
        bookmarks[idx].folderId = folder
        saveBookmarks()
    }

    func topSites() -> [Bookmark] {
        var seen = Set<String>()
        var sites: [Bookmark] = []
        let barBookmarks = bookmarks.filter { $0.folderId == nil }.sorted { $0.addedAt > $1.addedAt }
        for b in barBookmarks where !seen.contains(b.url) {
            seen.insert(b.url)
            sites.append(b)
        }
        let frequent = history.sorted { ($0.visitCount, $0.visitedAt) > ($1.visitCount, $1.visitedAt) }
        for h in frequent where !seen.contains(h.url) {
            seen.insert(h.url)
            sites.append(Bookmark(title: h.title, url: h.url))
            if sites.count >= 8 { break }
        }
        return Array(sites.prefix(8))
    }

    // MARK: AutoFill

    func applyAutofillToActive() {
        guard let id = activeTabID, let profile = defaultAutofillProfile() else {
            showToast("Add an AutoFill profile in Settings")
            return
        }
        controllers.controller(for: id)?.applyAutofill(profile)
    }

    func defaultAutofillProfile() -> AutofillProfile? {
        autofillProfiles.first(where: { !$0.isEmpty })
    }

    func saveAutofillProfile(_ profile: AutofillProfile) {
        if let idx = autofillProfiles.firstIndex(where: { $0.id == profile.id }) {
            autofillProfiles[idx] = profile
        } else {
            autofillProfiles.append(profile)
        }
        saveAutofill()
    }

    func removeAutofillProfile(_ id: UUID) {
        autofillProfiles.removeAll(where: { $0.id == id })
        saveAutofill()
    }

    // MARK: Find

    func openFind() {
        guard let tab = activeTab, !BrowserURL.isStartPage(tab.url) else { return }
        showFindBar = true
        findCount = 0
        findIndex = -1
        if !findQuery.isEmpty { updateFind(forward: true, newQuery: true) }
    }

    func closeFind() {
        showFindBar = false
        findCount = 0
        findIndex = -1
        activeTabID.flatMap { controllers.controller(for: $0)?.clearFind() }
    }

    func setFindQuery(_ query: String) {
        findQuery = query
        updateFind(forward: true, newQuery: true)
    }

    func findNext() { updateFind(forward: true, newQuery: false) }
    func findPrevious() { updateFind(forward: false, newQuery: false) }

    private func updateFind(forward: Bool, newQuery: Bool) {
        guard let id = activeTabID, let controller = controllers.controller(for: id) else { return }
        if findQuery.isEmpty {
            controller.clearFind()
            findCount = 0
            findIndex = -1
            return
        }
        controller.find(query: findQuery, forward: forward, matchCase: findMatchCase) { [weak self] count, index in
            self?.findCount = count
            self?.findIndex = index
        }
    }

    // MARK: Reader

    func toggleReaderForActive() {
        guard let id = activeTabID, let tab = activeTab else { return }
        if tab.readerActive {
            controllers.controller(for: id)?.closeReader()
            updateTab(id) { $0.readerActive = false }
        } else if tab.readerAvailable {
            controllers.controller(for: id)?.openReader(theme: settings.readerTheme, fontSizePercent: settings.readerFontSizePercent)
            updateTab(id) { $0.readerActive = true }
        } else {
            showToast("Reader is not available on this page")
        }
    }

    func readerStateChanged(tabID: UUID, available: Bool, active: Bool) {
        updateTab(tabID) { tab in
            tab.readerAvailable = available
            tab.readerActive = active
        }
    }

    // MARK: Downloads

    func downloadsDirectory() -> URL {
        if !settings.downloadDirectory.isEmpty {
            let url = URL(fileURLWithPath: settings.downloadDirectory, isDirectory: true)
            try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
            return url
        }
        return paths.downloadsDir
    }

    func uniqueDownloadURL(filename: String) -> URL {
        let dir = downloadsDirectory()
        let sanitized = filename.replacingOccurrences(of: "/", with: "_").replacingOccurrences(of: ":", with: "_")
        let base = sanitized.isEmpty ? "download" : sanitized
        var candidate = dir.appendingPathComponent(base)
        let ext = (base as NSString).pathExtension
        let stem = (base as NSString).deletingPathExtension
        var counter = 1
        while FileManager.default.fileExists(atPath: candidate.path) {
            let name = ext.isEmpty ? "\(stem)-\(counter)" : "\(stem)-\(counter).\(ext)"
            candidate = dir.appendingPathComponent(name)
            counter += 1
        }
        return candidate
    }

    func beginDownload(url: String, filename: String) -> DownloadItem {
        let destination = uniqueDownloadURL(filename: filename)
        let item = DownloadItem(filename: destination.lastPathComponent, url: url, path: destination.path)
        downloads.insert(item, at: 0)
        saveDownloads()
        return item
    }

    func updateDownload(id: UUID, received: Int64? = nil, total: Int64? = nil, finished: Bool? = nil, ok: Bool? = nil, error: String? = nil, path: String? = nil) {
        guard let idx = downloads.firstIndex(where: { $0.id == id }) else { return }
        if let v = received { downloads[idx].received = v }
        if let v = total { downloads[idx].total = v }
        if let v = finished { downloads[idx].finished = v }
        if let v = ok { downloads[idx].ok = v }
        if let v = error { downloads[idx].error = v }
        if let v = path { downloads[idx].path = v }
        scheduleSave("downloads") { [weak self] in self?.saveDownloads() }
    }

    func removeDownload(_ id: UUID) {
        downloads.removeAll(where: { $0.id == id })
        saveDownloads()
    }

    // MARK: Toast

    func showToast(_ message: String, duration: TimeInterval = 2.2) {
        toastMessage = message
        toastWorkItem?.cancel()
        let item = DispatchWorkItem { [weak self] in
            if self?.toastMessage == message { self?.toastMessage = "" }
        }
        toastWorkItem = item
        DispatchQueue.main.asyncAfter(deadline: .now() + duration, execute: item)
    }

    // MARK: Sidebar

    func toggleSidebar() {
        showSidebar.toggle()
        settings.sidebarVisible = showSidebar
    }

    // MARK: Shortcuts

    func performShortcut(_ id: String) {
        switch id {
        case "newTab": newTab()
        case "newPrivateTab": newTab(url: BrowserStore.startPageURL, privateMode: true, select: true)
        case "closeTab": if let id = activeTabID { closeTab(id) }
        case "reopenTab": reopenClosedTab()
        case "focusAddress": addressFocusRequest += 1
        case "reload": reload()
        case "hardReload": hardReload()
        case "stop": stopLoading()
        case "back": goBack()
        case "forward": goForward()
        case "find": openFind()
        case "reader": toggleReaderForActive()
        case "bookmark": toggleActiveBookmark()
        case "addReadingList": addActiveToReadingList()
        case "autofill": applyAutofillToActive()
        case "share": NotificationCenter.default.post(name: .wbOpenShare, object: nil)
        case "zoomIn": zoomIn()
        case "zoomOut": zoomOut()
        case "zoomReset": zoomReset()
        case "history": NotificationCenter.default.post(name: .wbOpenHistory, object: nil)
        case "bookmarks": NotificationCenter.default.post(name: .wbOpenBookmarks, object: nil)
        case "readingList": NotificationCenter.default.post(name: .wbOpenReadingList, object: nil)
        case "downloads": NotificationCenter.default.post(name: .wbOpenDownloads, object: nil)
        case "settings": NotificationCenter.default.post(name: .wbOpenSettings, object: nil)
        case "toggleSidebar": toggleSidebar()
        default: break
        }
    }

    func keyEquivalent(for actionID: String) -> (KeyEquivalent, EventModifiers) {
        let spec = settings.shortcuts[actionID] ?? ShortcutCatalog.defaults[actionID] ?? "cmd+l"
        let parsed = ShortcutCatalog.parse(spec)
        let key: KeyEquivalent
        switch parsed.key {
        case "escape": key = .escape
        case "enter": key = .return
        case "tab": key = .tab
        case "space": key = .space
        case "left": key = .leftArrow
        case "right": key = .rightArrow
        case "up": key = .upArrow
        case "down": key = .downArrow
        case "delete", "backspace": key = .delete
        default:
            if let ch = parsed.key.first {
                key = KeyEquivalent(ch)
            } else {
                key = "l"
            }
        }
        return (key, ShortcutCatalog.eventModifiers(parsed))
    }

    // MARK: Share

    func shareItems() -> [Any] {
        guard let tab = activeTab else { return [] }
        if BrowserURL.isWebURL(tab.url) {
            var items: [Any] = [URL(string: tab.url)!]
            if !tab.title.isEmpty { items.append(tab.title) }
            return items
        }
        return ["WebKit Browser"]
    }
}

extension Notification.Name {
    static let wbOpenHistory = Notification.Name("wb.open.history")
    static let wbOpenBookmarks = Notification.Name("wb.open.bookmarks")
    static let wbOpenReadingList = Notification.Name("wb.open.readingList")
    static let wbOpenDownloads = Notification.Name("wb.open.downloads")
    static let wbOpenSettings = Notification.Name("wb.open.settings")
    static let wbOpenShare = Notification.Name("wb.open.share")
}
