import SwiftUI
import UIKit
import WebKit
import Combine

// MARK: - Shared helpers

extension BrowserURL {
    static func faviconGuess(for url: String) -> String {
        guard let parsed = URL(string: url), let scheme = parsed.scheme, let host = parsed.host else { return "" }
        return "\(scheme)://\(host)/favicon.ico"
    }
}

private struct SheetHeader: View {
    let title: String
    var onDone: (() -> Void)? = nil
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        HStack {
            Text(title)
                .font(.title3.bold())
            Spacer()
            Button("Done") {
                if let onDone = onDone { onDone() } else { dismiss() }
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 12)
    }
}

// MARK: - Sidebar content (bookmarks + reading list)

struct SidebarPanel: View {
    @EnvironmentObject var store: BrowserStore
    @State private var segment: Int = 0
    @State private var search: String = ""
    var onSelectTab: (() -> Void)? = nil

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                Text("Bookmarks")
                    .font(.title3.bold())
                Spacer()
                Button {
                    store.toggleSidebar()
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 20))
                        .foregroundColor(.secondary)
                }
                .accessibilityLabel("Close Sidebar")
            }
            .padding(.horizontal, 14)
            .padding(.top, 14)
            .padding(.bottom, 8)

            Picker("", selection: $segment) {
                Text("Bookmarks").tag(0)
                Text("Reading List").tag(1)
            }
            .pickerStyle(.segmented)
            .padding(.horizontal, 14)

            if segment == 0 {
                TextField("Search Bookmarks", text: $search)
                    .textFieldStyle(.roundedBorder)
                    .autocorrectionDisabled(true)
                    .padding(.horizontal, 14)
                    .padding(.vertical, 8)
                ScrollView {
                    VStack(alignment: .leading, spacing: 10) {
                        ForEach(store.bookmarkFolders) { folder in
                            let items = filteredBookmarks.filter { $0.folderId == folder.id }
                            if !items.isEmpty {
                                Text(folder.title)
                                    .font(.system(size: 13, weight: .semibold))
                                    .foregroundColor(.secondary)
                                    .padding(.horizontal, 14)
                                ForEach(items) { bookmark in
                                    bookmarkRow(bookmark)
                                }
                            }
                        }
                        let rootItems = filteredBookmarks.filter { $0.folderId == nil }
                        if !rootItems.isEmpty {
                            Text("Bookmarks")
                                .font(.system(size: 13, weight: .semibold))
                                .foregroundColor(.secondary)
                                .padding(.horizontal, 14)
                            ForEach(rootItems) { bookmark in
                                bookmarkRow(bookmark)
                            }
                        }
                        if filteredBookmarks.isEmpty {
                            Text("No bookmarks yet. Tap the bookmark button in the toolbar to add this page.")
                                .font(.system(size: 13))
                                .foregroundColor(.secondary)
                                .padding(.horizontal, 14)
                                .padding(.top, 8)
                        }
                    }
                    .padding(.vertical, 4)
                }
            } else {
                ScrollView {
                    VStack(alignment: .leading, spacing: 10) {
                        let items = filteredReading
                        ForEach(items) { item in
                            Button {
                                openInTab(item.url)
                            } label: {
                                HStack(alignment: .top, spacing: 10) {
                                    FaviconView(url: BrowserURL.faviconGuess(for: item.url), size: 26, fallbackText: item.title.isEmpty ? BrowserURL.host(item.url) : item.title)
                                    VStack(alignment: .leading, spacing: 2) {
                                        Text(item.title.isEmpty ? item.url : item.title)
                                            .font(.system(size: 14, weight: .semibold))
                                            .foregroundColor(item.read ? .secondary : .primary)
                                            .lineLimit(2)
                                            .multilineTextAlignment(.leading)
                                        Text(BrowserURL.host(item.url))
                                            .font(.system(size: 12))
                                            .foregroundColor(.secondary)
                                        if !item.excerpt.isEmpty {
                                            Text(item.excerpt)
                                                .font(.system(size: 12))
                                                .foregroundColor(.secondary)
                                                .lineLimit(2)
                                                .multilineTextAlignment(.leading)
                                        }
                                    }
                                    Spacer(minLength: 0)
                                }
                                .padding(.horizontal, 14)
                                .padding(.vertical, 6)
                                .contentShape(Rectangle())
                            }
                            .buttonStyle(.plain)
                        }
                        if filteredReading.isEmpty {
                            Text("Reading List is empty. Add the current page with Cmd+Shift+D or the Share menu.")
                                .font(.system(size: 13))
                                .foregroundColor(.secondary)
                                .padding(.horizontal, 14)
                                .padding(.top, 8)
                        }
                    }
                    .padding(.vertical, 6)
                }
            }
        }
    }

    private var filteredBookmarks: [Bookmark] {
        let query = search.trimmingCharacters(in: .whitespaces).lowercased()
        let items = store.bookmarks.sorted { $0.addedAt > $1.addedAt }
        if query.isEmpty { return items }
        return items.filter { $0.title.lowercased().contains(query) || $0.url.lowercased().contains(query) }
    }

    private var filteredReading: [ReadingItem] {
        return store.readingList.sorted { $0.addedAt > $1.addedAt }
    }

    private func bookmarkRow(_ bookmark: Bookmark) -> some View {
        Button {
            openInTab(bookmark.url)
        } label: {
            HStack(spacing: 10) {
                FaviconView(url: BrowserURL.faviconGuess(for: bookmark.url), size: 26, fallbackText: bookmark.title.isEmpty ? BrowserURL.host(bookmark.url) : bookmark.title)
                VStack(alignment: .leading, spacing: 1) {
                    Text(bookmark.title.isEmpty ? bookmark.url : bookmark.title)
                        .font(.system(size: 14, weight: .medium))
                        .foregroundColor(.primary)
                        .lineLimit(1)
                    Text(BrowserURL.host(bookmark.url))
                        .font(.system(size: 12))
                        .foregroundColor(.secondary)
                        .lineLimit(1)
                }
                Spacer(minLength: 0)
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 5)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }

    private func openInTab(_ url: String) {
        if let id = store.activeTabID {
            store.loadTab(id, urlString: url)
        } else {
            _ = store.newTab(url: url, privateMode: false, select: true)
        }
        onSelectTab?()
    }
}

// MARK: - History

struct HistorySheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss
    @State private var query: String = ""

    var body: some View {
        NavigationStack {
            List {
                if filtered.isEmpty {
                    Text(query.isEmpty ? "No history yet." : "No matching pages.")
                        .foregroundColor(.secondary)
                }
                ForEach(filtered) { entry in
                    Button {
                        open(entry.url)
                    } label: {
                        HStack(spacing: 10) {
                            FaviconView(url: BrowserURL.faviconGuess(for: entry.url), size: 26, fallbackText: entry.title.isEmpty ? BrowserURL.host(entry.url) : entry.title)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(entry.title.isEmpty ? entry.url : entry.title)
                                    .font(.system(size: 15, weight: .medium))
                                    .foregroundColor(.primary)
                                    .lineLimit(1)
                                Text(entry.url)
                                    .font(.system(size: 12))
                                    .foregroundColor(.secondary)
                                    .lineLimit(1)
                            }
                            Spacer()
                            Text(entry.visitedAt, style: .relative)
                                .font(.system(size: 11))
                                .foregroundColor(.secondary)
                        }
                    }
                    .buttonStyle(.plain)
                    .swipeActions {
                        Button(role: .destructive) {
                            store.history.removeAll(where: { $0.id == entry.id })
                            store.saveHistory()
                        } label: {
                            Label("Delete", systemImage: "trash")
                        }
                    }
                }
            }
            .searchable(text: $query, placement: .navigationBarDrawer(displayMode: .always), prompt: "Search History")
            .navigationTitle("History")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarLeading) {
                    Button("Clear") {
                        store.clearHistory()
                    }
                    .disabled(store.history.isEmpty)
                }
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") { dismiss() }
                }
            }
        }
    }

    private var filtered: [HistoryEntry] {
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        let items = store.history.sorted { $0.visitedAt > $1.visitedAt }
        if q.isEmpty { return items }
        return items.filter { $0.title.lowercased().contains(q) || $0.url.lowercased().contains(q) }
    }

    private func open(_ url: String) {
        dismiss()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
            _ = store.newTab(url: url, privateMode: false, select: true)
        }
    }
}

// MARK: - Bookmarks manager

struct BookmarksSheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss
    @State var initialSegment: Int = 0
    @State private var segment: Int = 0
    @State private var newFolderName: String = ""
    @State private var showFolderAlert: Bool = false
    @State private var editFolderID: UUID?
    @State private var folderNameEdit: String = ""

    var body: some View {
        NavigationStack {
            VStack(spacing: 0) {
                Picker("", selection: $segment) {
                    Text("Bookmarks").tag(0)
                    Text("Reading List").tag(1)
                }
                .pickerStyle(.segmented)
                .padding(.horizontal, 16)
                .padding(.vertical, 8)

                if segment == 0 {
                    List {
                        Section("Bookmarks Bar") {
                            let barItems = store.bookmarks.filter { $0.folderId == nil }.sorted { $0.addedAt > $1.addedAt }
                            if barItems.isEmpty {
                                Text("No bookmarks in the bar.").foregroundColor(.secondary)
                            }
                            ForEach(barItems) { bookmark in
                                bookmarkRow(bookmark)
                            }
                        }
                        ForEach(store.bookmarkFolders) { folder in
                            Section {
                                let items = store.bookmarks.filter { $0.folderId == folder.id }.sorted { $0.addedAt > $1.addedAt }
                                if items.isEmpty {
                                    Text("Empty folder").foregroundColor(.secondary)
                                }
                                ForEach(items) { bookmark in
                                    bookmarkRow(bookmark)
                                }
                            } header: {
                                HStack {
                                    Text(folder.title)
                                    Spacer()
                                    Button("Rename") {
                                        editFolderID = folder.id
                                        folderNameEdit = folder.title
                                    }
                                    .font(.caption)
                                    Button(role: .destructive) {
                                        store.removeFolder(folder.id)
                                    } label: {
                                        Text("Delete").font(.caption)
                                    }
                                }
                            }
                        }
                    }
                } else {
                    List {
                        let items = store.readingList.sorted { $0.addedAt > $1.addedAt }
                        if items.isEmpty {
                            Text("Reading List is empty.").foregroundColor(.secondary)
                        }
                        ForEach(items) { item in
                            HStack(alignment: .top, spacing: 10) {
                                FaviconView(url: BrowserURL.faviconGuess(for: item.url), size: 26, fallbackText: item.title.isEmpty ? BrowserURL.host(item.url) : item.title)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(item.title.isEmpty ? item.url : item.title)
                                        .font(.system(size: 15, weight: item.read ? .regular : .semibold))
                                    Text(BrowserURL.host(item.url))
                                        .font(.system(size: 12))
                                        .foregroundColor(.secondary)
                                    if !item.excerpt.isEmpty {
                                        Text(item.excerpt)
                                            .font(.system(size: 12))
                                            .foregroundColor(.secondary)
                                            .lineLimit(2)
                                    }
                                }
                                Spacer()
                                Button {
                                    toggleRead(item)
                                } label: {
                                    Image(systemName: item.read ? "checkmark.circle.fill" : "circle")
                                }
                                .buttonStyle(.plain)
                            }
                            .contentShape(Rectangle())
                            .onTapGesture {
                                dismiss()
                                DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                                    _ = store.newTab(url: item.url, privateMode: false, select: true)
                                }
                            }
                            .swipeActions {
                                Button(role: .destructive) {
                                    store.readingList.removeAll(where: { $0.id == item.id })
                                    store.saveBookmarks()
                                } label: {
                                    Label("Delete", systemImage: "trash")
                                }
                            }
                        }
                    }
                }
            }
            .navigationTitle("Bookmarks")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarLeading) {
                    Button {
                        showFolderAlert = true
                    } label: {
                        Label("New Folder", systemImage: "folder.badge.plus")
                    }
                }
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") { dismiss() }
                }
            }
            .onAppear { segment = initialSegment }
            .alert("New Folder", isPresented: $showFolderAlert) {
                TextField("Folder name", text: $newFolderName)
                Button("Cancel", role: .cancel) { newFolderName = "" }
                Button("Add") {
                    let name = newFolderName.trimmingCharacters(in: .whitespaces)
                    if !name.isEmpty { store.addFolder(named: name) }
                    newFolderName = ""
                }
            }
            .alert("Rename Folder", isPresented: Binding(get: { editFolderID != nil }, set: { if !$0 { editFolderID = nil } })) {
                TextField("Folder name", text: $folderNameEdit)
                Button("Cancel", role: .cancel) { editFolderID = nil }
                Button("Save") {
                    if let id = editFolderID, let idx = store.bookmarkFolders.firstIndex(where: { $0.id == id }) {
                        let name = folderNameEdit.trimmingCharacters(in: .whitespaces)
                        if !name.isEmpty {
                            store.bookmarkFolders[idx].title = name
                            store.saveBookmarks()
                        }
                    }
                    editFolderID = nil
                }
            }
        }
    }

    private func bookmarkRow(_ bookmark: Bookmark) -> some View {
        HStack(spacing: 10) {
            FaviconView(url: BrowserURL.faviconGuess(for: bookmark.url), size: 26, fallbackText: bookmark.title.isEmpty ? BrowserURL.host(bookmark.url) : bookmark.title)
            VStack(alignment: .leading, spacing: 2) {
                Text(bookmark.title.isEmpty ? bookmark.url : bookmark.title)
                    .font(.system(size: 15, weight: .medium))
                    .lineLimit(1)
                Text(bookmark.url)
                    .font(.system(size: 12))
                    .foregroundColor(.secondary)
                    .lineLimit(1)
            }
            Spacer()
            Menu {
                Button("Open in New Tab") {
                    dismiss()
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                        _ = store.newTab(url: bookmark.url, privateMode: false, select: true)
                    }
                }
                Menu("Move to Folder") {
                    Button("Bookmarks Bar") {
                        store.moveBookmark(bookmark.id, to: nil)
                    }
                    ForEach(store.bookmarkFolders) { folder in
                        Button(folder.title) {
                            store.moveBookmark(bookmark.id, to: folder.id)
                        }
                    }
                }
                Button("Delete", role: .destructive) {
                    store.bookmarks.removeAll(where: { $0.id == bookmark.id })
                    store.saveBookmarks()
                }
            } label: {
                Image(systemName: "ellipsis.circle")
                    .foregroundColor(.secondary)
            }
        }
        .contentShape(Rectangle())
        .onTapGesture {
            dismiss()
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                _ = store.newTab(url: bookmark.url, privateMode: false, select: true)
            }
        }
    }

    private func toggleRead(_ item: ReadingItem) {
        guard let idx = store.readingList.firstIndex(where: { $0.id == item.id }) else { return }
        store.readingList[idx].read.toggle()
        store.saveBookmarks()
    }
}

// MARK: - Downloads

struct DownloadsSheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss
    @State private var now = Date()

    private let timer = Timer.publish(every: 0.5, on: .main, in: .common).autoconnect()

    var body: some View {
        NavigationStack {
            List {
                if store.downloads.isEmpty {
                    Text("No downloads yet.")
                        .foregroundColor(.secondary)
                }
                ForEach(store.downloads) { item in
                    VStack(alignment: .leading, spacing: 6) {
                        HStack {
                            Image(systemName: item.finished ? (item.ok ? "checkmark.circle.fill" : "xmark.octagon.fill") : "arrow.down.circle")
                                .foregroundColor(item.finished ? (item.ok ? .green : .red) : .accentColor)
                            Text(item.filename)
                                .font(.system(size: 15, weight: .semibold))
                                .lineLimit(1)
                            Spacer()
                            if item.finished && item.ok {
                                Button {
                                    share(path: item.path)
                                } label: {
                                    Image(systemName: "square.and.arrow.up")
                                }
                                .buttonStyle(.plain)
                            }
                        }
                        if !item.url.isEmpty {
                            Text(item.url)
                                .font(.system(size: 12))
                                .foregroundColor(.secondary)
                                .lineLimit(1)
                        }
                        if !item.finished {
                            ProgressView(value: progressValue(item))
                                .progressViewStyle(.linear)
                            HStack {
                                Text(byteText(item.received))
                                if item.total > 0 {
                                    Text("of \(byteText(item.total))")
                                }
                                Spacer()
                                if item.total > 0 {
                                    Text("\(Int(progressValue(item) * 100))%")
                                }
                            }
                            .font(.system(size: 12))
                            .foregroundColor(.secondary)
                        } else if !item.ok, !item.error.isEmpty {
                            Text(item.error)
                                .font(.system(size: 12))
                                .foregroundColor(.red)
                        }
                    }
                    .padding(.vertical, 2)
                    .swipeActions {
                        Button(role: .destructive) {
                            store.removeDownload(item.id)
                        } label: {
                            Label("Remove", systemImage: "trash")
                        }
                    }
                }
            }
            .onReceive(timer) { value in now = value }
            .navigationTitle("Downloads")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarLeading) {
                    Button("Clear Finished") {
                        store.downloads.removeAll(where: { $0.finished })
                        store.saveDownloads()
                    }
                }
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") { dismiss() }
                }
            }
        }
    }

    private func progressValue(_ item: DownloadItem) -> Double {
        _ = now
        if item.total > 0 {
            return min(1.0, max(0.0, Double(item.received) / Double(item.total)))
        }
        return item.finished ? 1.0 : 0.0
    }

    private func byteText(_ value: Int64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        return formatter.string(fromByteCount: max(0, value))
    }

    private func share(path: String) {
        let url = URL(fileURLWithPath: path)
        guard FileManager.default.fileExists(atPath: path) else { return }
        let activity = UIActivityViewController(activityItems: [url], applicationActivities: nil)
        UIKitPresenter.present(activity)
    }
}

// MARK: - Extension popup sheet

struct ExtensionPopupSheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss
    let extId: String
    let webView: WKWebView?

    var body: some View {
        NavigationStack {
            Group {
                if let webView = webView {
                    PopupWebView(webView: webView)
                } else {
                    ProgressView("Loading extension popup…")
                }
            }
            .navigationTitle(store.extensions.first(where: { $0.id == extId })?.name ?? "Extension")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") {
                        store.extensions_.tearDownPopup(extId)
                        dismiss()
                    }
                }
            }
        }
        .onDisappear {
            store.extensions_.tearDownPopup(extId)
        }
    }
}

// MARK: - Settings

struct SettingsSheet: View {
    @EnvironmentObject var store: BrowserStore
    @Environment(\.dismiss) private var dismiss
    @State private var showShortcuts = false
    @State private var userAgentDraft = ""
    @State private var initialUserAgent = ""

    var body: some View {
        NavigationStack {
            Form {
                Section("General") {
                    TextField("Homepage", text: Binding(
                        get: { store.settings.homepage },
                        set: { store.settings.homepage = $0 }
                    ))
                    .autocorrectionDisabled(true)
                    .textInputAutocapitalization(.never)
                    .keyboardType(.URL)

                    Picker("Search Engine", selection: Binding(
                        get: { store.settings.searchEngine },
                        set: { store.settings.searchEngine = $0 }
                    )) {
                        Text("DuckDuckGo").tag("duckduckgo")
                        Text("Google").tag("google")
                    }

                    TextField("Download Location", text: Binding(
                        get: { store.settings.downloadDirectory },
                        set: { store.settings.downloadDirectory = $0 }
                    ))
                    .autocorrectionDisabled(true)
                    .textInputAutocapitalization(.never)
                }

                Section("Privacy") {
                    Toggle("Block Pop-ups", isOn: Binding(
                        get: { store.settings.blockPopups },
                        set: { store.settings.blockPopups = $0 }
                    ))
                    Toggle("Save History", isOn: Binding(
                        get: { store.settings.saveHistory },
                        set: { store.settings.saveHistory = $0 }
                    ))
                    Toggle("Save Tabs on Quit", isOn: Binding(
                        get: { store.settings.restoreSession },
                        set: { store.settings.restoreSession = $0 }
                    ))
                    Button("Clear History") {
                        store.clearHistory()
                        store.showToast("History cleared")
                    }
                }

                Section("User Agent") {
                    TextField("Custom User Agent", text: $userAgentDraft)
                        .autocorrectionDisabled(true)
                        .textInputAutocapitalization(.never)
                    Text("Leave empty to use the WebKit default. Applies to open tabs when you tap Done.")
                        .font(.system(size: 12))
                        .foregroundColor(.secondary)
                }

                Section("Content Blocker") {
                    Toggle("Enable Content Blocker", isOn: Binding(
                        get: { store.settings.enableContentBlocker },
                        set: { newValue in
                            store.settings.enableContentBlocker = newValue
                            store.extensions_.refreshContentBlocker()
                        }
                    ))
                    Toggle("Enable AutoFill", isOn: Binding(
                        get: { store.settings.enableAutofill },
                        set: { store.settings.enableAutofill = $0 }
                    ))
                }

                AutoFillSettingsSection()

                Section("Reader") {
                    Picker("Reader Theme", selection: Binding(
                        get: { store.settings.readerTheme },
                        set: { newValue in
                            store.settings.readerTheme = newValue
                            if let id = store.activeTabID, store.activeTab?.readerActive == true {
                                store.controllers.existing(id)?.openReader(theme: newValue, fontSizePercent: store.settings.readerFontSizePercent)
                            }
                        }
                    )) {
                        Text("Light").tag("light")
                        Text("Sepia").tag("sepia")
                        Text("Dark").tag("dark")
                    }
                    Stepper("Reader Text Size: \(store.settings.readerFontSizePercent)%", value: Binding(
                        get: { store.settings.readerFontSizePercent },
                        set: { newValue in
                            store.settings.readerFontSizePercent = newValue
                            if let id = store.activeTabID, store.activeTab?.readerActive == true {
                                store.controllers.existing(id)?.openReader(theme: store.settings.readerTheme, fontSizePercent: newValue)
                            }
                        }
                    ), in: 70...200, step: 10)
                }

                Section("Extensions") {
                    Toggle("Enable Extensions", isOn: Binding(
                        get: { store.settings.enableExtensions },
                        set: { newValue in
                            store.settings.enableExtensions = newValue
                            store.extensions_.extensionsDidChange()
                        }
                    ))
                    if store.extensions.isEmpty {
                        Text("No extensions installed.").foregroundColor(.secondary)
                    }
                    ForEach(store.extensions) { ext in
                        HStack(alignment: .top, spacing: 10) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(ext.name)
                                    .font(.system(size: 15, weight: .semibold))
                                if !ext.manifestDescription.isEmpty {
                                    Text(ext.manifestDescription)
                                        .font(.system(size: 12))
                                        .foregroundColor(.secondary)
                                    }
                                Text("v\(ext.version) · \(ext.usesNativeWebExtension ? "WKWebExtension" : "Manifest V2 runtime")")
                                    .font(.system(size: 11))
                                    .foregroundColor(.secondary)
                            }
                            Spacer()
                            Toggle("", isOn: Binding(
                                get: { store.extensions.first(where: { $0.id == ext.id })?.enabled ?? ext.enabled },
                                set: { newValue in
                                    guard let idx = store.extensions.firstIndex(where: { $0.id == ext.id }) else { return }
                                    store.extensions[idx].enabled = newValue
                                    store.saveExtensions()
                                    store.extensions_.extensionsDidChange()
                                }
                            ))
                            .labelsHidden()
                        }
                    }
                    Button("Reload Extensions") {
                        store.extensions_.extensionsDidChange()
                        store.showToast("Extensions reloaded")
                    }
                }

                Section("Keyboard Shortcuts") {
                    Button("Edit Shortcuts") {
                        showShortcuts = true
                    }
                    ForEach(ShortcutCatalog.all.prefix(6)) { definition in
                        HStack {
                            Text(definition.title)
                            Spacer()
                            Text(ShortcutCatalog.display(store.settings.shortcuts[definition.id] ?? definition.defaultSpec))
                                .foregroundColor(.secondary)
                                .font(.system(.footnote, design: .monospaced))
                        }
                    }
                }
            }
            .navigationTitle("Settings")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Done") {
                        let ua = BrowserSettings.sanitizeUserAgent(userAgentDraft)
                        let changed = ua != initialUserAgent
                        store.settings.customUserAgent = ua
                        userAgentDraft = ua
                        initialUserAgent = ua
                        store.saveSettings()
                        if changed {
                            store.controllers.reloadWebTabs()
                            store.showToast("User agent updated")
                        }
                        dismiss()
                    }
                }
            }
            .onAppear {
                let ua = BrowserSettings.sanitizeUserAgent(store.settings.customUserAgent)
                userAgentDraft = ua
                initialUserAgent = ua
            }
            .navigationDestination(isPresented: $showShortcuts) {
                ShortcutsEditorView()
                    .environmentObject(store)
            }
        }
    }
}

// MARK: - AutoFill settings

struct AutoFillSettingsSection: View {
    @EnvironmentObject var store: BrowserStore
    @State private var editingProfile: AutofillProfile?
    @State private var showEditor = false

    var body: some View {
        Section("AutoFill Profiles") {
            if store.autofillProfiles.isEmpty {
                Text("No AutoFill profile yet. Add one to fill forms with one command.")
                    .font(.system(size: 13))
                    .foregroundColor(.secondary)
            }
            ForEach(store.autofillProfiles) { profile in
                Button {
                    editingProfile = profile
                    showEditor = true
                } label: {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(profile.label.isEmpty ? "Profile" : profile.label)
                                .font(.system(size: 15, weight: .semibold))
                                .foregroundColor(.primary)
                            Text([profile.fullName, profile.email, profile.phone].filter { !$0.isEmpty }.joined(separator: " · "))
                                .font(.system(size: 12))
                                .foregroundColor(.secondary)
                                .lineLimit(2)
                        }
                        Spacer()
                        Image(systemName: "chevron.right")
                            .font(.caption)
                            .foregroundColor(.secondary)
                    }
                }
                .buttonStyle(.plain)
                .swipeActions {
                    Button(role: .destructive) {
                        store.removeAutofillProfile(profile.id)
                    } label: {
                        Label("Delete", systemImage: "trash")
                    }
                }
            }
            Button {
                editingProfile = AutofillProfile()
                showEditor = true
            } label: {
                Label("Add Profile", systemImage: "plus.circle")
            }
        }
        .sheet(isPresented: $showEditor) {
            AutoFillProfileEditor(profile: editingProfile ?? AutofillProfile(), onSave: { saved in
                store.saveAutofillProfile(saved)
                showEditor = false
            }, onCancel: {
                showEditor = false
            })
            .environmentObject(store)
        }
    }
}

struct AutoFillProfileEditor: View {
    @State var profile: AutofillProfile
    let onSave: (AutofillProfile) -> Void
    let onCancel: () -> Void

    var body: some View {
        NavigationStack {
            Form {
                Section("Profile") {
                    TextField("Label", text: $profile.label)
                    TextField("Full Name", text: $profile.fullName)
                        .textContentType(.name)
                    TextField("Email", text: $profile.email)
                        .keyboardType(.emailAddress)
                        .textContentType(.emailAddress)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled(true)
                    TextField("Phone", text: $profile.phone)
                        .keyboardType(.phonePad)
                        .textContentType(.telephoneNumber)
                    TextField("Organization", text: $profile.organization)
                        .textContentType(.organizationName)
                    TextField("Street Address", text: $profile.addressLine)
                        .textContentType(.streetAddressLine1)
                    TextField("City", text: $profile.city)
                        .textContentType(.addressCity)
                    TextField("Postal Code", text: $profile.postalCode)
                        .textContentType(.postalCode)
                    TextField("Country", text: $profile.country)
                        .textContentType(.countryName)
                }
            }
            .navigationTitle("AutoFill Profile")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .navigationBarLeading) {
                    Button("Cancel") { onCancel() }
                }
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Save") { onSave(profile) }
                        .disabled(profile.fullName.isEmpty && profile.email.isEmpty && profile.phone.isEmpty && profile.addressLine.isEmpty)
                }
            }
        }
    }
}

// MARK: - Shortcuts editor

struct ShortcutsEditorView: View {
    @EnvironmentObject var store: BrowserStore
    @State private var editingID: String?
    @State private var draft: String = ""
    @State private var errorText: String = ""
    @State private var showError = false

    var body: some View {
        List {
            ForEach(ShortcutCatalog.all) { definition in
                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(definition.title)
                        Text(definition.id)
                            .font(.system(size: 11))
                            .foregroundColor(.secondary)
                    }
                    Spacer()
                    Button {
                        editingID = definition.id
                        draft = store.settings.shortcuts[definition.id] ?? definition.defaultSpec
                    } label: {
                        Text(ShortcutCatalog.display(store.settings.shortcuts[definition.id] ?? definition.defaultSpec))
                            .font(.system(.footnote, design: .monospaced))
                            .padding(.horizontal, 8)
                            .padding(.vertical, 4)
                            .background(Color(UIColor.secondarySystemFill), in: RoundedRectangle(cornerRadius: 6, style: .continuous))
                    }
                    .buttonStyle(.plain)
                }
            }
            Section {
                Button("Reset All to Defaults") {
                    store.settings.shortcuts = ShortcutCatalog.defaults
                    store.showToast("Shortcuts reset")
                }
            } footer: {
                Text("Shortcut format: modifiers and key joined by +, for example cmd+shift+r, cmd+option+b, escape. Use cmd for Command (⌘), option for Option (⌥), shift for Shift (⇧), ctrl for Control (⌃).")
            }
        }
        .navigationTitle("Shortcuts")
        .navigationBarTitleDisplayMode(.inline)
        .alert("Edit Shortcut", isPresented: Binding(get: { editingID != nil }, set: { if !$0 { editingID = nil } })) {
            TextField("cmd+shift+r", text: $draft)
                .autocorrectionDisabled(true)
                .textInputAutocapitalization(.never)
            Button("Cancel", role: .cancel) { editingID = nil }
            Button("Save") {
                let normalized = ShortcutCatalog.normalize(draft)
                if ShortcutCatalog.isValid(draft), !normalized.isEmpty {
                    if let id = editingID {
                        store.settings.shortcuts[id] = normalized
                        store.saveSettings()
                    }
                    editingID = nil
                } else {
                    errorText = "That shortcut is not valid. Use a format like cmd+shift+r."
                    showError = true
                }
            }
        }
        .alert("Invalid Shortcut", isPresented: $showError) {
            Button("OK", role: .cancel) { editingID = nil }
        } message: {
            Text(errorText)
        }
    }
}
