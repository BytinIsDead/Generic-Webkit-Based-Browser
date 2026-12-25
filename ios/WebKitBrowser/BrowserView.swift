import SwiftUI
import UIKit
import WebKit

// MARK: - Old Safari palette and chrome

private enum OldSafari {
    static let ink = Color(red: 0.07, green: 0.14, blue: 0.23)
    static let icon = Color(red: 0.96, green: 0.98, blue: 1.0)
    static let fieldStroke = Color(red: 0.39, green: 0.47, blue: 0.55)
    static let fieldIcon = Color(red: 0.36, green: 0.43, blue: 0.50)
    static let hint = Color(red: 0.47, green: 0.53, blue: 0.60)
    static let accent = Color(red: 0.18, green: 0.48, blue: 0.91)
    static let locked = Color(red: 0.15, green: 0.35, blue: 0.58)
}

/// Old iPhone Safari steel-blue glossy bar gradient (top bars and bottom toolbar).
private struct OldSafariBar: View {
    var body: some View {
        LinearGradient(
            stops: [
                .init(color: Color(red: 0.73, green: 0.83, blue: 0.90), location: 0.0),
                .init(color: Color(red: 0.55, green: 0.67, blue: 0.77), location: 0.5),
                .init(color: Color(red: 0.43, green: 0.58, blue: 0.70), location: 1.0)
            ],
            startPoint: .top,
            endPoint: .bottom
        )
        .overlay(alignment: .top) { Color.white.opacity(0.30).frame(height: 1) }
    }
}

private struct OldSafariButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .background(
                RoundedRectangle(cornerRadius: 7, style: .continuous)
                    .fill(Color.white.opacity(configuration.isPressed ? 0.30 : 0.0))
            )
    }
}

// MARK: - Sheets

enum BrowserSheet: Identifiable {
    case history
    case bookmarks
    case readingList
    case downloads
    case settings
    case share
    case tabs
    case extensionPopup(String)

    var id: String {
        switch self {
        case .history: return "history"
        case .bookmarks: return "bookmarks"
        case .readingList: return "readingList"
        case .downloads: return "downloads"
        case .settings: return "settings"
        case .share: return "share"
        case .tabs: return "tabs"
        case .extensionPopup(let extId): return "popup-\(extId)"
        }
    }
}

// MARK: - WKWebView host

struct WebViewContainer: UIViewRepresentable {
    @ObservedObject var store: BrowserStore
    let tabID: UUID

    func makeUIView(context: Context) -> UIView {
        let container = UIView()
        container.backgroundColor = UIColor.systemBackground
        attachWebView(to: container)
        return container
    }

    func updateUIView(_ uiView: UIView, context: Context) {
        attachWebView(to: uiView)
    }

    private func attachWebView(to container: UIView) {
        guard let webView = store.controllers.webView(for: tabID) else { return }
        if webView.superview !== container {
            webView.removeFromSuperview()
            webView.frame = container.bounds
            webView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            container.addSubview(webView)
        }
        // A tab created (or restored) on the start page has no loaded document yet.
        if webView.url == nil, let tab = store.tabs.first(where: { $0.id == tabID }) {
            if BrowserURL.isStartPage(tab.url) {
                store.controllers.controller(for: tabID)?.loadStartPage(tab.url)
            } else if BrowserURL.isWebURL(tab.url), let url = URL(string: tab.url) {
                store.controllers.controller(for: tabID)?.load(url: url)
            }
        }
    }
}

// MARK: - Popup web view sheet (Manifest V2 browser action popup)

struct PopupWebView: UIViewRepresentable {
    let webView: WKWebView

    func makeUIView(context: Context) -> UIView {
        let container = UIView()
        container.backgroundColor = UIColor.systemBackground
        webView.frame = container.bounds
        webView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        container.addSubview(webView)
        return container
    }

    func updateUIView(_ uiView: UIView, context: Context) {
        if webView.superview !== uiView {
            webView.removeFromSuperview()
            webView.frame = uiView.bounds
            webView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            uiView.addSubview(webView)
        }
    }
}

// MARK: - Share sheet

struct ShareSheet: UIViewControllerRepresentable {
    let items: [Any]

    func makeUIViewController(context: Context) -> UIActivityViewController {
        return UIActivityViewController(activityItems: items, applicationActivities: nil)
    }

    func updateUIViewController(_ uiViewController: UIActivityViewController, context: Context) {}
}

// MARK: - Favicon view

struct FaviconView: View {
    let url: String
    let size: CGFloat
    var fallbackText: String = ""
    var privateMode: Bool = false

    var body: some View {
        Group {
            if privateMode {
                Image(systemName: "eyeglasses")
                    .font(.system(size: size * 0.55, weight: .semibold))
                    .foregroundColor(.purple)
            } else if !url.isEmpty, let iconURL = URL(string: url) {
                AsyncImage(url: iconURL) { phase in
                    if let image = phase.image {
                        image.resizable().aspectRatio(contentMode: .fit)
                    } else {
                        letter
                    }
                }
            } else {
                letter
            }
        }
        .frame(width: size, height: size)
        .clipShape(RoundedRectangle(cornerRadius: size * 0.22, style: .continuous))
    }

    private var letter: some View {
        ZStack {
            RoundedRectangle(cornerRadius: size * 0.22, style: .continuous)
                .fill(Color.accentColor.opacity(0.14))
            Text(fallbackText.isEmpty ? "?" : String(fallbackText.prefix(1)).uppercased())
                .font(.system(size: size * 0.5, weight: .bold, design: .rounded))
                .foregroundColor(.accentColor)
        }
    }
}

// MARK: - Main browser view

struct BrowserView: View {
    @EnvironmentObject var store: BrowserStore
    @State private var sheet: BrowserSheet?
    @State private var popupWebView: WKWebView?
    @FocusState private var addressFocused: Bool

    private var activeTab: TabItem? { store.activeTab }

    private var pageTitle: String {
        guard let tab = activeTab else { return "GWB" }
        if !tab.title.isEmpty { return tab.title }
        if BrowserURL.isStartPage(tab.url) { return "Start Page" }
        let host = BrowserURL.host(tab.url)
        return host.isEmpty ? "New Tab" : host
    }

    var body: some View {
        GeometryReader { geometry in
            ZStack(alignment: .leading) {
                VStack(spacing: 0) {
                    topChrome
                    progressBar
                    if store.showFindBar {
                        findBar
                        Divider()
                    }
                    content
                    bottomBar
                }
                .background(Color(UIColor.systemBackground))

                if store.showSidebar {
                    sidebarOverlay(width: min(340, geometry.size.width * 0.86))
                        .transition(.move(edge: .leading))
                }
            }
        }
        .sheet(item: $sheet) { kind in
            sheetContent(kind)
        }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenHistory)) { _ in sheet = .history }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenBookmarks)) { _ in sheet = .bookmarks }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenReadingList)) { _ in sheet = .readingList }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenDownloads)) { _ in sheet = .downloads }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenSettings)) { _ in sheet = .settings }
        .onReceive(NotificationCenter.default.publisher(for: .wbOpenShare)) { _ in sheet = .share }
        .onChange(of: store.addressFocusRequest) { _ in addressFocused = true }
        .background(shortcutButtons)
    }

    // MARK: Old iPhone Safari top chrome

    private var topChrome: some View {
        VStack(spacing: 0) {
            // Title strip: centered page title and a small menu button on the right.
            ZStack {
                Text(pageTitle)
                    .font(.system(size: 13, weight: .bold))
                    .foregroundColor(OldSafari.ink)
                    .lineLimit(1)
                    .frame(maxWidth: .infinity)
                    .padding(.horizontal, 44)
                HStack {
                    Spacer()
                    Menu {
                        menuItems
                    } label: {
                        Image(systemName: "ellipsis")
                            .font(.system(size: 15, weight: .bold))
                            .foregroundColor(OldSafari.ink)
                            .frame(width: 36, height: 22)
                            .contentShape(Rectangle())
                    }
                    .accessibilityLabel("Menu")
                }
            }
            .frame(height: 22)
            .background(OldSafariBar())

            // Controls strip: "+" on the left, white URL field, Stop/Reload on the right.
            HStack(spacing: 6) {
                Button {
                    _ = store.newTab()
                    addressFocused = true
                } label: {
                    Image(systemName: "plus")
                        .font(.system(size: 19, weight: .bold))
                        .foregroundColor(OldSafari.icon)
                        .frame(width: 36, height: 36)
                }
                .buttonStyle(OldSafariButtonStyle())
                .accessibilityLabel("New Tab")

                HStack(spacing: 5) {
                    securityIcon
                    TextField("Search or enter website name", text: $store.addressText)
                        .font(.system(size: 15))
                        .foregroundColor(OldSafari.ink)
                        .textFieldStyle(.plain)
                        .autocorrectionDisabled(true)
                        .textInputAutocapitalization(.never)
                        .keyboardType(.webSearch)
                        .submitLabel(.go)
                        .focused($addressFocused)
                        .onSubmit {
                            addressFocused = false
                            store.submitAddress(store.addressText)
                        }
                    if activeTab?.popupBlockedCount ?? 0 > 0 {
                        Image(systemName: "exclamationmark.octagon.fill")
                            .font(.system(size: 13))
                            .foregroundColor(.orange)
                            .accessibilityLabel("Pop-up blocked")
                    }
                    if activeTab?.readerAvailable == true {
                        Button {
                            store.toggleReaderForActive()
                        } label: {
                            Image(systemName: "doc.plaintext")
                                .font(.system(size: 14, weight: .semibold))
                                .foregroundColor(activeTab?.readerActive == true ? OldSafari.locked : OldSafari.fieldIcon)
                                .frame(width: 24, height: 24)
                        }
                        .accessibilityLabel("Reader")
                    }
                    if addressFocused && !store.addressText.isEmpty {
                        Button {
                            store.addressText = ""
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .foregroundColor(OldSafari.fieldIcon)
                                .font(.system(size: 15))
                        }
                        .accessibilityLabel("Clear")
                    }
                }
                .padding(.horizontal, 8)
                .frame(height: 31)
                .background(
                    RoundedRectangle(cornerRadius: 8, style: .continuous)
                        .fill(
                            LinearGradient(
                                colors: [Color.white, Color(red: 0.87, green: 0.90, blue: 0.93)],
                                startPoint: .top,
                                endPoint: .bottom
                            )
                        )
                )
                .overlay(
                    RoundedRectangle(cornerRadius: 8, style: .continuous)
                        .stroke(addressFocused ? Color(red: 0.24, green: 0.48, blue: 0.78) : OldSafari.fieldStroke, lineWidth: 1)
                )

                if activeTab?.isLoading == true {
                    Button {
                        store.stopLoading()
                    } label: {
                        Image(systemName: "xmark")
                            .font(.system(size: 17, weight: .bold))
                            .foregroundColor(OldSafari.icon)
                            .frame(width: 36, height: 36)
                    }
                    .buttonStyle(OldSafariButtonStyle())
                    .accessibilityLabel("Stop")
                } else {
                    Button {
                        store.reload()
                    } label: {
                        Image(systemName: "arrow.clockwise")
                            .font(.system(size: 18, weight: .semibold))
                            .foregroundColor(OldSafari.icon)
                            .frame(width: 36, height: 36)
                    }
                    .buttonStyle(OldSafariButtonStyle())
                    .accessibilityLabel("Reload")
                }
            }
            .padding(.horizontal, 6)
            .padding(.vertical, 5)
            .background(OldSafariBar())
        }
    }

    @ViewBuilder
    private var menuItems: some View {
        Button {
            _ = store.newTab()
            addressFocused = true
        } label: {
            Label("New Tab", systemImage: "plus")
        }
        Button {
            _ = store.newTab(url: BrowserStore.startPageURL, privateMode: true, select: true)
        } label: {
            Label("New Private Tab", systemImage: "eyeglasses")
        }
        Divider()
        Button { sheet = .history } label: { Label("History", systemImage: "clock") }
        Button { sheet = .downloads } label: { Label("Downloads", systemImage: "arrow.down.circle") }
        Button { sheet = .bookmarks } label: { Label("Bookmarks", systemImage: "book") }
        Button { sheet = .readingList } label: { Label("Reading List", systemImage: "eyeglasses") }
        Divider()
        Button { store.openFind() } label: { Label("Find on Page", systemImage: "magnifyingglass") }
        Button { store.toggleReaderForActive() } label: { Label("Reader", systemImage: "doc.plaintext") }
        Button { store.toggleActiveBookmark() } label: {
            Label(isBookmarked ? "Remove Bookmark" : "Add Bookmark", systemImage: isBookmarked ? "bookmark.fill" : "bookmark")
        }
        Button { store.addActiveToReadingList() } label: { Label("Add to Reading List", systemImage: "eyeglasses") }
        Button { store.applyAutofillToActive() } label: { Label("AutoFill", systemImage: "person.text.rectangle") }
        Button { store.zoomIn() } label: { Label("Zoom In", systemImage: "plus.magnifyingglass") }
        Button { store.zoomOut() } label: { Label("Zoom Out", systemImage: "minus.magnifyingglass") }
        Button { store.zoomReset() } label: { Label("Actual Size", systemImage: "1.magnifyingglass") }
        Divider()
        Button { sheet = .settings } label: { Label("Settings", systemImage: "gearshape") }
    }

    private var securityIcon: some View {
        Group {
            if let tab = activeTab {
                if BrowserURL.isStartPage(tab.url) {
                    Image(systemName: "house.fill")
                        .foregroundColor(OldSafari.fieldIcon)
                } else if BrowserURL.isSecure(tab.url) {
                    Image(systemName: "lock.fill")
                        .foregroundColor(OldSafari.locked)
                } else if BrowserURL.isWebURL(tab.url) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundColor(.orange)
                } else {
                    Image(systemName: "globe")
                        .foregroundColor(OldSafari.fieldIcon)
                }
            } else {
                Image(systemName: "magnifyingglass")
                    .foregroundColor(OldSafari.fieldIcon)
            }
        }
        .font(.system(size: 12, weight: .semibold))
    }

    // MARK: Progress bar

    @ViewBuilder
    private var progressBar: some View {
        if let tab = activeTab, tab.isLoading {
            GeometryReader { proxy in
                ZStack(alignment: .leading) {
                    Color.clear
                    Rectangle()
                        .fill(OldSafari.accent)
                        .frame(width: max(0.02, min(1.0, tab.progress)) * proxy.size.width, height: 2.5)
                        .animation(.easeOut(duration: 0.2), value: tab.progress)
                }
            }
            .frame(height: 2.5)
        } else {
            Color.clear.frame(height: 2.5)
        }
    }

    // MARK: Find bar

    private var findBar: some View {
        VStack(spacing: 6) {
            HStack(spacing: 8) {
                Image(systemName: "magnifyingglass")
                    .foregroundColor(OldSafari.fieldIcon)
                TextField("Find on Page", text: Binding(
                    get: { store.findQuery },
                    set: { store.setFindQuery($0) }
                ))
                .font(.system(size: 15))
                .foregroundColor(OldSafari.ink)
                .textFieldStyle(.plain)
                .autocorrectionDisabled(true)
                .textInputAutocapitalization(.never)
                .onSubmit { store.findNext() }
                Text(store.findCount > 0 ? "\(store.findIndex + 1) of \(store.findCount)" : (store.findQuery.isEmpty ? "" : "Not found"))
                    .font(.system(size: 13))
                    .foregroundColor(OldSafari.fieldIcon)
                Button {
                    store.findMatchCase.toggle()
                    store.setFindQuery(store.findQuery)
                } label: {
                    Text("Aa")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(store.findMatchCase ? OldSafari.locked : OldSafari.fieldIcon)
                }
                .accessibilityLabel("Match Case")
                Button {
                    store.findPrevious()
                } label: {
                    Image(systemName: "chevron.up")
                        .foregroundColor(OldSafari.fieldIcon)
                }
                .accessibilityLabel("Previous Match")
                Button {
                    store.findNext()
                } label: {
                    Image(systemName: "chevron.down")
                        .foregroundColor(OldSafari.fieldIcon)
                }
                .accessibilityLabel("Next Match")
                Button {
                    store.closeFind()
                } label: {
                    Image(systemName: "xmark")
                        .foregroundColor(OldSafari.fieldIcon)
                }
                .accessibilityLabel("Close Find")
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .fill(
                        LinearGradient(
                            colors: [Color.white, Color(red: 0.87, green: 0.90, blue: 0.93)],
                            startPoint: .top,
                            endPoint: .bottom
                        )
                    )
            )
            .overlay(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .stroke(OldSafari.fieldStroke, lineWidth: 1)
            )
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 6)
        .background(Color(UIColor.systemBackground))
    }

    // MARK: Page content

    private var content: some View {
        ZStack(alignment: .bottom) {
            if let tab = activeTab {
                WebViewContainer(store: store, tabID: tab.id)
                    .id(tab.id)
            } else {
                Color(UIColor.systemBackground)
            }

            VStack(spacing: 8) {
                if !store.hoverLink.isEmpty {
                    Text(store.hoverLink)
                        .font(.caption)
                        .lineLimit(1)
                        .padding(.horizontal, 10)
                        .padding(.vertical, 4)
                        .background(.ultraThinMaterial, in: Capsule())
                        .padding(.horizontal, 12)
                }
                toast
                extensionBar
            }
        }
    }

    @ViewBuilder
    private var toast: some View {
        if !store.toastMessage.isEmpty {
            Text(store.toastMessage)
                .font(.system(size: 14, weight: .medium))
                .foregroundColor(.primary)
                .padding(.horizontal, 14)
                .padding(.vertical, 9)
                .background(.ultraThinMaterial, in: Capsule())
                .overlay(Capsule().stroke(Color.primary.opacity(0.08), lineWidth: 1))
                .padding(.bottom, 4)
                .transition(.opacity.combined(with: .move(edge: .bottom)))
        }
    }

    // Extension toolbar buttons (Manifest V2 browser actions)
    private var extensionBar: some View {
        let items = store.settings.enableExtensions ? store.extensions.filter { $0.enabled && $0.hasAction } : []
        return Group {
            if !items.isEmpty {
                HStack(spacing: 10) {
                    ForEach(items) { ext in
                        let state = store.extensions_.actionState(for: ext.id)
                        Button {
                            openExtensionAction(ext)
                        } label: {
                            ZStack(alignment: .topTrailing) {
                                Image(systemName: "puzzlepiece.extension.fill")
                                    .font(.system(size: 17))
                                    .foregroundColor(.primary)
                                    .frame(width: 38, height: 34)
                                    .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 9, style: .continuous))
                                if !state.badgeText.isEmpty {
                                    Text(state.badgeText)
                                        .font(.system(size: 10, weight: .bold))
                                        .foregroundColor(.white)
                                        .padding(.horizontal, 4)
                                        .padding(.vertical, 1)
                                        .background(Color.red, in: Capsule())
                                        .offset(x: 5, y: -5)
                                }
                            }
                        }
                        .accessibilityLabel(state.title.isEmpty ? ext.name : state.title)
                    }
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 4)
                .background(.ultraThinMaterial, in: Capsule())
            }
        }
    }

    // MARK: Old iPhone Safari bottom toolbar (Back, Forward, Share, Bookmarks, Pages)

    private var bottomBar: some View {
        HStack(spacing: 0) {
            Button {
                store.goBack()
            } label: {
                Image(systemName: "chevron.left")
                    .font(.system(size: 20, weight: .bold))
                    .foregroundColor(OldSafari.icon)
                    .frame(maxWidth: .infinity)
                    .frame(height: 40)
            }
            .buttonStyle(OldSafariButtonStyle())
            .disabled(!(activeTab?.canGoBack ?? false))
            .opacity((activeTab?.canGoBack ?? false) ? 1.0 : 0.38)
            .accessibilityLabel("Back")

            Button {
                store.goForward()
            } label: {
                Image(systemName: "chevron.right")
                    .font(.system(size: 20, weight: .bold))
                    .foregroundColor(OldSafari.icon)
                    .frame(maxWidth: .infinity)
                    .frame(height: 40)
            }
            .buttonStyle(OldSafariButtonStyle())
            .disabled(!(activeTab?.canGoForward ?? false))
            .opacity((activeTab?.canGoForward ?? false) ? 1.0 : 0.38)
            .accessibilityLabel("Forward")

            Button {
                sheet = .share
            } label: {
                Image(systemName: "square.and.arrow.up")
                    .font(.system(size: 19, weight: .semibold))
                    .foregroundColor(OldSafari.icon)
                    .frame(maxWidth: .infinity)
                    .frame(height: 40)
            }
            .buttonStyle(OldSafariButtonStyle())
            .accessibilityLabel("Share")

            Button {
                sheet = .bookmarks
            } label: {
                Image(systemName: "book")
                    .font(.system(size: 19, weight: .semibold))
                    .foregroundColor(OldSafari.icon)
                    .frame(maxWidth: .infinity)
                    .frame(height: 40)
            }
            .buttonStyle(OldSafariButtonStyle())
            .accessibilityLabel("Bookmarks")

            Button {
                sheet = .tabs
            } label: {
                ZStack(alignment: .bottomTrailing) {
                    Image(systemName: "square.on.square")
                        .font(.system(size: 19, weight: .semibold))
                        .foregroundColor(OldSafari.icon)
                    Text("\(max(1, store.tabs.count))")
                        .font(.system(size: 9, weight: .bold))
                        .foregroundColor(OldSafari.ink)
                        .padding(.horizontal, 3)
                        .padding(.vertical, 1)
                        .background(
                            RoundedRectangle(cornerRadius: 3, style: .continuous)
                                .fill(OldSafari.icon)
                        )
                        .offset(x: 9, y: 4)
                }
                .frame(maxWidth: .infinity)
                .frame(height: 40)
            }
            .buttonStyle(OldSafariButtonStyle())
            .accessibilityLabel("Pages")
        }
        .padding(.horizontal, 4)
        .padding(.top, 4)
        .padding(.bottom, 2)
        .background(OldSafariBar())
        .overlay(Rectangle().fill(Color.black.opacity(0.28)).frame(height: 1), alignment: .top)
    }

    private var isBookmarked: Bool {
        guard let tab = activeTab else { return false }
        return store.bookmarks.contains(where: { $0.url == tab.url })
    }

    // MARK: Sidebar overlay (iPad / regular width or toggled)

    private func sidebarOverlay(width: CGFloat) -> some View {
        HStack(spacing: 0) {
            SidebarPanel(onSelectTab: { sheet = nil })
                .frame(width: width)
                .background(Color(UIColor.systemBackground))
                .shadow(color: Color.black.opacity(0.18), radius: 12, x: 2, y: 0)
                .transition(.move(edge: .leading))
            Color.black.opacity(0.18)
                .ignoresSafeArea()
                .onTapGesture { store.toggleSidebar() }
        }
        .zIndex(10)
    }

    // MARK: Sheets

    @ViewBuilder
    private func sheetContent(_ kind: BrowserSheet) -> some View {
        switch kind {
        case .history:
            HistorySheet()
                .environmentObject(store)
        case .bookmarks:
            BookmarksSheet()
                .environmentObject(store)
        case .readingList:
            BookmarksSheet(initialSegment: 1)
                .environmentObject(store)
        case .downloads:
            DownloadsSheet()
                .environmentObject(store)
        case .settings:
            SettingsSheet()
                .environmentObject(store)
        case .share:
            ShareSheet(items: store.shareItems())
                .ignoresSafeArea()
        case .tabs:
            TabsSheet()
                .environmentObject(store)
        case .extensionPopup(let extId):
            ExtensionPopupSheet(extId: extId, webView: popupWebView)
                .environmentObject(store)
        }
    }

    private func openExtensionAction(_ ext: InstalledExtension) {
        if ext.usesNativeWebExtension {
            if !store.extensions_.openPopup(for: ext.id, tabID: store.activeTabID) {
                store.showToast("This extension has no popup")
            }
            return
        }
        if ext.actionPopup.isEmpty {
            // No popup: fire browserAction.onClicked in the background page.
            store.extensions_.fireActionClicked(extId: ext.id, tabID: store.activeTabID)
            return
        }
        if let webView = store.extensions_.popupWebView(for: ext.id, tabID: store.activeTabID) {
            popupWebView = webView
            sheet = .extensionPopup(ext.id)
        }
    }

    // MARK: Remappable hardware keyboard shortcuts

    private var shortcutButtons: some View {
        Group {
            ForEach(ShortcutCatalog.all) { definition in
                let binding = store.keyEquivalent(for: definition.id)
                Button("") {
                    store.performShortcut(definition.id)
                }
                .keyboardShortcut(binding.0, modifiers: binding.1)
                .frame(width: 0, height: 0)
                .opacity(0.001)
                .accessibilityHidden(true)
            }
        }
    }
}

// MARK: - Old Safari Pages sheet (tab overview)

struct TabsSheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss

    private let columns = [GridItem(.adaptive(minimum: 150), spacing: 12)]

    var body: some View {
        NavigationStack {
            ScrollView {
                LazyVGrid(columns: columns, spacing: 12) {
                    ForEach(store.tabs) { tab in
                        tabCard(tab)
                    }
                }
                .padding(14)

                Button {
                    _ = store.newTab()
                    dismiss()
                } label: {
                    Label("New Tab", systemImage: "plus")
                        .font(.system(size: 15, weight: .semibold))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 11)
                        .background(
                            RoundedRectangle(cornerRadius: 9, style: .continuous)
                                .fill(Color.accentColor)
                        )
                        .foregroundColor(.white)
                }
                .padding(.horizontal, 14)
                .padding(.bottom, 16)
            }
            .background(Color(UIColor.systemGroupedBackground))
            .navigationTitle("Pages (\(store.tabs.count))")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") { dismiss() }
                }
            }
        }
    }

    private func tabCard(_ tab: TabItem) -> some View {
        let selected = tab.id == store.activeTabID
        let title = tab.title.isEmpty
            ? (BrowserURL.isStartPage(tab.url) ? "Start Page" : BrowserURL.host(tab.url))
            : tab.title
        return VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 6) {
                FaviconView(url: tab.faviconURL, size: 20, fallbackText: title, privateMode: tab.isPrivate)
                Text(title)
                    .font(.system(size: 13, weight: selected ? .bold : .regular))
                    .foregroundColor(OldSafari.ink)
                    .lineLimit(1)
                Spacer(minLength: 2)
                Button {
                    store.closeTab(tab.id)
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 16))
                        .foregroundColor(OldSafari.fieldIcon)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Close Tab")
            }
            Text(BrowserURL.isStartPage(tab.url) ? "Start Page" : BrowserURL.host(tab.url))
                .font(.system(size: 11))
                .foregroundColor(OldSafari.fieldIcon)
                .lineLimit(1)
            Spacer(minLength: 0)
            if tab.isLoading {
                ProgressView()
                    .controlSize(.mini)
                    .scaleEffect(0.6)
                    .frame(height: 8)
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, minHeight: 86, alignment: .topLeading)
        .background(
            RoundedRectangle(cornerRadius: 9, style: .continuous)
                .fill(LinearGradient(
                    colors: [Color.white, Color(red: 0.89, green: 0.92, blue: 0.95)],
                    startPoint: .top,
                    endPoint: .bottom
                ))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 9, style: .continuous)
                .stroke(selected ? OldSafari.locked : OldSafari.fieldStroke, lineWidth: selected ? 2 : 1)
        )
        .contentShape(Rectangle())
        .onTapGesture {
            store.selectTab(tab.id)
            dismiss()
        }
    }
}
