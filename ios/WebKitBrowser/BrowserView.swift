import SwiftUI
import UIKit
import WebKit

// MARK: - Sheets

enum BrowserSheet: Identifiable {
    case history
    case bookmarks
    case readingList
    case downloads
    case settings
    case share
    case extensionPopup(String)

    var id: String {
        switch self {
        case .history: return "history"
        case .bookmarks: return "bookmarks"
        case .readingList: return "readingList"
        case .downloads: return "downloads"
        case .settings: return "settings"
        case .share: return "share"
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
    @State private var addressFocused: Bool = false
    @Environment(\.horizontalSizeClass) private var horizontalSizeClass

    private var activeTab: TabItem? { store.activeTab }

    var body: some View {
        GeometryReader { geometry in
            ZStack(alignment: .leading) {
                VStack(spacing: 0) {
                    tabStrip
                    Divider()
                    addressBar
                    progressBar
                    if store.showFindBar {
                        findBar
                        Divider()
                    }
                    content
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

    // MARK: Tab strip

    private var tabStrip: some View {
        HStack(spacing: 0) {
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: 6) {
                    ForEach(store.tabs) { tab in
                        tabChip(tab)
                    }
                }
                .padding(.horizontal, 8)
                .padding(.vertical, 6)
            }
            Button {
                _ = store.newTab()
                addressFocused = true
            } label: {
                Image(systemName: "plus")
                    .font(.system(size: 17, weight: .semibold))
                    .frame(width: 40, height: 36)
            }
            .accessibilityLabel("New Tab")
        }
        .background(Color(UIColor.secondarySystemBackground))
    }

    private func tabChip(_ tab: TabItem) -> some View {
        let selected = tab.id == store.activeTabID
        return HStack(spacing: 6) {
            FaviconView(url: tab.faviconURL, size: 18, fallbackText: tab.title.isEmpty ? BrowserURL.host(tab.url) : tab.title, privateMode: tab.isPrivate)
            Text(tab.title.isEmpty ? (BrowserURL.isStartPage(tab.url) ? "Start Page" : BrowserURL.host(tab.url)) : tab.title)
                .font(.system(size: 13, weight: selected ? .semibold : .regular))
                .lineLimit(1)
                .foregroundColor(selected ? .primary : .secondary)
            if tab.isLoading {
                ProgressView()
                    .controlSize(.mini)
                    .scaleEffect(0.6)
                    .frame(width: 12, height: 12)
            }
            Button {
                store.closeTab(tab.id)
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 10, weight: .bold))
                    .foregroundColor(.secondary)
                    .frame(width: 18, height: 18)
            }
            .accessibilityLabel("Close Tab")
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .frame(maxWidth: 200)
        .background(
            RoundedRectangle(cornerRadius: 9, style: .continuous)
                .fill(selected ? Color(UIColor.systemBackground) : Color.clear)
        )
        .overlay(
            RoundedRectangle(cornerRadius: 9, style: .continuous)
                .stroke(selected ? Color.accentColor.opacity(0.35) : Color.clear, lineWidth: 1)
        )
        .contentShape(Rectangle())
        .onTapGesture {
            store.selectTab(tab.id)
        }
    }

    // MARK: Smart search field

    private var addressBar: some View {
        HStack(spacing: 8) {
            Button {
                store.goBack()
            } label: {
                Image(systemName: "chevron.left")
                    .font(.system(size: 19, weight: .medium))
                    .frame(width: 34, height: 36)
            }
            .disabled(!(activeTab?.canGoBack ?? false))
            .accessibilityLabel("Back")

            Button {
                store.goForward()
            } label: {
                Image(systemName: "chevron.right")
                    .font(.system(size: 19, weight: .medium))
                    .frame(width: 34, height: 36)
            }
            .disabled(!(activeTab?.canGoForward ?? false))
            .accessibilityLabel("Forward")

            HStack(spacing: 6) {
                securityIcon
                TextField("Search or enter website name", text: $store.addressText)
                    .font(.system(size: 15))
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
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundColor(activeTab?.readerActive == true ? .accentColor : .secondary)
                            .frame(width: 24, height: 24)
                    }
                    .accessibilityLabel("Reader")
                }
                if addressFocused && !store.addressText.isEmpty {
                    Button {
                        store.addressText = ""
                    } label: {
                        Image(systemName: "xmark.circle.fill")
                            .foregroundColor(.secondary)
                            .font(.system(size: 15))
                    }
                    .accessibilityLabel("Clear")
                }
            }
            .padding(.horizontal, 10)
            .frame(height: 38)
            .background(
                RoundedRectangle(cornerRadius: 12, style: .continuous)
                    .fill(Color(UIColor.tertiarySystemFill))
            )
            .overlay(
                RoundedRectangle(cornerRadius: 12, style: .continuous)
                    .stroke(addressFocused ? Color.accentColor.opacity(0.5) : Color.clear, lineWidth: 1.5)
            )

            if activeTab?.isLoading == true {
                Button {
                    store.stopLoading()
                } label: {
                    Image(systemName: "xmark")
                        .font(.system(size: 17, weight: .semibold))
                        .frame(width: 34, height: 36)
                }
                .accessibilityLabel("Stop")
            } else {
                Button {
                    store.reload()
                } label: {
                    Image(systemName: "arrow.clockwise")
                        .font(.system(size: 17, weight: .medium))
                        .frame(width: 34, height: 36)
                }
                .accessibilityLabel("Reload")
            }

            Button {
                sheet = .share
            } label: {
                Image(systemName: "square.and.arrow.up")
                    .font(.system(size: 18, weight: .medium))
                    .frame(width: 34, height: 36)
            }
            .accessibilityLabel("Share")

            Button {
                _ = store.newTab()
                addressFocused = true
            } label: {
                Image(systemName: "plus.square.on.square")
                    .font(.system(size: 18, weight: .medium))
                    .frame(width: 34, height: 36)
            }
            .accessibilityLabel("New Tab")
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .background(Color(UIColor.systemBackground))
    }

    private var securityIcon: some View {
        Group {
            if let tab = activeTab {
                if BrowserURL.isStartPage(tab.url) {
                    Image(systemName: "house.fill")
                        .foregroundColor(.secondary)
                } else if BrowserURL.isSecure(tab.url) {
                    Image(systemName: "lock.fill")
                        .foregroundColor(.green)
                } else if BrowserURL.isWebURL(tab.url) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundColor(.orange)
                } else {
                    Image(systemName: "globe")
                        .foregroundColor(.secondary)
                }
            } else {
                Image(systemName: "magnifyingglass")
                    .foregroundColor(.secondary)
            }
        }
        .font(.system(size: 13, weight: .semibold))
    }

    // MARK: Progress bar

    @ViewBuilder
    private var progressBar: some View {
        if let tab = activeTab, tab.isLoading {
            GeometryReader { proxy in
                ZStack(alignment: .leading) {
                    Color.clear
                    Rectangle()
                        .fill(Color.accentColor)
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
                    .foregroundColor(.secondary)
                TextField("Find on Page", text: Binding(
                    get: { store.findQuery },
                    set: { store.setFindQuery($0) }
                ))
                .font(.system(size: 15))
                .textFieldStyle(.plain)
                .autocorrectionDisabled(true)
                .textInputAutocapitalization(.never)
                .onSubmit { store.findNext() }
                Text(store.findCount > 0 ? "\(store.findIndex + 1) of \(store.findCount)" : (store.findQuery.isEmpty ? "" : "Not found"))
                    .font(.system(size: 13))
                    .foregroundColor(.secondary)
                Button {
                    store.findMatchCase.toggle()
                    store.setFindQuery(store.findQuery)
                } label: {
                    Text("Aa")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(store.findMatchCase ? .accentColor : .secondary)
                }
                .accessibilityLabel("Match Case")
                Button {
                    store.findPrevious()
                } label: {
                    Image(systemName: "chevron.up")
                }
                .accessibilityLabel("Previous Match")
                Button {
                    store.findNext()
                } label: {
                    Image(systemName: "chevron.down")
                }
                .accessibilityLabel("Next Match")
                Button {
                    store.closeFind()
                } label: {
                    Image(systemName: "xmark")
                }
                .accessibilityLabel("Close Find")
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(
                RoundedRectangle(cornerRadius: 10, style: .continuous)
                    .fill(Color(UIColor.secondarySystemBackground))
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
                bottomBar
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

    private var bottomBar: some View {
        HStack {
            Button {
                store.toggleSidebar()
            } label: {
                Image(systemName: "sidebar.left")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("Sidebar")

            Button {
                sheet = .bookmarks
            } label: {
                Image(systemName: "book")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("Bookmarks")

            Button {
                sheet = .history
            } label: {
                Image(systemName: "clock.arrow.circlepath")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("History")

            Button {
                store.applyAutofillToActive()
            } label: {
                Image(systemName: "person.text.rectangle")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("AutoFill")

            Button {
                store.toggleActiveBookmark()
            } label: {
                Image(systemName: isBookmarked ? "book.fill" : "bookmark")
                    .font(.system(size: 19))
                    .foregroundColor(isBookmarked ? .accentColor : .primary)
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("Bookmark")

            Button {
                sheet = .downloads
            } label: {
                Image(systemName: "arrow.down.circle")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("Downloads")

            Button {
                sheet = .settings
            } label: {
                Image(systemName: "gearshape")
                    .font(.system(size: 19))
                    .frame(maxWidth: .infinity)
            }
            .accessibilityLabel("Settings")
        }
        .padding(.vertical, 9)
        .padding(.horizontal, 4)
        .background(.ultraThinMaterial)
        .overlay(Divider(), alignment: .top)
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
