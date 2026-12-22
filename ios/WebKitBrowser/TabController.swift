import Foundation
import UIKit
import WebKit

// MARK: - Registry

final class TabControllerRegistry {
    private weak var store: BrowserStore?
    private var controllers: [UUID: TabWebController] = [:]

    func configure(store: BrowserStore) {
        self.store = store
    }

    func controller(for id: UUID, createIfNeeded: Bool = false) -> TabWebController? {
        if let existing = controllers[id] { return existing }
        guard createIfNeeded, let store = store else { return nil }
        let privateMode = store.tabs.first(where: { $0.id == id })?.isPrivate ?? false
        let controller = TabWebController(tabID: id, store: store, privateMode: privateMode)
        controllers[id] = controller
        return controller
    }

    func existing(_ id: UUID) -> TabWebController? {
        return controllers[id]
    }

    func webView(for id: UUID) -> WKWebView? {
        return controller(for: id, createIfNeeded: true)?.webView
    }

    func remove(_ id: UUID) {
        guard let controller = controllers.removeValue(forKey: id) else { return }
        controller.teardown()
        store?.extensions_.clearTabContexts(tabID: id)
    }

    func reload(tabID: UUID) {
        controllers[tabID]?.reload()
    }

    /// Applies a custom user agent (empty = WebKit default) to every live web view.
    func setUserAgent(_ userAgent: String) {
        for (_, controller) in controllers {
            controller.applyUserAgent(userAgent)
        }
    }

    /// Reloads web tabs so a changed custom user agent applies from the start of the page load.
    func reloadWebTabs() {
        guard let store = store else { return }
        for (id, controller) in controllers {
            guard let tab = store.tabs.first(where: { $0.id == id }) else { continue }
            if BrowserURL.isWebURL(tab.url) {
                controller.reload()
            }
        }
    }

    /// Re-injects extension content scripts after extensions are installed, toggled or removed.
    func reloadAllExtensionContent() {
        guard let store = store else { return }
        for (id, controller) in controllers {
            guard let tab = store.tabs.first(where: { $0.id == id }), BrowserURL.isWebURL(tab.url) else { continue }
            if let url = controller.currentURL {
                store.extensions_.injectContentScripts(tabID: id, webView: controller.webView, urlString: url)
            }
        }
    }
}

// MARK: - Scheme handler (safari-start:// and safari-ext://)

final class TabSchemeHandler: NSObject, WKURLSchemeHandler {
    weak var controller: TabWebController?

    func webView(_ webView: WKWebView, start urlSchemeTask: WKURLSchemeTask) {
        controller?.handleSchemeStart(urlSchemeTask)
    }

    func webView(_ webView: WKWebView, stop urlSchemeTask: WKURLSchemeTask) {}
}

// MARK: - Document picker delegate (file upload)

private var documentPickerDelegateKey: UInt8 = 0

final class DocumentPickerDelegate: NSObject, UIDocumentPickerDelegate {
    private let completion: ([URL]?) -> Void
    private var finished = false

    init(completion: @escaping ([URL]?) -> Void) {
        self.completion = completion
    }

    private func finish(_ urls: [URL]?) {
        guard !finished else { return }
        finished = true
        completion(urls)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        finish(urls)
    }

    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        finish(nil)
    }
}

// MARK: - TabWebController

final class TabWebController: NSObject, WKNavigationDelegate, WKUIDelegate, WKDownloadDelegate, WKScriptMessageHandler {
    let tabID: UUID
    private weak var store: BrowserStore?
    let webView: WKWebView
    private let schemeHandler: TabSchemeHandler

    private var observations: [NSKeyValueObservation] = []
    private var downloadItems: [ObjectIdentifier: UUID] = [:]
    private var downloadObservations: [ObjectIdentifier: [NSKeyValueObservation]] = [:]
    private var lastURLString: String = ""
    private var tornDown = false
    private var readerInstalled = false
    private var findInstalled = false
    private var autofillInstalled = false
    private var lastErrorURL: String?
    private var pingTimer: Timer?
    private var pingPending = false
    private var pingSentAt = Date()
    private var lastPongAt = Date()
    private var hangReported = false

    var currentURL: String? {
        return webView.url?.absoluteString
    }

    init(tabID: UUID, store: BrowserStore, privateMode: Bool) {
        self.tabID = tabID
        self.store = store
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = privateMode ? WKWebsiteDataStore.nonPersistent() : WKWebsiteDataStore.default()
        let controller = WKUserContentController()
        configuration.userContentController = controller
        configuration.allowsInlineMediaPlayback = true
        configuration.defaultWebpagePreferences.allowsContentJavaScript = true
        configuration.preferences.javaScriptCanOpenWindowsAutomatically = false
        let handler = TabSchemeHandler()
        configuration.setURLSchemeHandler(handler, forURLScheme: "safari-start")
        configuration.setURLSchemeHandler(handler, forURLScheme: "safari-ext")
        store.extensions_.attachContentBlocker(to: controller)
        WBNativeExtensions.shared.attach(to: configuration)
        let view = WKWebView(frame: .zero, configuration: configuration)
        self.webView = view
        self.schemeHandler = handler
        super.init()
        handler.controller = self
        controller.add(self, name: "safariExt")
        view.navigationDelegate = self
        view.uiDelegate = self
        view.allowsBackForwardNavigationGestures = true
        view.allowsLinkPreview = true
        view.scrollView.contentInsetAdjustmentBehavior = .never
        view.scrollView.keyboardDismissMode = .interactive
        view.backgroundColor = .systemBackground
        let userAgent = BrowserSettings.sanitizeUserAgent(store.settings.customUserAgent)
        view.customUserAgent = userAgent.isEmpty ? nil : userAgent
        observeWebView()
        startHeartbeat()
    }

    func applyUserAgent(_ raw: String) {
        let userAgent = BrowserSettings.sanitizeUserAgent(raw)
        webView.customUserAgent = userAgent.isEmpty ? nil : userAgent
    }

    private func startHeartbeat() {
        pingTimer?.invalidate()
        lastPongAt = Date()
        let timer = Timer(timeInterval: 2.0, repeats: true) { [weak self] _ in
            self?.checkResponsiveness()
        }
        RunLoop.main.add(timer, forMode: .common)
        pingTimer = timer
    }

    /// JavaScript ping on the active tab. If WebKit's web content process stops answering for 12
    /// seconds (while the native scroll view can still scroll), reload the page so the hung process
    /// is replaced instead of leaving a frozen tab on screen.
    private func checkResponsiveness() {
        guard !tornDown, let store = store, store.activeTabID == tabID else { return }
        guard let url = webView.url?.absoluteString, BrowserURL.isWebURL(url) else { return }
        if webView.isLoading {
            pingPending = false
            lastPongAt = Date()
            return
        }
        if pingPending {
            if !hangReported && Date().timeIntervalSince(pingSentAt) >= 12.0 {
                hangReported = true
                store.showToast("This page is not responding. Reloading…")
                webView.stopLoading()
                webView.reload()
            }
            return
        }
        if Date().timeIntervalSince(lastPongAt) >= 2.0 {
            pingPending = true
            pingSentAt = Date()
            webView.evaluateJavaScript("(function(){return 1;})()") { [weak self] _, _ in
                guard let self = self else { return }
                DispatchQueue.main.async {
                    self.pingPending = false
                    self.lastPongAt = Date()
                    self.hangReported = false
                }
            }
        }
    }

    func teardown() {
        tornDown = true
        pingTimer?.invalidate()
        pingTimer = nil
        observations.forEach { $0.invalidate() }
        observations.removeAll()
        downloadObservations.values.forEach { list in list.forEach { $0.invalidate() } }
        downloadObservations.removeAll()
        downloadItems.removeAll()
        webView.stopLoading()
        webView.configuration.userContentController.removeScriptMessageHandler(forName: "safariExt")
        webView.configuration.userContentController.removeAllUserScripts()
        webView.navigationDelegate = nil
        webView.uiDelegate = nil
        schemeHandler.controller = nil
    }

    // MARK: KVO

    private func observeWebView() {
        observations.append(webView.observe(\.estimatedProgress, options: [.new]) { [weak self] view, _ in
            guard let self = self else { return }
            let value = view.estimatedProgress
            self.onMain {
                self.store?.updateTab(self.tabID) { tab in
                    tab.progress = value
                    if value >= 1.0 {
                        tab.isLoading = false
                    } else if value > 0.0 {
                        tab.isLoading = true
                    }
                }
            }
        })
        observations.append(webView.observe(\.title, options: [.new]) { [weak self] view, _ in
            guard let self = self else { return }
            guard let title = view.title, !title.isEmpty else { return }
            self.onMain {
                self.store?.updateTab(self.tabID) { tab in
                    if tab.title != title { tab.title = title }
                }
            }
        })
        observations.append(webView.observe(\.url, options: [.new]) { [weak self] view, _ in
            guard let self = self, let url = view.url?.absoluteString else { return }
            guard url.hasPrefix("http://") || url.hasPrefix("https://") || url.hasPrefix("safari-start://") else { return }
            self.onMain {
                guard let store = self.store else { return }
                store.updateTab(self.tabID) { tab in
                    if tab.url != url { tab.url = url }
                }
                if store.activeTabID == self.tabID {
                    store.addressText = BrowserURL.isStartPage(url) ? "" : store.displayURL(url)
                }
            }
        })
        observations.append(webView.observe(\.canGoBack, options: [.new]) { [weak self] view, _ in
            guard let self = self else { return }
            self.onMain { self.store?.updateTab(self.tabID) { $0.canGoBack = view.canGoBack } }
        })
        observations.append(webView.observe(\.canGoForward, options: [.new]) { [weak self] view, _ in
            guard let self = self else { return }
            self.onMain { self.store?.updateTab(self.tabID) { $0.canGoForward = view.canGoForward } }
        })
    }

    private func onMain(_ work: @escaping () -> Void) {
        if Thread.isMainThread { work() } else { DispatchQueue.main.async(execute: work) }
    }

    // MARK: Commands used by BrowserStore

    func loadStartPage(_ urlString: String) {
        let target = URL(string: urlString) ?? URL(string: BrowserStore.startPageURL)!
        lastURLString = target.absoluteString
        webView.load(URLRequest(url: target))
    }

    func load(url: URL) {
        lastURLString = url.absoluteString
        store?.updateTab(tabID) { $0.url = url.absoluteString }
        webView.load(URLRequest(url: url))
    }

    func goBack() {
        if webView.canGoBack { webView.goBack() }
    }

    func goForward() {
        if webView.canGoForward { webView.goForward() }
    }

    func reload() {
        if webView.url == nil, let url = URL(string: lastURLString.isEmpty ? BrowserStore.startPageURL : lastURLString) {
            webView.load(URLRequest(url: url))
        } else {
            webView.reload()
        }
    }

    func reloadFromOrigin() {
        if webView.url == nil, let url = URL(string: lastURLString.isEmpty ? BrowserStore.startPageURL : lastURLString) {
            webView.load(URLRequest(url: url))
        } else {
            webView.reloadFromOrigin()
        }
    }

    func stopLoading() {
        webView.stopLoading()
        store?.updateTab(tabID) { $0.isLoading = false; $0.progress = 0 }
    }

    func setZoom(_ zoom: Double) {
        let clamped = min(3.0, max(0.5, zoom))
        webView.pageZoom = CGFloat(clamped)
    }

    func evaluate(_ javascript: String) {
        webView.evaluateJavaScript(javascript, completionHandler: nil)
    }

    func evaluateInAllFrames(_ javascript: String) {
        webView.evaluateJavaScript(javascript, in: nil, in: .page, completionHandler: nil)
    }

    // MARK: Find on Page

    func installFindIfNeeded(_ completion: @escaping () -> Void) {
        if findInstalled {
            completion()
            return
        }
        findInstalled = true
        webView.evaluateJavaScript(Scripts.js("find")) { [weak self] _, _ in
            self?.onMain(completion)
        }
    }

    func find(query: String, forward: Bool, matchCase: Bool, completion: @escaping (Int, Int) -> Void) {
        installFindIfNeeded { [weak self] in
            guard let self = self else { return }
            let call = "window.__safariFind ? window.__safariFind(\(Scripts.jsString(query)), \(forward ? "true" : "false"), \(matchCase ? "true" : "false")) : ''"
            self.webView.evaluateJavaScript(call) { result, _ in
                var count = 0
                var index = -1
                if let obj = Scripts.parseObject(result) {
                    count = (obj["count"] as? NSNumber)?.intValue ?? 0
                    index = (obj["index"] as? NSNumber)?.intValue ?? -1
                }
                DispatchQueue.main.async { completion(count, index) }
            }
        }
    }

    func clearFind() {
        findInstalled = false
        webView.evaluateJavaScript("window.__safariFindClear && window.__safariFindClear()", completionHandler: nil)
        // The find library keeps its own state; reload-free reset by clearing the query.
        webView.evaluateJavaScript("window.__safariFind && window.__safariFind('', true, false)", completionHandler: nil)
    }

    // MARK: Reader

    private func installReader(_ completion: (() -> Void)? = nil) {
        webView.evaluateJavaScript(Scripts.js("reader")) { [weak self] _, _ in
            self?.readerInstalled = true
            if let completion = completion { self?.onMain(completion) }
        }
    }

    func checkReader() {
        installReader { [weak self] in
            guard let self = self else { return }
            self.webView.evaluateJavaScript("window.__safariReader ? window.__safariReader.check() : ''") { result, _ in
                var available = false
                if let obj = Scripts.parseObject(result) {
                    available = (obj["available"] as? Bool) ?? false
                }
                self.onMain {
                    guard let store = self.store else { return }
                    let active = store.tabs.first(where: { $0.id == self.tabID })?.readerActive ?? false
                    store.readerStateChanged(tabID: self.tabID, available: available, active: available && active)
                    if !available {
                        self.webView.evaluateJavaScript("window.__safariReader && window.__safariReader.close()", completionHandler: nil)
                    }
                }
            }
        }
    }

    func openReader(theme: String, fontSizePercent: Int) {
        installReader { [weak self] in
            guard let self = self else { return }
            let call = "window.__safariReader ? window.__safariReader.open(\(Scripts.jsString(theme)), \(fontSizePercent)) : ''"
            self.webView.evaluateJavaScript(call) { [weak self] result, _ in
                guard let self = self else { return }
                var opened = false
                if let obj = Scripts.parseObject(result) {
                    opened = (obj["ok"] as? Bool) ?? false
                }
                self.onMain {
                    self.store?.updateTab(self.tabID) { $0.readerActive = opened }
                    if !opened {
                        self.store?.showToast("Reader is not available on this page")
                    }
                }
            }
        }
    }

    func closeReader() {
        webView.evaluateJavaScript("window.__safariReader && window.__safariReader.close()", completionHandler: nil)
        store?.updateTab(tabID) { $0.readerActive = false }
    }

    func captureReaderExcerpt(_ completion: @escaping (String) -> Void) {
        installReader { [weak self] in
            guard let self = self else { return }
            self.webView.evaluateJavaScript("window.__safariReader ? window.__safariReader.check() : ''") { result, _ in
                var excerpt = ""
                if let obj = Scripts.parseObject(result) {
                    excerpt = (obj["excerpt"] as? String) ?? ""
                }
                DispatchQueue.main.async { completion(excerpt) }
            }
        }
    }

    // MARK: AutoFill

    func applyAutofill(_ profile: AutofillProfile) {
        let run = { [weak self] in
            guard let self = self else { return }
            let profileJSON = Scripts.jsonString(profile.jsonObject)
            let call = "window.__safariAutofill ? window.__safariAutofill.fill(\(profileJSON)) : ''"
            self.webView.evaluateJavaScript(call) { [weak self] result, _ in
                var count = 0
                if let obj = Scripts.parseObject(result) {
                    count = (obj["count"] as? NSNumber)?.intValue ?? 0
                }
                DispatchQueue.main.async {
                    guard let self = self else { return }
                    self.store?.showToast(count > 0 ? "Filled \(count) field\(count == 1 ? "" : "s")" : "No fillable fields found on this page")
                }
            }
        }
        if autofillInstalled {
            run()
            return
        }
        webView.evaluateJavaScript(Scripts.js("autofill")) { [weak self] _, _ in
            self?.autofillInstalled = true
            run()
        }
    }

    // MARK: Scheme handling

    func handleSchemeStart(_ task: WKURLSchemeTask) {
        guard !tornDown, let url = task.request.url else {
            task.didFailWithError(NSError(domain: NSURLErrorDomain, code: NSURLErrorCancelled, userInfo: nil))
            return
        }
        if url.scheme == "safari-start" {
            guard let store = store else {
                task.didFailWithError(NSError(domain: NSURLErrorDomain, code: NSURLErrorCancelled, userInfo: nil))
                return
            }
            let privateMode = store.tabs.first(where: { $0.id == tabID })?.isPrivate ?? false
            let html = StartPage.html(store: store, privateMode: privateMode)
            respond(task: task, url: url, mime: "text/html", data: Data(html.utf8))
            return
        }
        if url.scheme == "safari-ext" {
            guard let store = store, let resource = store.extensions_.resource(forSchemeURL: url) else {
                task.didFailWithError(NSError(domain: NSURLErrorDomain, code: NSURLErrorFileDoesNotExist, userInfo: nil))
                return
            }
            respond(task: task, url: url, mime: resource.mime, data: resource.data)
            return
        }
        task.didFailWithError(NSError(domain: NSURLErrorDomain, code: NSURLErrorUnsupportedURL, userInfo: nil))
    }

    private func respond(task: WKURLSchemeTask, url: URL, mime: String, data: Data) {
        let text = mime.hasPrefix("text/") || mime.contains("json") || mime.contains("javascript") || mime.contains("svg")
        let response = URLResponse(url: url, mimeType: mime, expectedContentLength: data.count, textEncodingName: text ? "utf-8" : nil)
        task.didReceive(response)
        task.didReceive(data)
        task.didFinish()
    }

    // MARK: WKNavigationDelegate

    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction, decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        guard let url = navigationAction.request.url else {
            decisionHandler(.allow)
            return
        }
        let scheme = url.scheme?.lowercased() ?? ""
        if scheme == "safari-start" {
            if let sub = BrowserURL.startPageSubpage(url.absoluteString) {
                decisionHandler(.cancel)
                DispatchQueue.main.async { [weak self] in self?.store?.handleInternalLink(sub) }
                return
            }
            decisionHandler(.allow)
            return
        }
        if scheme == "safari-ext" || scheme == "about" || scheme == "data" || scheme == "blob" {
            decisionHandler(.allow)
            return
        }
        if scheme == "http" || scheme == "https" {
            // targetFrame == nil means a new window (target=_blank, window.open, middle click).
            if navigationAction.targetFrame == nil {
                let storeRef = store
                let isPrivate = storeRef?.tabs.first(where: { $0.id == tabID })?.isPrivate ?? false
                let userInitiated = navigationAction.navigationType == .linkActivated || navigationAction.navigationType == .formSubmitted
                if (storeRef?.settings.blockPopups ?? true) && !userInitiated {
                    decisionHandler(.cancel)
                    storeRef?.updateTab(tabID) { $0.popupBlockedCount += 1 }
                    storeRef?.showToast("Blocked a pop-up")
                    let blocked = url.absoluteString
                    let alert = UIAlertController(title: "Pop-up Blocked", message: "This page tried to open a pop-up window.", preferredStyle: .alert)
                    alert.addAction(UIAlertAction(title: "OK", style: .cancel))
                    alert.addAction(UIAlertAction(title: "Show Pop-up", style: .default) { _ in
                        _ = storeRef?.newTab(url: blocked, privateMode: isPrivate, select: true)
                    })
                    UIKitPresenter.present(alert)
                } else {
                    decisionHandler(.cancel)
                    DispatchQueue.main.async {
                        _ = storeRef?.newTab(url: url.absoluteString, privateMode: isPrivate, select: true)
                    }
                }
                return
            }
            decisionHandler(.allow)
            return
        }
        // mailto:, tel:, sms: and other external schemes go to the system.
        if scheme == "file" {
            decisionHandler(.allow)
            return
        }
        decisionHandler(.cancel)
        DispatchQueue.main.async {
            if UIApplication.shared.canOpenURL(url) {
                UIApplication.shared.open(url)
            } else if let storeRef = self.store {
                storeRef.showToast("Cannot open this link")
            }
        }
    }

    func webView(_ webView: WKWebView, decidePolicyFor navigationResponse: WKNavigationResponse, decisionHandler: @escaping (WKNavigationResponsePolicy) -> Void) {
        if !navigationResponse.canShowMIMEType {
            decisionHandler(.download)
            return
        }
        if navigationResponse.isForMainFrame, let http = navigationResponse.response as? HTTPURLResponse {
            let disposition = http.value(forHTTPHeaderField: "Content-Disposition")?.lowercased() ?? ""
            if disposition.contains("attachment") {
                decisionHandler(.download)
                return
            }
        }
        decisionHandler(.allow)
    }

    func webView(_ webView: WKWebView, navigationAction: WKNavigationAction, didBecome download: WKDownload) {
        download.delegate = self
    }

    func webView(_ webView: WKWebView, navigationResponse: WKNavigationResponse, didBecome download: WKDownload) {
        download.delegate = self
    }

    func webView(_ webView: WKWebView, didStartProvisionalNavigation navigation: WKNavigation!) {
        lastErrorURL = nil
        readerInstalled = false
        findInstalled = false
        autofillInstalled = false
        store?.updateTab(tabID) { tab in
            tab.isLoading = true
            tab.progress = 0.05
            tab.readerAvailable = false
            tab.readerActive = false
            tab.popupBlockedCount = 0
            if let url = webView.url?.absoluteString, BrowserURL.isWebURL(url) { tab.url = url }
        }
        store?.extensions_.clearTabContexts(tabID: tabID)
    }

    func webView(_ webView: WKWebView, didCommit navigation: WKNavigation!) {
        if let url = webView.url?.absoluteString, BrowserURL.isWebURL(url) || BrowserURL.isStartPage(url) {
            store?.updateTab(tabID) { tab in
                tab.url = url
                if BrowserURL.isStartPage(url) { tab.title = "Start Page" }
            }
        }
        store?.updateTab(tabID) { $0.isLoading = true }
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        pageDidFinish()
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) {
        handleFailure(error)
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        handleFailure(error)
    }

    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
        pingPending = false
        hangReported = false
        lastPongAt = Date()
        store?.showToast("The web content process stopped. Reloading…")
        webView.reload()
    }

    private func handleFailure(_ error: Error) {
        let nsError = error as NSError
        if nsError.domain == NSURLErrorDomain && (nsError.code == NSURLErrorCancelled || nsError.code == 102) {
            return
        }
        let failedURL = (nsError.userInfo[NSURLErrorFailingURLErrorKey] as? URL)?.absoluteString
        lastErrorURL = failedURL
        store?.updateTab(tabID) { tab in
            tab.isLoading = false
            tab.progress = 0
            tab.readerAvailable = false
            tab.readerActive = false
        }
        store?.showToast("Cannot open page: \(nsError.localizedDescription)")
    }

    private func pageDidFinish() {
        guard let store = store, !tornDown else { return }
        pingPending = false
        hangReported = false
        lastPongAt = Date()
        let urlString = webView.url?.absoluteString ?? lastURLString
        let title = webView.title ?? ""
        let isStart = BrowserURL.isStartPage(urlString)
        store.updateTab(tabID) { tab in
            tab.url = urlString
            if !title.isEmpty { tab.title = title } else if isStart { tab.title = "Start Page" }
            tab.isLoading = false
            tab.progress = 1.0
            tab.canGoBack = self.webView.canGoBack
            tab.canGoForward = self.webView.canGoForward
            if isStart { tab.faviconURL = "" }
        }
        if store.activeTabID == tabID {
            store.addressText = isStart ? "" : store.displayURL(urlString)
        }
        guard BrowserURL.isWebURL(urlString) else { return }
        let isPrivate = store.tabs.first(where: { $0.id == tabID })?.isPrivate ?? false
        if !isPrivate {
            store.recordVisit(url: urlString, title: title)
        }
        discoverFavicon()
        checkReader()
        store.extensions_.injectContentScripts(tabID: tabID, webView: webView, urlString: urlString)
    }

    private func discoverFavicon() {
        webView.evaluateJavaScript(Scripts.js("favicon")) { [weak self] result, _ in
            guard let self = self, let obj = Scripts.parseObject(result), let icons = obj["icons"] as? [String], let first = icons.first else { return }
            self.onMain {
                self.store?.updateTab(self.tabID) { $0.faviconURL = first }
            }
        }
    }

    // MARK: WKScriptMessageHandler (content scripts)

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard message.name == "safariExt", let body = message.body as? String, let store = store else { return }
        if let reply = store.extensions_.handleEnvelopeFromTab(body, webView: webView) {
            let js = "window.__safariExtDeliver && window.__safariExtDeliver(\(Scripts.jsString(reply.ctx)), \(Scripts.jsonString(reply.message)));"
            webView.evaluateJavaScript(js, completionHandler: nil)
        }
    }

    // MARK: WKUIDelegate

    private func presentAlert(_ alert: UIAlertController, fallback: @escaping () -> Void) {
        if let top = UIKitPresenter.topViewController() {
            DispatchQueue.main.async {
                top.present(alert, animated: true) {
                    // completion handled by the alert actions
                }
            }
        } else {
            fallback()
        }
    }

    func webView(_ webView: WKWebView, runJavaScriptAlertPanelWithMessage message: String, initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping () -> Void) {
        var completed = false
        let finish = { if !completed { completed = true; completionHandler() } }
        let alert = UIAlertController(title: webView.url?.host ?? "JavaScript", message: message, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "OK", style: .default) { _ in finish() })
        presentAlert(alert, fallback: finish)
    }

    func webView(_ webView: WKWebView, runJavaScriptConfirmPanelWithMessage message: String, initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
        var completed = false
        let finish: (Bool) -> Void = { value in if !completed { completed = true; completionHandler(value) } }
        let alert = UIAlertController(title: webView.url?.host ?? "JavaScript", message: message, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "Cancel", style: .cancel) { _ in finish(false) })
        alert.addAction(UIAlertAction(title: "OK", style: .default) { _ in finish(true) })
        presentAlert(alert, fallback: { finish(false) })
    }

    func webView(_ webView: WKWebView, runJavaScriptTextInputPanelWithPrompt prompt: String, defaultText: String?, initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (String?) -> Void) {
        // Synchronous extension bridge used by Manifest V2 content scripts on transports without
        // a script message handler. The prompt text carries the JSON envelope.
        if prompt.hasPrefix("__safariExt__") {
            let body = String(prompt.dropFirst("__safariExt__".count))
            let reply = store?.extensions_.handleSynchronousPrompt(body, webView: webView)
            completionHandler(reply)
            return
        }
        var completed = false
        let finish: (String?) -> Void = { value in if !completed { completed = true; completionHandler(value) } }
        let alert = UIAlertController(title: webView.url?.host ?? "JavaScript", message: prompt, preferredStyle: .alert)
        alert.addTextField { field in
            field.text = defaultText
            field.autocapitalizationType = .none
            field.autocorrectionType = .no
        }
        alert.addAction(UIAlertAction(title: "Cancel", style: .cancel) { _ in finish(nil) })
        alert.addAction(UIAlertAction(title: "OK", style: .default) { _ in
            finish(alert.textFields?.first?.text ?? "")
        })
        presentAlert(alert, fallback: { finish(nil) })
    }

    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration, for navigationAction: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        // New-window navigations are handled in decidePolicyForNavigationAction (tab or popup block).
        if let url = navigationAction.request.url, let store = store {
            let isPrivate = store.tabs.first(where: { $0.id == tabID })?.isPrivate ?? false
            let userInitiated = navigationAction.navigationType == .linkActivated || navigationAction.navigationType == .formSubmitted
            if store.settings.blockPopups && !userInitiated {
                store.updateTab(tabID) { $0.popupBlockedCount += 1 }
                store.showToast("Blocked a pop-up")
            } else {
                DispatchQueue.main.async {
                    _ = store.newTab(url: url.absoluteString, privateMode: isPrivate, select: true)
                }
            }
        }
        return nil
    }

    @available(iOS 18.4, *)
    func webView(_ webView: WKWebView, runOpenPanelWith parameters: WKOpenPanelParameters, initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping ([URL]?) -> Void) {
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.item], asCopy: true)
        picker.allowsMultipleSelection = parameters.allowsMultipleSelection
        let delegate = DocumentPickerDelegate(completion: { urls in
            completionHandler(urls)
        })
        picker.delegate = delegate
        objc_setAssociatedObject(picker, &documentPickerDelegateKey, delegate, .OBJC_ASSOCIATION_RETAIN_NONATOMIC)
        if let top = UIKitPresenter.topViewController() {
            top.present(picker, animated: true)
        } else {
            completionHandler(nil)
        }
    }

    // MARK: WKDownloadDelegate

    func download(_ download: WKDownload, decideDestinationUsing response: URLResponse, suggestedFilename: String, completionHandler: @escaping (URL?) -> Void) {
        guard let store = store else {
            completionHandler(nil)
            return
        }
        let urlString = download.originalRequest?.url?.absoluteString ?? response.url?.absoluteString ?? ""
        var filename = suggestedFilename
        if filename.isEmpty {
            filename = response.url?.lastPathComponent ?? "download"
        }
        if filename.isEmpty { filename = "download" }
        let item = store.beginDownload(url: urlString, filename: filename)
        let key = ObjectIdentifier(download)
        downloadItems[key] = item.id
        var list: [NSKeyValueObservation] = []
        let progress = download.progress
        list.append(progress.observe(\.completedUnitCount, options: [.new]) { [weak self] observed, _ in
            let received = observed.completedUnitCount
            let total = observed.totalUnitCount
            self?.onMain {
                self?.store?.updateDownload(id: item.id, received: received, total: total > 0 ? total : -1)
            }
        })
        list.append(progress.observe(\.totalUnitCount, options: [.new]) { [weak self] observed, _ in
            let total = observed.totalUnitCount
            self?.onMain {
                self?.store?.updateDownload(id: item.id, total: total > 0 ? total : -1)
            }
        })
        downloadObservations[key] = list
        store.showToast("Downloading \(item.filename)")
        completionHandler(URL(fileURLWithPath: item.path))
    }

    func download(_ download: WKDownload, didFinishDownloadingTo location: URL) {
        let key = ObjectIdentifier(download)
        downloadObservations[key]?.forEach { $0.invalidate() }
        downloadObservations.removeValue(forKey: key)
        guard let itemID = downloadItems.removeValue(forKey: key) else { return }
        let size = (try? FileManager.default.attributesOfItem(atPath: location.path)[.size] as? NSNumber)?.int64Value ?? 0
        onMain {
            self.store?.updateDownload(id: itemID, received: size, total: size, finished: true, ok: true, error: "", path: location.path)
            self.store?.showToast("Download finished")
        }
    }

    func download(_ download: WKDownload, didFailWithError error: Error, resumeData: Data?) {
        let key = ObjectIdentifier(download)
        downloadObservations[key]?.forEach { $0.invalidate() }
        downloadObservations.removeValue(forKey: key)
        guard let itemID = downloadItems.removeValue(forKey: key) else { return }
        let message = (error as NSError).localizedDescription
        onMain {
            self.store?.updateDownload(id: itemID, finished: true, ok: false, error: message)
            self.store?.showToast("Download failed: \(message)")
        }
    }
}
