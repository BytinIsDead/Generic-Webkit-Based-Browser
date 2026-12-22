import Foundation
import WebKit

// MARK: - Manifest model

struct ExtensionManifestLite {
    let id: String
    let directoryName: String
    let directoryURL: URL
    let raw: [String: Any]
    let name: String
    let version: String
    let detail: String
    let manifestVersion: Int
    let permissions: [String]
    let contentScripts: [[String: Any]]
    let backgroundScripts: [String]
    let backgroundPage: String
    let hasAction: Bool
    let actionTitle: String
    let actionPopup: String
    let messages: [String: Any]
    let resolvedManifest: [String: Any]
}

private final class WeakWebView {
    weak var view: WKWebView?
    init(_ view: WKWebView?) { self.view = view }
}

private struct ExtensionContextInfo {
    let extId: String
    let contextId: String
    let type: String
    let webView: WeakWebView
    let tabID: UUID?
}

private struct PendingMessage {
    let extId: String
    let requesterCtx: String
    let requestId: Int
    let requesterWebView: WeakWebView
}

private enum ExtensionReply {
    case ok(Any)
    case error(String)
    case deferred
}

private final class PopupBox {
    let view: WKWebView
    let observer: ExtensionPageObserver
    let handler: ExtensionSchemeHandler
    init(view: WKWebView, observer: ExtensionPageObserver, handler: ExtensionSchemeHandler) {
        self.view = view
        self.observer = observer
        self.handler = handler
    }
}

final class ExtensionPageObserver: NSObject, WKNavigationDelegate {
    weak var manager: ExtensionManager?
    var extId: String = ""
    var isPopup: Bool = false
    var pageKind: String = "background"

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        manager?.extensionPageDidLoad(webView: webView, extId: extId, isPopup: isPopup, kind: pageKind)
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) {}
    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {}
}

// MARK: - URL scheme handler for safari-ext://

final class ExtensionSchemeHandler: NSObject, WKURLSchemeHandler {
    weak var manager: ExtensionManager?

    init(manager: ExtensionManager) {
        self.manager = manager
    }

    func webView(_ webView: WKWebView, start urlSchemeTask: WKURLSchemeTask) {
        guard let manager = manager, let url = urlSchemeTask.request.url,
              let resource = manager.resource(forSchemeURL: url) else {
            urlSchemeTask.didFailWithError(NSError(domain: NSURLErrorDomain, code: NSURLErrorFileDoesNotExist, userInfo: [NSLocalizedDescriptionKey: "Extension resource not found"]))
            return
        }
        let isText = resource.mime.hasPrefix("text/") || resource.mime.contains("json") || resource.mime.contains("javascript") || resource.mime.contains("svg")
        let response = URLResponse(url: url, mimeType: resource.mime, expectedContentLength: resource.data.count, textEncodingName: isText ? "utf-8" : nil)
        urlSchemeTask.didReceive(response)
        urlSchemeTask.didReceive(resource.data)
        urlSchemeTask.didFinish()
    }

    func webView(_ webView: WKWebView, stop urlSchemeTask: WKURLSchemeTask) {}
}

// MARK: - ExtensionManager

final class ExtensionManager: NSObject, WKScriptMessageHandler {
    private let paths: BrowserStore.AppPaths
    private weak var store: BrowserStore?

    private var manifests: [String: ExtensionManifestLite] = [:]
    private var contexts: [String: ExtensionContextInfo] = [:]
    private var storage: [String: [String: [String: Any]]] = [:]
    private var actionStates: [String: ExtensionActionState] = [:]
    private var pendingMessages: [String: PendingMessage] = [:]
    private var messageCounter = 0

    private var backgroundViews: [String: WKWebView] = [:]
    private var backgroundObservers: [String: ExtensionPageObserver] = [:]
    private var popupBoxes: [String: PopupBox] = [:]

    private var nativeLoadedIDs: Set<String> = []
    private var nativeReloadWorkItem: DispatchWorkItem?

    // Content blocker
    private var contentControllers = NSHashTable<WKUserContentController>.weakObjects()
    private var contentRuleLists: [WKContentRuleList] = []
    private var fallbackBlockerScript: WKUserScript?
    private var blockerCompiled = false
    private var blockerCompiling = false
    private var blockerAdded = false

    private var configured = false

    init(paths: BrowserStore.AppPaths) {
        self.paths = paths
        super.init()
    }

    // MARK: Setup

    func configure(store: BrowserStore) {
        self.store = store
        loadState()
        installBundledExtensionsIfNeeded()
        syncInstalledExtensions()
        reloadManifests()
        startExtensionHosts()
        configured = true
    }

    private var usesNativeWebExtension: Bool {
        WBNativeExtensions.shared.available
    }

    /// Extensions handled by the system WKWebExtension (iOS 18.4+). Everything else runs through
    /// the built-in Manifest V2 runtime below.
    private func isNativeManaged(_ extId: String) -> Bool {
        usesNativeWebExtension && nativeLoadedIDs.contains(extId)
    }

    private func isEnabled(_ extId: String) -> Bool {
        guard let store = store, store.settings.enableExtensions else { return false }
        return store.extensions.first(where: { $0.id == extId })?.enabled ?? false
    }

    private func installBundledExtensionsIfNeeded() {
        let fm = FileManager.default
        guard let root = Bundle.main.url(forResource: "extensions", withExtension: nil) else { return }
        let names = ["reading-tint", "link-collector"]
        var changed = false
        for name in names {
            let source = root.appendingPathComponent(name, isDirectory: true)
            let destination = paths.extensionsDir.appendingPathComponent(name, isDirectory: true)
            if !fm.fileExists(atPath: destination.path) && fm.fileExists(atPath: source.path) {
                do {
                    try fm.copyItem(at: source, to: destination)
                    changed = true
                } catch {
                    // Ignore copy errors; the extension simply stays unavailable.
                }
            }
        }
        if changed { _ = fm }
        _ = fm
    }

    private func syncInstalledExtensions() {
        guard let store = store else { return }
        let fm = FileManager.default
        let dirs = (try? fm.contentsOfDirectory(at: paths.extensionsDir, includingPropertiesForKeys: nil)) ?? []
        var records = store.extensions
        var seen = Set<String>()
        for dir in dirs {
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: dir.path, isDirectory: &isDir), isDir.boolValue else { continue }
            let manifestURL = dir.appendingPathComponent("manifest.json")
            guard let data = try? Data(contentsOf: manifestURL),
                  let raw = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { continue }
            let dirName = dir.lastPathComponent
            let id = ExtensionID.make(fromDirectoryName: dirName)
            seen.insert(id)
            let lite = makeManifestLite(id: id, dirName: dirName, dirURL: dir, raw: raw)
            if let idx = records.firstIndex(where: { $0.id == id }) {
                records[idx].name = lite.name
                records[idx].version = lite.version
                records[idx].manifestDescription = lite.detail
                records[idx].directoryName = dirName
                records[idx].hasAction = lite.hasAction
                records[idx].actionTitle = lite.actionTitle
                records[idx].actionPopup = lite.actionPopup
            } else {
                records.append(InstalledExtension(id: id, name: lite.name, version: lite.version, manifestDescription: lite.detail, enabled: true, directoryName: dirName, hasAction: lite.hasAction, actionTitle: lite.actionTitle, actionPopup: lite.actionPopup, usesNativeWebExtension: false))
            }
        }
        // Remove records whose directory disappeared.
        records.removeAll(where: { !seen.contains($0.id) })
        if records != store.extensions {
            store.extensions = records
            store.saveExtensions()
        }
        for idx in records.indices {
            let native = usesNativeWebExtension
            if records[idx].usesNativeWebExtension != native {
                records[idx].usesNativeWebExtension = native
                store.extensions[idx].usesNativeWebExtension = native
            }
        }
    }

    func reloadManifests() {
        manifests.removeAll()
        let fm = FileManager.default
        let dirs = (try? fm.contentsOfDirectory(at: paths.extensionsDir, includingPropertiesForKeys: nil)) ?? []
        for dir in dirs {
            let manifestURL = dir.appendingPathComponent("manifest.json")
            guard let data = try? Data(contentsOf: manifestURL),
                  let raw = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { continue }
            let dirName = dir.lastPathComponent
            let id = ExtensionID.make(fromDirectoryName: dirName)
            if !(raw["manifest_version"] is NSNumber) { continue }
            manifests[id] = makeManifestLite(id: id, dirName: dirName, dirURL: dir, raw: raw)
        }
    }

    /// Called after Settings toggles extensions or an extension is installed/removed.
    func extensionsDidChange() {
        reloadManifests()
        tearDownExtensionHosts()
        startExtensionHosts()
        store?.controllers.reloadAllExtensionContent()
    }

    // MARK: Manifest parsing

    private func makeManifestLite(id: String, dirName: String, dirURL: URL, raw: [String: Any]) -> ExtensionManifestLite {
        let manifestVersion = (raw["manifest_version"] as? NSNumber)?.intValue ?? 2
        let defaultLocale = (raw["default_locale"] as? String) ?? "en"
        var messages: [String: Any] = [:]
        let localeNames = [defaultLocale, "en"].reduce(into: [String]()) { acc, value in if !acc.contains(value) { acc.append(value) } }
        for locale in localeNames {
            let msgURL = dirURL.appendingPathComponent("_locales/\(locale)/messages.json")
            if let data = try? Data(contentsOf: msgURL),
               let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] {
                messages = obj
                break
            }
        }
        func resolve(_ value: String) -> String {
            var out = value
            let pattern = try? NSRegularExpression(pattern: "__MSG_([A-Za-z0-9_@]+)__")
            let matches = pattern?.matches(in: value, range: NSRange(value.startIndex..., in: value)) ?? []
            for match in matches.reversed() {
                guard match.numberOfRanges > 1, let range = Range(match.range(at: 1), in: value) else { continue }
                let key = String(value[range])
                var entry: [String: Any]?
                if let e = messages[key] as? [String: Any] { entry = e }
                else if let e = messages.first(where: { $0.key.lowercased() == key.lowercased() })?.value as? [String: Any] { entry = e }
                let text = (entry?["message"] as? String) ?? ""
                if let whole = Range(match.range, in: out) { out.replaceSubrange(whole, with: text) }
            }
            return out
        }
        let name = resolve((raw["name"] as? String) ?? "Extension")
        let version = (raw["version"] as? String) ?? "0.0.0"
        let detail = resolve((raw["description"] as? String) ?? "")
        let permissions = (raw["permissions"] as? [String]) ?? []
        let contentScripts = (raw["content_scripts"] as? [[String: Any]]) ?? []
        var backgroundScripts: [String] = []
        var backgroundPage = ""
        if let bg = raw["background"] as? [String: Any] {
            if let page = bg["page"] as? String, !page.isEmpty {
                backgroundPage = ExtensionManager.safeRelativePath(page)
            }
            if let scripts = bg["scripts"] as? [String] {
                backgroundScripts = scripts.map { ExtensionManager.safeRelativePath($0) }.filter { !$0.isEmpty }
            }
        }
        let action = (raw["browser_action"] as? [String: Any]) ?? (raw["page_action"] as? [String: Any])
        let actionPopup = ExtensionManager.safeRelativePath((action?["default_popup"] as? String) ?? "")
        let actionTitle = resolve((action?["default_title"] as? String) ?? name)
        var resolved = raw
        resolved["name"] = name
        resolved["description"] = detail
        if var act = action {
            act["default_title"] = actionTitle
            resolved[raw["browser_action"] != nil ? "browser_action" : "page_action"] = act
        }
        return ExtensionManifestLite(id: id, directoryName: dirName, directoryURL: dirURL, raw: raw, name: name, version: version, detail: detail, manifestVersion: manifestVersion, permissions: permissions, contentScripts: contentScripts, backgroundScripts: backgroundScripts, backgroundPage: backgroundPage, hasAction: action != nil, actionTitle: actionTitle, actionPopup: actionPopup, messages: messages, resolvedManifest: resolved)
    }

    static func safeRelativePath(_ path: String) -> String {
        let trimmed = path.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        if trimmed.isEmpty || trimmed.contains("..") || trimmed.contains("\\") { return "" }
        return trimmed
    }

    func manifest(for extId: String) -> ExtensionManifestLite? {
        return manifests[extId]
    }

    func actionState(for extId: String) -> ExtensionActionState {
        if let state = actionStates[extId] { return state }
        let manifest = manifests[extId]
        return ExtensionActionState(title: manifest?.actionTitle ?? "", badgeText: "", badgeColor: "#d64545", popup: manifest?.actionPopup ?? "", icon: "")
    }

    // MARK: State persistence

    private var stateFileURL: URL { paths.file("extensions-state.json") }

    private func loadState() {
        guard let data = try? Data(contentsOf: stateFileURL),
              let root = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return }
        if let stored = root["storage"] as? [String: [String: Any]] {
            for (extId, areas) in stored {
                var out: [String: [String: Any]] = [:]
                if let local = areas["local"] as? [String: Any] { out["local"] = local }
                if let sync = areas["sync"] as? [String: Any] { out["sync"] = sync }
                storage[extId] = out
            }
        }
        if let actions = root["action"] as? [String: [String: Any]] {
            for (extId, dict) in actions {
                actionStates[extId] = ExtensionActionState(
                    title: (dict["title"] as? String) ?? "",
                    badgeText: (dict["badgeText"] as? String) ?? "",
                    badgeColor: (dict["badgeColor"] as? String) ?? "#d64545",
                    popup: (dict["popup"] as? String) ?? "",
                    icon: (dict["icon"] as? String) ?? "")
            }
        }
    }

    private func persistState() {
        var root: [String: Any] = [:]
        root["storage"] = storage
        var actionDict: [String: [String: Any]] = [:]
        for (extId, state) in actionStates {
            actionDict[extId] = ["title": state.title, "badgeText": state.badgeText, "badgeColor": state.badgeColor, "popup": state.popup, "icon": state.icon]
        }
        root["action"] = actionDict
        var installed: [String: String] = [:]
        for (id, manifest) in manifests { installed[id] = manifest.version }
        root["installed"] = installed
        if let data = try? JSONSerialization.data(withJSONObject: root, options: [.prettyPrinted, .sortedKeys]) {
            try? data.write(to: stateFileURL, options: .atomic)
        }
    }

    // MARK: Content blocker

    /// Adds compiled content-blocker rule lists (or the CSS fallback script) to a user content
    /// controller. Call before creating the WKWebView that uses `ucc`.
    func attachContentBlocker(to ucc: WKUserContentController) {
        contentControllers.add(ucc)
        guard store?.settings.enableContentBlocker ?? true else { return }
        if !blockerCompiled && !blockerCompiling {
            compileContentBlocker()
        }
        if blockerCompiled {
            applyContentBlocker(to: ucc)
        }
    }

    /// Enables or disables the content blocker at runtime (Settings toggle).
    func refreshContentBlocker() {
        guard let store = store else { return }
        let enabled = store.settings.enableContentBlocker
        if enabled && !blockerCompiled && !blockerCompiling {
            compileContentBlocker()
            return
        }
        guard blockerCompiled else { return }
        for ucc in contentControllers.allObjects {
            if enabled {
                applyContentBlocker(to: ucc)
            } else {
                for list in contentRuleLists { ucc.remove(list) }
                if fallbackBlockerScript != nil { ucc.removeAllUserScripts() }
            }
        }
        blockerAdded = enabled
    }

    private func compileContentBlocker() {
        guard let url = Bundle.main.url(forResource: "content-blocker", withExtension: "json", subdirectory: "Resources") ?? Bundle.main.url(forResource: "content-blocker", withExtension: "json"),
              let data = try? Data(contentsOf: url) else { return }
        // Fallback CSS script built from the css-display-none rules (used when WebKit rejects a rule).
        if let rules = (try? JSONSerialization.jsonObject(with: data)) as? [[String: Any]] {
            var css = ""
            for rule in rules {
                guard let action = rule["action"] as? [String: Any], (action["type"] as? String) == "css-display-none",
                      let selector = action["selector"] as? String else { continue }
                css += selector + " { display: none !important; }\n"
            }
            if !css.isEmpty {
                let source = "(function(){var s=document.createElement('style');s.setAttribute('data-safari-content-blocker-fallback','1');s.textContent=\(Scripts.jsString(css));document.documentElement.appendChild(s);})();"
                fallbackBlockerScript = WKUserScript(source: source, injectionTime: .atDocumentEnd, forMainFrameOnly: false)
            }
        }
        blockerCompiling = true
        WKContentRuleListStore.default().compileContentRuleList(forIdentifier: "webkit-browser-content-blocker", encodedContentRuleList: String(data: data, encoding: .utf8) ?? "[]") { [weak self] list, error in
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.blockerCompiling = false
                self.blockerCompiled = true
                if let list = list, error == nil {
                    self.contentRuleLists = [list]
                } else {
                    self.contentRuleLists = []
                }
                guard self.store?.settings.enableContentBlocker ?? true else { return }
                for ucc in self.contentControllers.allObjects {
                    self.applyContentBlocker(to: ucc)
                }
            }
        }
    }

    private func applyContentBlocker(to ucc: WKUserContentController) {
        for list in contentRuleLists {
            ucc.remove(list)
            ucc.add(list)
        }
        if contentRuleLists.isEmpty, let script = fallbackBlockerScript {
            ucc.removeAllUserScripts()
            ucc.addUserScript(script)
        }
        blockerAdded = true
    }

    // MARK: Background pages and popups

    private func bootScript(manifest: ExtensionManifestLite, contextId: String, contextType: String, tabId: Int, url: String) -> String {
        let boot: [String: Any] = [
            "extId": manifest.id,
            "contextId": contextId,
            "contextType": contextType,
            "tabId": tabId,
            "url": url,
            "transport": "webkit",
            "manifest": manifest.resolvedManifest,
            "messages": manifest.messages
        ]
        return Scripts.js("shim") + "\n;window.__safariExtChrome = window.__safariExtBoot(\(Scripts.jsonString(boot)));"
    }

    private func startExtensionHosts() {
        guard let store = store, store.settings.enableExtensions else { return }
        let enabled = store.extensions.filter { $0.enabled }
        // 1. Native WKWebExtension path (iOS 18.4+): hand every enabled extension to WebKit.
        if usesNativeWebExtension {
            let ids = enabled.map { $0.id }
            WBNativeExtensions.shared.configure(directory: paths.extensionsDir.path, enabledIDs: ids) { [weak self] loaded in
                guard let self = self else { return }
                self.nativeLoadedIDs = Set(loaded)
                if let storeRef = self.store {
                    for idx in storeRef.extensions.indices {
                        let isLoaded = self.nativeLoadedIDs.contains(storeRef.extensions[idx].id)
                        if storeRef.extensions[idx].usesNativeWebExtension != isLoaded {
                            storeRef.extensions[idx].usesNativeWebExtension = isLoaded
                        }
                    }
                }
                self.startBackgroundPages()
            }
            return
        }
        startBackgroundPages()
    }

    private func startBackgroundPages() {
        guard let store = store, store.settings.enableExtensions else { return }
        for record in store.extensions where record.enabled {
            guard let manifest = manifests[record.id], !isNativeManaged(record.id) else { continue }
            guard !manifest.backgroundScripts.isEmpty || !manifest.backgroundPage.isEmpty else { continue }
            if backgroundViews[record.id] != nil { continue }
            let htmlURL: URL
            if !manifest.backgroundPage.isEmpty {
                htmlURL = manifest.directoryURL.appendingPathComponent(manifest.backgroundPage)
            } else {
                // Generated background page listing the declared background scripts.
                htmlURL = manifest.directoryURL.appendingPathComponent("_generated_background_page.html")
                if !FileManager.default.fileExists(atPath: htmlURL.path) {
                    var html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Background Page</title></head><body>"
                    for script in manifest.backgroundScripts {
                        html += "<script src=\"\(StartPage.escapeAttr(script))\"></script>"
                    }
                    html += "</body></html>"
                    try? html.write(to: htmlURL, atomically: true, encoding: .utf8)
                }
            }
            let config = WKWebViewConfiguration()
            let ucc = WKUserContentController()
            ucc.addUserScript(WKUserScript(source: bootScript(manifest: manifest, contextId: "bg", contextType: "background", tabId: -1, url: "safari-ext://\(manifest.id)/_generated_background_page.html"), injectionTime: .atDocumentStart, forMainFrameOnly: true))
            ucc.add(self, name: "safariExt")
            config.userContentController = ucc
            WBNativeExtensions.shared.attach(to: config)
            let webView = WKWebView(frame: CGRect(x: 0, y: 0, width: 800, height: 600), configuration: config)
            let observer = ExtensionPageObserver()
            observer.manager = self
            observer.extId = manifest.id
            observer.isPopup = false
            observer.pageKind = "background"
            webView.navigationDelegate = observer
            backgroundViews[manifest.id] = webView
            backgroundObservers[manifest.id] = observer
            contexts[contextKey(manifest.id, "bg")] = ExtensionContextInfo(extId: manifest.id, contextId: "bg", type: "background", webView: WeakWebView(webView), tabID: nil)
            webView.loadFileURL(htmlURL, allowingReadAccessTo: manifest.directoryURL)
        }
    }

    private func tearDownExtensionHosts() {
        for (extId, view) in backgroundViews {
            view.stopLoading()
            view.configuration.userContentController.removeScriptMessageHandler(forName: "safariExt")
            contexts.removeValue(forKey: contextKey(extId, "bg"))
        }
        backgroundViews.removeAll()
        backgroundObservers.removeAll()
        for (extId, box) in popupBoxes {
            box.view.stopLoading()
            box.view.configuration.userContentController.removeScriptMessageHandler(forName: "safariExt")
            contexts.removeValue(forKey: contextKey(extId, "popup"))
        }
        popupBoxes.removeAll()
        if usesNativeWebExtension {
            WBNativeExtensions.shared.reload()
        }
    }

    func extensionPageDidLoad(webView: WKWebView, extId: String, isPopup: Bool, kind: String) {
        guard let manifest = manifests[extId] else { return }
        if !isPopup {
            deliver(webView: webView, ctx: "bg", message: ["event": "runtime.onInstalled", "data": ["details": ["reason": "install", "previousVersion": manifest.version]]])
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) { [weak self, weak webView] in
                guard let self = self, let webView = webView else { return }
                self.deliver(webView: webView, ctx: "bg", message: ["event": "runtime.onStartup", "data": ["details": [:]]])
            }
        }
    }

    /// Returns a freshly loaded popup web view for a Manifest V2 extension action (nil if none).
    func popupWebView(for extId: String, tabID: UUID?) -> WKWebView? {
        guard let manifest = manifests[extId], !manifest.actionPopup.isEmpty else { return nil }
        tearDownPopup(extId)
        let config = WKWebViewConfiguration()
        let ucc = WKUserContentController()
        let popupURL = "safari-ext://\(extId)/\(manifest.actionPopup)"
        ucc.addUserScript(WKUserScript(source: bootScript(manifest: manifest, contextId: "popup", contextType: "popup", tabId: tabIndex(tabID) + 1, url: popupURL), injectionTime: .atDocumentStart, forMainFrameOnly: true))
        ucc.add(self, name: "safariExt")
        config.userContentController = ucc
        let handler = ExtensionSchemeHandler(manager: self)
        config.setURLSchemeHandler(handler, forURLScheme: "safari-ext")
        attachContentBlocker(to: ucc)
        WBNativeExtensions.shared.attach(to: config)
        let webView = WKWebView(frame: .zero, configuration: config)
        let observer = ExtensionPageObserver()
        observer.manager = self
        observer.extId = extId
        observer.isPopup = true
        observer.pageKind = "popup"
        webView.navigationDelegate = observer
        popupBoxes[extId] = PopupBox(view: webView, observer: observer, handler: handler)
        contexts[contextKey(extId, "popup")] = ExtensionContextInfo(extId: extId, contextId: "popup", type: "popup", webView: WeakWebView(webView), tabID: tabID)
        webView.load(URLRequest(url: URL(string: popupURL)!))
        return webView
    }

    func tearDownPopup(_ extId: String) {
        if let box = popupBoxes.removeValue(forKey: extId) {
            box.view.stopLoading()
            box.view.configuration.userContentController.removeScriptMessageHandler(forName: "safariExt")
            contexts.removeValue(forKey: contextKey(extId, "popup"))
        }
    }

    /// Serves safari-ext://<extension-id>/<path> from the unpacked extension directory.
    func resource(forSchemeURL url: URL) -> (mime: String, data: Data)? {
        guard let extId = url.host, let manifest = manifests[extId] else { return nil }
        var path = url.path
        while path.hasPrefix("/") { path.removeFirst() }
        path = path.removingPercentEncoding ?? path
        if path.isEmpty { path = manifest.actionPopup }
        let safe = ExtensionManager.safeRelativePath(path)
        guard !safe.isEmpty else { return nil }
        let fileURL = manifest.directoryURL.appendingPathComponent(safe)
        guard let data = try? Data(contentsOf: fileURL) else { return nil }
        let ext = fileURL.pathExtension.lowercased()
        let mime: String
        switch ext {
        case "html", "htm": mime = "text/html"
        case "js": mime = "application/javascript"
        case "css": mime = "text/css"
        case "json": mime = "application/json"
        case "svg": mime = "image/svg+xml"
        case "png": mime = "image/png"
        case "jpg", "jpeg": mime = "image/jpeg"
        case "gif": mime = "image/gif"
        case "webp": mime = "image/webp"
        default: mime = "application/octet-stream"
        }
        return (mime, data)
    }

    // MARK: Content scripts

    private func contextKey(_ extId: String, _ ctx: String) -> String { "\(extId)|\(ctx)" }

    private func tabIndex(_ tabID: UUID?) -> Int {
        guard let tabID = tabID, let store = store else { return -1 }
        return store.tabs.firstIndex(where: { $0.id == tabID }) ?? -1
    }

    static func patternMatches(_ pattern: String, _ urlString: String) -> Bool {
        if pattern == "<all_urls>" {
            let lower = urlString.lowercased()
            return lower.hasPrefix("http:") || lower.hasPrefix("https:") || lower.hasPrefix("file:") || lower.hasPrefix("ftp:")
        }
        guard let url = URL(string: urlString), let scheme = url.scheme?.lowercased() else { return false }
        let parts = pattern.components(separatedBy: "://")
        guard parts.count == 2 else { return false }
        let schemePart = parts[0].lowercased()
        let rest = parts[1]
        guard let slash = rest.firstIndex(of: "/") else { return false }
        let hostPart = String(rest[..<slash]).lowercased()
        let pathPart = String(rest[slash...])
        if schemePart == "*" {
            if scheme != "http" && scheme != "https" { return false }
        } else if schemePart != scheme {
            return false
        }
        let host = (url.host ?? "").lowercased()
        if hostPart == "*" || hostPart.isEmpty {
            // any host
        } else if hostPart.hasPrefix("*.") {
            let base = String(hostPart.dropFirst(2))
            if host != base && !host.hasSuffix("." + base) { return false }
        } else if hostPart != host {
            return false
        }
        let path = url.path.isEmpty ? "/" : url.path
        let regexPattern = "^" + NSRegularExpression.escapedPattern(for: pathPart).replacingOccurrences(of: "\\*", with: ".*") + "$"
        return path.range(of: regexPattern, options: .regularExpression) != nil
    }

    static func injectCss(_ css: String, attribute: String) -> String {
        let js = "(function(){var s=document.getElementById(\(Scripts.jsString(attribute)));if(!s){s=document.createElement('style');s.id=\(Scripts.jsString(attribute));s.setAttribute('data-safari-injected','1');document.documentElement.appendChild(s);}s.textContent=\(Scripts.jsString(css));})();"
        return js
    }

    /// Injects the enabled extensions' content scripts into a loaded page.
    func injectContentScripts(tabID: UUID, webView: WKWebView, urlString: String) {
        guard let store = store, store.settings.enableExtensions, BrowserURL.isWebURL(urlString) else { return }
        let tabIdx = tabIndex(tabID)
        for record in store.extensions where record.enabled {
            guard let manifest = manifests[record.id], !isNativeManaged(record.id) else { continue }
            for (entryIndex, entry) in manifest.contentScripts.enumerated() {
                let matches = (entry["matches"] as? [String]) ?? []
                let excludes = (entry["exclude_matches"] as? [String]) ?? []
                guard matches.contains(where: { ExtensionManager.patternMatches($0, urlString) }) else { continue }
                if excludes.contains(where: { ExtensionManager.patternMatches($0, urlString) }) { continue }
                let runAt = (entry["run_at"] as? String) ?? "document_idle"
                let ctx = "cs|\(entryIndex)|\(runAt)"
                var css = ""
                for file in (entry["css"] as? [String]) ?? [] {
                    let safe = ExtensionManager.safeRelativePath(file)
                    if !safe.isEmpty, let text = try? String(contentsOf: manifest.directoryURL.appendingPathComponent(safe), encoding: .utf8) {
                        css += text + "\n"
                    }
                }
                if !css.isEmpty {
                    webView.evaluateJavaScript(ExtensionManager.injectCss(css, attribute: "wb-ext-\(manifest.id)"), completionHandler: nil)
                }
                var source = bootScript(manifest: manifest, contextId: ctx, contextType: "content", tabId: tabIdx + 1, url: urlString)
                var hasJs = false
                for file in (entry["js"] as? [String]) ?? [] {
                    let safe = ExtensionManager.safeRelativePath(file)
                    if !safe.isEmpty, let text = try? String(contentsOf: manifest.directoryURL.appendingPathComponent(safe), encoding: .utf8) {
                        source += "\n;(function(){\n" + text + "\n})();\n"
                        hasJs = true
                    }
                }
                contexts[contextKey(manifest.id, ctx)] = ExtensionContextInfo(extId: manifest.id, contextId: ctx, type: "content", webView: WeakWebView(webView), tabID: tabID)
                if hasJs || !ctx.isEmpty {
                    webView.evaluateJavaScript(source, completionHandler: nil)
                }
            }
        }
    }

    /// Clears the per-tab content-script contexts (called when a tab starts a new navigation or closes).
    func clearTabContexts(tabID: UUID) {
        contexts = contexts.filter { $0.value.tabID != tabID }
    }

    // MARK: Messaging bridge

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard message.name == "safariExt" else { return }
        let body: String
        if let text = message.body as? String { body = text } else { return }
        let webView = message.webView
        DispatchQueue.main.async { [weak self] in
            guard let self = self, let result = self.handleEnvelope(body, webView: webView) else { return }
            self.deliver(webView: webView, ctx: result.ctx, message: result.message)
        }
    }

    /// Handles a message posted from a tab's content script. Returns the reply to deliver.
    func handleEnvelopeFromTab(_ body: String, webView: WKWebView) -> (ctx: String, message: [String: Any])? {
        guard let result = handleEnvelope(body, webView: webView) else { return nil }
        return (result.ctx, result.message)
    }

    /// Synchronous transport (window.prompt("__safariExt__" + envelope)) used for JS dialogs and
    /// the prompt fallback. Returns the JSON reply the script reads back from window.prompt.
    func handleSynchronousPrompt(_ body: String, webView: WKWebView) -> String {
        guard let data = body.data(using: .utf8),
              let env = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let extId = env["ext"] as? String,
              let ctx = env["ctx"] as? String,
              let req = env["req"] as? [String: Any],
              let method = req["method"] as? String else {
            return Scripts.jsonString(["id": 0, "ok": false, "error": "Bad extension request"])
        }
        let requestId = (req["id"] as? NSNumber)?.intValue ?? 0
        let params = (req["params"] as? [String: Any]) ?? [:]
        let reply = handleRequest(extId: extId, ctx: ctx, requestId: requestId, method: method, params: params, webView: webView)
        switch reply {
        case .ok(let value):
            return Scripts.jsonString(["id": requestId, "ok": true, "result": value is NSNull ? NSNull() : value])
        case .error(let message):
            return Scripts.jsonString(["id": requestId, "ok": false, "error": message])
        case .deferred:
            return Scripts.jsonString(["id": requestId, "ok": true, "result": NSNull()])
        }
    }

    private func deliver(webView: WKWebView?, ctx: String, message: [String: Any]) {
        guard let webView = webView else { return }
        let js = "window.__safariExtDeliver && window.__safariExtDeliver(\(Scripts.jsString(ctx)), \(Scripts.jsonString(message)));"
        if Thread.isMainThread {
            webView.evaluateJavaScript(js, completionHandler: nil)
        } else {
            DispatchQueue.main.async { webView.evaluateJavaScript(js, completionHandler: nil) }
        }
    }

    private func handleEnvelope(_ body: String, webView: WKWebView?) -> (ctx: String, message: [String: Any])? {
        guard let data = body.data(using: .utf8),
              let env = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let extId = env["ext"] as? String,
              let ctx = env["ctx"] as? String,
              let req = env["req"] as? [String: Any],
              let method = req["method"] as? String else { return nil }
        let requestId = (req["id"] as? NSNumber)?.intValue ?? 0
        let params = (req["params"] as? [String: Any]) ?? [:]
        let reply = handleRequest(extId: extId, ctx: ctx, requestId: requestId, method: method, params: params, webView: webView)
        switch reply {
        case .ok(let value):
            return (ctx, ["pendingId": requestId, "ok": true, "result": value is NSNull ? NSNull() : value])
        case .error(let message):
            return (ctx, ["pendingId": requestId, "ok": false, "error": message])
        case .deferred:
            return nil
        }
    }

    private func contextInfo(extId: String, ctx: String) -> ExtensionContextInfo? {
        return contexts[contextKey(extId, ctx)]
    }

    // MARK: Request handling

    private func handleRequest(extId: String, ctx: String, requestId: Int, method: String, params: [String: Any], webView: WKWebView?) -> ExtensionReply {
        guard let manifest = manifests[extId] else { return .error("Unknown extension: \(extId)") }
        let senderInfo = contextInfo(extId: extId, ctx: ctx)
        let senderTabID = senderInfo?.tabID

        switch method {
        case "runtime._hello":
            return .ok(NSNull())

        case "runtime.sendMessage":
            let message = params["message"] ?? NSNull()
            let targets = contexts.values.filter { $0.extId == extId && $0.contextId != ctx && $0.webView.view != nil }
            if targets.isEmpty { return .ok(NSNull()) }
            messageCounter += 1
            let messageId = "m\(messageCounter)"
            pendingMessages[messageId] = PendingMessage(extId: extId, requesterCtx: ctx, requestId: requestId, requesterWebView: WeakWebView(webView))
            var sender: [String: Any] = ["id": extId, "contextId": ctx]
            if let tabID = senderTabID, let tab = tabDict(tabID) { sender["tab"] = tab }
            let data: [String: Any] = ["message": message, "messageId": messageId, "sender": sender]
            for target in targets {
                deliver(webView: target.webView.view, ctx: target.contextId, message: ["event": "runtime.onMessage", "data": data])
            }
            return .deferred

        case "runtime._respond":
            let messageId = (params["messageId"] as? String) ?? ""
            guard let pending = pendingMessages.removeValue(forKey: messageId) else { return .ok(NSNull()) }
            let response = params["response"] ?? NSNull()
            deliver(webView: pending.requesterWebView.view, ctx: pending.requesterCtx, message: ["pendingId": pending.requestId, "ok": true, "result": response])
            return .ok(NSNull())

        case "storage.local.get", "storage.sync.get", "storage.local.set", "storage.sync.set",
             "storage.local.remove", "storage.sync.remove", "storage.local.clear", "storage.sync.clear":
            return handleStorage(extId: extId, method: method, params: params)

        case "browserAction.setTitle", "browserAction.getTitle", "browserAction.setBadgeText", "browserAction.getBadgeText",
             "browserAction.setBadgeBackgroundColor", "browserAction.setIcon", "browserAction.setPopup", "browserAction.getPopup",
             "pageAction.setTitle", "pageAction.getTitle", "pageAction.setBadgeText", "pageAction.getBadgeText",
             "pageAction.setBadgeBackgroundColor", "pageAction.setIcon", "pageAction.setPopup", "pageAction.getPopup":
            return handleAction(extId: extId, method: method, params: params)

        case "tabs.query", "tabs.get", "tabs.create", "windows.create", "tabs.update", "tabs.remove", "tabs.reload",
             "tabs.sendMessage", "tabs.executeScript", "tabs.insertCSS":
            return handleTabs(extId: extId, ctx: ctx, method: method, params: params)

        case "webRequest.addBlockingListener":
            return .ok(NSNull())

        case "permissions.contains":
            let requested = (params["permissions"] as? [String]) ?? []
            let origins = (params["origins"] as? [String]) ?? []
            let all = manifest.permissions.contains("<all_urls>")
            let ok = all || (requested + origins).allSatisfy { manifest.permissions.contains($0) || manifest.permissions.contains("<all_urls>") }
            return .ok(ok)

        case "permissions.request":
            return .ok(true)

        case "i18n.getMessage":
            let name = (params["name"] as? String) ?? ""
            if let entry = manifest.messages[name] as? [String: Any], let text = entry["message"] as? String {
                return .ok(text)
            }
            return .ok("")

        default:
            return .error("Unsupported method: \(method)")
        }
    }

    // MARK: Storage

    private func storageArea(extId: String, area: String) -> [String: Any] {
        return storage[extId]?[area] ?? [:]
    }

    private func setStorageArea(extId: String, area: String, value: [String: Any]) {
        var ext = storage[extId] ?? [:]
        ext[area] = value
        storage[extId] = ext
        persistState()
    }

    private func handleStorage(extId: String, method: String, params: [String: Any]) -> ExtensionReply {
        let area = method.contains(".sync.") ? "sync" : "local"
        let op = String(method.split(separator: ".").last ?? "")
        var dict = storageArea(extId: extId, area: area)
        switch op {
        case "get":
            let keys = params["keys"]
            if keys == nil || keys is NSNull {
                return .ok(dict)
            }
            var out: [String: Any] = [:]
            if let key = keys as? String {
                if let value = dict[key] { out[key] = value }
            } else if let list = keys as? [String] {
                for key in list {
                    if let value = dict[key] { out[key] = value }
                }
            } else if let map = keys as? [String: Any] {
                for (key, fallback) in map {
                    out[key] = dict[key] ?? fallback
                }
            }
            return .ok(out)
        case "set":
            let items = (params["items"] as? [String: Any]) ?? [:]
            var changes: [String: Any] = [:]
            for (key, value) in items {
                let old = dict[key] ?? NSNull()
                changes[key] = ["oldValue": old, "newValue": value]
                dict[key] = value
            }
            setStorageArea(extId: extId, area: area, value: dict)
            broadcastStorageChange(extId: extId, area: area, changes: changes)
            return .ok(NSNull())
        case "remove":
            let keys: [String]
            if let key = params["keys"] as? String { keys = [key] }
            else if let list = params["keys"] as? [String] { keys = list }
            else { keys = [] }
            var changes: [String: Any] = [:]
            for key in keys {
                if let old = dict.removeValue(forKey: key) {
                    changes[key] = ["oldValue": old, "newValue": NSNull()]
                }
            }
            setStorageArea(extId: extId, area: area, value: dict)
            broadcastStorageChange(extId: extId, area: area, changes: changes)
            return .ok(NSNull())
        case "clear":
            var changes: [String: Any] = [:]
            for (key, old) in dict {
                changes[key] = ["oldValue": old, "newValue": NSNull()]
            }
            setStorageArea(extId: extId, area: area, value: [:])
            broadcastStorageChange(extId: extId, area: area, changes: changes)
            return .ok(NSNull())
        default:
            return .error("Unsupported storage operation: \(method)")
        }
    }

    private func broadcastStorageChange(extId: String, area: String, changes: [String: Any]) {
        guard !changes.isEmpty else { return }
        let data: [String: Any] = ["changes": changes, "areaName": area]
        for info in contexts.values where info.extId == extId {
            deliver(webView: info.webView.view, ctx: info.contextId, message: ["event": "storage.onChanged", "data": data])
        }
    }

    // MARK: Action state

    private func handleAction(extId: String, method: String, params: [String: Any]) -> ExtensionReply {
        let op = String(method.split(separator: ".").last ?? "")
        let details = (params["details"] as? [String: Any]) ?? [:]
        var state = actionState(for: extId)
        func changed() {
            actionStates[extId] = state
            persistState()
            if let store = store {
                if Thread.isMainThread {
                    store.extensions = store.extensions // triggers ObservableObject update
                }
            }
        }
        switch op {
        case "setTitle":
            state.title = (details["title"] as? String) ?? ""
            changed()
            return .ok(NSNull())
        case "getTitle":
            return .ok(state.title.isEmpty ? (manifests[extId]?.actionTitle ?? "") : state.title)
        case "setBadgeText":
            state.badgeText = (details["text"] as? String) ?? ""
            changed()
            return .ok(NSNull())
        case "getBadgeText":
            return .ok(state.badgeText)
        case "setBadgeBackgroundColor":
            if let color = details["color"] as? String {
                state.badgeColor = color
            } else if let parts = details["color"] as? [NSNumber], parts.count >= 3 {
                state.badgeColor = String(format: "#%02x%02x%02x", parts[0].intValue, parts[1].intValue, parts[2].intValue)
            }
            changed()
            return .ok(NSNull())
        case "setPopup":
            state.popup = (details["popup"] as? String) ?? ""
            changed()
            return .ok(NSNull())
        case "getPopup":
            return .ok(state.popup.isEmpty ? (manifests[extId]?.actionPopup ?? "") : state.popup)
        case "setIcon":
            changed()
            return .ok(NSNull())
        default:
            return .ok(NSNull())
        }
    }

    // MARK: Tabs API

    private func tabDict(_ id: UUID) -> [String: Any]? {
        guard let store = store, let idx = store.tabs.firstIndex(where: { $0.id == id }) else { return nil }
        let tab = store.tabs[idx]
        return [
            "id": idx + 1,
            "index": idx,
            "windowId": 1,
            "url": tab.url,
            "title": tab.title,
            "active": tab.id == store.activeTabID,
            "private": tab.isPrivate,
            "status": tab.isLoading ? "loading" : "complete"
        ]
    }

    private func tabID(forChromeTabID value: Int) -> UUID? {
        guard let store = store, value >= 1, value <= store.tabs.count else { return nil }
        return store.tabs[value - 1].id
    }

    private func activeTabID() -> Int? {
        guard let store = store, let active = store.activeTabID, let idx = store.tabs.firstIndex(where: { $0.id == active }) else { return nil }
        return idx + 1
    }

    private func handleTabs(extId: String, ctx: String, method: String, params: [String: Any]) -> ExtensionReply {
        guard let store = store else { return .error("Browser is not ready") }
        switch method {
        case "tabs.query":
            let query = (params["queryInfo"] as? [String: Any]) ?? [:]
            var dicts: [[String: Any]] = []
            for tab in store.tabs {
                guard let dict = tabDict(tab.id) else { continue }
                if let active = query["active"] as? Bool, (dict["active"] as? Bool) != active { continue }
                if let currentWindow = query["currentWindow"] as? Bool, currentWindow == true {
                    // Single window browser: every tab is in the current window.
                }
                if let status = query["status"] as? String, (dict["status"] as? String) != status { continue }
                if let urlPatterns = query["url"] as? [String] {
                    let url = tab.url
                    if !urlPatterns.contains(where: { ExtensionManager.patternMatches($0, url) }) { continue }
                }
                dicts.append(dict)
            }
            return .ok(dicts)
        case "tabs.get":
            let tabId = (params["tabId"] as? NSNumber)?.intValue ?? -1
            guard let id = tabID(forChromeTabID: tabId), let dict = tabDict(id) else { return .error("No tab with id: \(tabId)") }
            return .ok(dict)
        case "tabs.create", "windows.create":
            let props: [String: Any]
            if method == "tabs.create" {
                props = (params["props"] as? [String: Any]) ?? [:]
            } else if let p = params["props"] as? [String: Any], p["url"] != nil {
                props = p
            } else {
                props = (params["props"] as? [String: Any]) ?? [:]
            }
            let url = (props["url"] as? String) ?? BrowserStore.startPageURL
            let active = (props["active"] as? Bool) ?? true
            let currentPrivate = store.activeTab?.isPrivate ?? false
            let newID = store.newTab(url: url, privateMode: currentPrivate, select: active)
            if let dict = tabDict(newID) { return .ok(dict) }
            return .ok(NSNull())
        case "tabs.update":
            var targetID: UUID?
            if let tabId = (params["tabId"] as? NSNumber)?.intValue {
                targetID = tabID(forChromeTabID: tabId)
            } else {
                targetID = store.activeTabID
            }
            guard let id = targetID else { return .error("No tab to update") }
            let props = (params["props"] as? [String: Any]) ?? [:]
            if let active = props["active"] as? Bool, active { store.selectTab(id) }
            if let url = props["url"] as? String { store.loadTab(id, urlString: url) }
            if let dict = tabDict(id) { return .ok(dict) }
            return .ok(NSNull())
        case "tabs.remove":
            var chromeIDs: [Int] = []
            if let single = params["tabIds"] as? NSNumber { chromeIDs = [single.intValue] }
            else if let list = params["tabIds"] as? [NSNumber] { chromeIDs = list.map { $0.intValue } }
            for chromeID in chromeIDs {
                if let id = tabID(forChromeTabID: chromeID) { store.closeTab(id) }
            }
            return .ok(NSNull())
        case "tabs.reload":
            let id = (params["tabId"] as? NSNumber).flatMap { tabID(forChromeTabID: $0.intValue) } ?? store.activeTabID
            if let id = id, store.controllers.existing(id) != nil { store.controllers.reload(tabID: id) }
            return .ok(NSNull())
        case "tabs.sendMessage":
            let tabId = (params["tabId"] as? NSNumber)?.intValue ?? -1
            guard let id = tabID(forChromeTabID: tabId) else { return .error("No tab with id: \(tabId)") }
            let message = params["message"] ?? NSNull()
            let targets = contexts.values.filter { $0.extId == extId && $0.tabID == id && $0.type == "content" && $0.webView.view != nil }
            messageCounter += 1
            let messageId = "m\(messageCounter)"
            for target in targets {
                let data: [String: Any] = ["message": message, "messageId": messageId, "sender": ["id": extId, "contextId": ctx]]
                deliver(webView: target.webView.view, ctx: target.contextId, message: ["event": "runtime.onMessage", "data": data])
            }
            return .deferred
        case "tabs.executeScript":
            let details = (params["details"] as? [String: Any]) ?? [:]
            let tabId = (params["tabId"] as? NSNumber)?.intValue ?? -1
            let id = tabId > 0 ? tabID(forChromeTabID: tabId) : store.activeTabID
            guard let targetID = id, let controller = store.controllers.existing(targetID) else { return .ok(NSNull()) }
            var shouldInject = true
            if let file = details["file"] as? String, let manifest = manifests[extId] {
                let safe = ExtensionManager.safeRelativePath(file)
                if let code = try? String(contentsOf: manifest.directoryURL.appendingPathComponent(safe), encoding: .utf8) {
                    if details["allFrames"] as? Bool == true { controller.evaluateInAllFrames(code) } else { controller.evaluate(code) }
                    shouldInject = false
                }
            }
            if shouldInject, let code = details["code"] as? String {
                controller.evaluate(code)
            }
            return .ok(NSNull())
        case "tabs.insertCSS":
            let details = (params["details"] as? [String: Any]) ?? [:]
            let tabId = (params["tabId"] as? NSNumber)?.intValue ?? -1
            let id = tabId > 0 ? tabID(forChromeTabID: tabId) : store.activeTabID
            guard let targetID = id, let controller = store.controllers.existing(targetID) else { return .ok(NSNull()) }
            var css = (details["code"] as? String) ?? ""
            if let file = details["file"] as? String, let manifest = manifests[extId] {
                let safe = ExtensionManager.safeRelativePath(file)
                if let text = try? String(contentsOf: manifest.directoryURL.appendingPathComponent(safe), encoding: .utf8) { css += "\n" + text }
            }
            if !css.isEmpty {
                controller.evaluate(ExtensionManager.injectCss(css, attribute: "wb-ext-css-\(extId)"))
            }
            return .ok(NSNull())
        default:
            return .error("Unsupported tabs method: \(method)")
        }
    }

    // MARK: Native / JS popup entry point

    /// Presents the extension action popup. Returns true when a popup was shown.
    func openPopup(for extId: String, tabID: UUID?) -> Bool {
        if isNativeManaged(extId) {
            return WBNativeExtensions.shared.openPopup(forExtensionID: extId)
        }
        return false
    }

    /// Fires browserAction.onClicked in the extension background page (actions without a popup).
    func fireActionClicked(extId: String, tabID: UUID?) {
        guard let manifest = manifests[extId] else { return }
        let tab: Any = tabID.flatMap { tabDict($0) } ?? NSNull()
        let data: [String: Any] = ["tab": tab]
        if let info = contexts[contextKey(extId, "bg")], let webView = info.webView.view {
            deliver(webView: webView, ctx: "bg", message: ["event": "browserAction.onClicked", "data": data])
            _ = manifest
            return
        }
        // No background page: nothing listens for the click.
    }
}
