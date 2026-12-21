#import <Foundation/Foundation.h>
#import <WebKit/WebKit.h>

NS_ASSUME_NONNULL_BEGIN

/// Objective-C bridge to WKWebExtension (iOS 18.4+). The Swift extension manager uses it for
/// Manifest V2/V3 extensions when the system provides WKWebExtension and falls back to its own
/// Manifest V2 runtime on older iOS versions.
@interface WBNativeExtensions : NSObject

@property (class, nonatomic, readonly) WBNativeExtensions *shared;

/// YES when the SDK headers and the running iOS version support WKWebExtension.
@property (nonatomic, readonly) BOOL available;

/// Loads the unpacked extensions found in `extensionsDirectory` whose ids are listed in
/// `enabledExtensionIDs`. `completion` is called on the main queue with the loaded ids.
- (void)configureWithDirectory:(NSString *)extensionsDirectory
            enabledExtensionIDs:(NSArray<NSString *> *)enabledExtensionIDs
                    completion:(void (^_Nullable)(NSArray<NSString *> *loadedIDs))completion
    NS_SWIFT_NAME(configure(directory:enabledIDs:completion:));

/// Attaches the extension controller to a web view configuration (no-op when unavailable).
- (void)attachToConfiguration:(WKWebViewConfiguration *)configuration NS_SWIFT_NAME(attach(to:));

/// Reloads the extension list (call after extensions are installed or toggled).
- (void)reload;

/// Shows the toolbar popup of a natively loaded extension (returns NO when unavailable).
- (BOOL)openPopupForExtensionID:(NSString *)extensionID NS_SWIFT_NAME(openPopup(forExtensionID:));

@end

NS_ASSUME_NONNULL_END
