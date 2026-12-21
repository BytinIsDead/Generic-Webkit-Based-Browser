import SwiftUI

@main
struct WebKitBrowserApp: App {
    @StateObject private var store = BrowserStore()

    var body: some Scene {
        WindowGroup {
            BrowserView()
                .environmentObject(store)
                .onOpenURL { url in
                    let target = url.absoluteString
                    if BrowserURL.isStartPage(target) || BrowserURL.isWebURL(target) {
                        _ = store.newTab(url: target, privateMode: false, select: true)
                    }
                }
        }
    }
}
