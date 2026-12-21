import Foundation
import UIKit
import WebKit

// MARK: - Bundled page scripts

enum Scripts {
    private static var cache: [String: String] = [:]

    /// Loads one of the shared JavaScript libraries bundled in Resources (find.js, reader.js, ...).
    static func js(_ name: String) -> String {
        if let cached = cache[name] { return cached }
        let url = Bundle.main.url(forResource: name, withExtension: "js", subdirectory: "Resources")
            ?? Bundle.main.url(forResource: name, withExtension: "js")
        guard let url = url, let text = try? String(contentsOf: url, encoding: .utf8) else { return "" }
        cache[name] = text
        return text
    }

    /// JSON-encodes a Swift string as a JavaScript string literal.
    static func jsString(_ text: String) -> String {
        let data = (try? JSONSerialization.data(withJSONObject: [text], options: [])) ?? Data("[\"\"]".utf8)
        let array = String(data: data, encoding: .utf8) ?? "[\"\"]"
        // Strip the surrounding array brackets: ["..."] -> "..."
        guard array.count >= 2 else { return "\"\"" }
        return String(array.dropFirst().dropLast())
    }

    /// JSON text for any JSON-serializable value (objects, arrays, strings, numbers).
    static func jsonString(_ object: Any) -> String {
        guard JSONSerialization.isValidJSONObject(object),
              let data = try? JSONSerialization.data(withJSONObject: object, options: []),
              let text = String(data: data, encoding: .utf8) else { return "{}" }
        return text
    }

    /// Parses a JSON string returned from `evaluateJavaScript` into a dictionary.
    static func parseObject(_ value: Any?) -> [String: Any]? {
        if let dict = value as? [String: Any] { return dict }
        guard let text = value as? String, let data = text.data(using: .utf8) else { return nil }
        return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
    }
}

// MARK: - Extension identifiers

enum ExtensionID {
    /// Matches the shared core: "wb" + first 14 hex digits of FNV-1a 64 over the lowercased
    /// directory name (offset basis 1469598103934665603, prime 1099511628211, 64-bit wrap).
    static func make(fromDirectoryName name: String) -> String {
        var hash: UInt64 = 1469598103934665603
        for byte in Array(name.lowercased().utf8) {
            hash ^= UInt64(byte)
            hash = hash &* 1099511628211
        }
        let hex = String(hash, radix: 16, uppercase: false)
        let padded = String(repeating: "0", count: max(0, 16 - hex.count)) + hex
        return "wb" + String(padded.prefix(14))
    }
}

// MARK: - UIKit presentation helpers

enum UIKitPresenter {
    static func topViewController() -> UIViewController? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        let scene = scenes.first(where: { $0.activationState == .foregroundActive }) ?? scenes.first
        var top = scene?.windows.first(where: { $0.isKeyWindow })?.rootViewController ?? scene?.windows.first?.rootViewController
        while let presented = top?.presentedViewController {
            top = presented
        }
        return top
    }

    static func present(_ viewController: UIViewController, animated: Bool = true) {
        DispatchQueue.main.async {
            guard let top = topViewController() else { return }
            if let alert = viewController as? UIAlertController, alert.preferredStyle == .actionSheet, top.traitCollection.userInterfaceIdiom == .pad,
               let popover = alert.popoverPresentationController {
                popover.sourceView = top.view
                popover.sourceRect = CGRect(x: top.view.bounds.midX, y: top.view.bounds.maxY - 40, width: 1, height: 1)
            }
            top.present(viewController, animated: animated)
        }
    }

    static func showAlert(title: String, message: String) {
        let alert = UIAlertController(title: title, message: message, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "OK", style: .default))
        present(alert)
    }
}
