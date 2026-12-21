#import "WBNativeExtensions.h"
#import <TargetConditionals.h>

#if TARGET_OS_IOS && __has_include(<WebKit/WKWebExtension.h>)
#import <WebKit/WKWebExtension.h>
#import <WebKit/WKWebExtensionContext.h>
#import <WebKit/WKWebExtensionController.h>
#import <WebKit/WKWebExtensionControllerConfiguration.h>
#import <WebKit/WKWebExtensionMatchPattern.h>
#import <UIKit/UIKit.h>
#define WB_HAVE_WKWEBEXTENSION 1
#else
#define WB_HAVE_WKWEBEXTENSION 0
#endif

#if WB_HAVE_WKWEBEXTENSION
@interface WBNativeExtensions () <WKWebExtensionControllerDelegate>
@property (nonatomic, strong, nullable) WKWebExtensionController *controller;
@property (nonatomic, strong) NSMutableArray<WKWebExtensionContext *> *contexts;
#endif
@property (nonatomic, copy) NSString *extensionsDirectory;
@property (nonatomic, copy) NSArray<NSString *> *enabledIDs;
@end

@implementation WBNativeExtensions

+ (WBNativeExtensions *)shared
{
    static WBNativeExtensions *instance = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        instance = [[WBNativeExtensions alloc] init];
    });
    return instance;
}

- (instancetype)init
{
    self = [super init];
    if (self) {
        _extensionsDirectory = @"";
        _enabledIDs = @[];
#if WB_HAVE_WKWEBEXTENSION
        _contexts = [NSMutableArray array];
#endif
    }
    return self;
}

- (BOOL)available
{
#if WB_HAVE_WKWEBEXTENSION
    if (@available(iOS 18.4, *))
        return YES;
#endif
    return NO;
}

- (void)configureWithDirectory:(NSString *)extensionsDirectory
            enabledExtensionIDs:(NSArray<NSString *> *)enabledExtensionIDs
                    completion:(void (^)(NSArray<NSString *> *))completion
{
#if WB_HAVE_WKWEBEXTENSION
    if (@available(iOS 18.4, *)) {
        self.extensionsDirectory = extensionsDirectory ?: @"";
        self.enabledIDs = enabledExtensionIDs ?: @[];
        [self unloadAll];
        WKWebExtensionControllerConfiguration *configuration = [WKWebExtensionControllerConfiguration defaultConfiguration];
        self.controller = [[WKWebExtensionController alloc] initWithConfiguration:configuration];
        self.controller.delegate = self;
        [self loadExtensionsWithCompletion:completion];
        return;
    }
#endif
    if (completion)
        dispatch_async(dispatch_get_main_queue(), ^{ completion(@[]); });
}

- (void)reload
{
#if WB_HAVE_WKWEBEXTENSION
    if (@available(iOS 18.4, *)) {
        if (self.extensionsDirectory.length == 0)
            return;
        [self unloadAll];
        WKWebExtensionControllerConfiguration *configuration = [WKWebExtensionControllerConfiguration defaultConfiguration];
        self.controller = [[WKWebExtensionController alloc] initWithConfiguration:configuration];
        self.controller.delegate = self;
        [self loadExtensionsWithCompletion:nil];
    }
#endif
}

- (void)attachToConfiguration:(WKWebViewConfiguration *)configuration
{
#if WB_HAVE_WKWEBEXTENSION
    if (@available(iOS 18.4, *)) {
        if (self.controller)
            configuration.webExtensionController = self.controller;
    }
#else
    (void)configuration;
#endif
}

- (BOOL)openPopupForExtensionID:(NSString *)extensionID
{
#if WB_HAVE_WKWEBEXTENSION
    if (@available(iOS 18.4, *)) {
        for (WKWebExtensionContext *context in self.contexts) {
            if (![context.uniqueIdentifier isEqualToString:extensionID])
                continue;
            WKWebExtensionAction *action = [context actionForTab:nil];
            if (!action)
                return NO;
            UIViewController *popup = action.popupViewController;
            if (popup) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self presentViewController:popup];
                });
                return YES;
            }
            return NO;
        }
    }
#endif
    (void)extensionID;
    return NO;
}

#if WB_HAVE_WKWEBEXTENSION
- (void)presentViewController:(UIViewController *)controller
{
    UIWindow *keyWindow = nil;
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]])
            continue;
        UIWindowScene *windowScene = (UIWindowScene *)scene;
        for (UIWindow *window in windowScene.windows) {
            if (window.isKeyWindow) {
                keyWindow = window;
                break;
            }
        }
        if (!keyWindow)
            keyWindow = windowScene.windows.firstObject;
        if (keyWindow)
            break;
    }
    UIViewController *top = keyWindow.rootViewController;
    while (top.presentedViewController)
        top = top.presentedViewController;
    if (!top)
        return;
    controller.modalPresentationStyle = UIModalPresentationPopover;
    controller.popoverPresentationController.sourceView = top.view;
    controller.popoverPresentationController.sourceRect = CGRectMake(top.view.bounds.size.width / 2.0, top.view.bounds.size.height - 60.0, 1.0, 1.0);
    [top presentViewController:controller animated:YES completion:nil];
}

// WKWebExtensionControllerDelegate
- (void)webExtensionController:(WKWebExtensionController *)controller presentActionPopup:(WKWebExtensionAction *)action forContext:(WKWebExtensionContext *)context completionHandler:(void (^)(NSError * _Nullable))completionHandler
{
    (void)controller;
    (void)context;
    UIViewController *popup = action.popupViewController;
    if (popup) {
        [self presentViewController:popup];
        if (completionHandler)
            completionHandler(nil);
    } else if (completionHandler) {
        completionHandler([NSError errorWithDomain:@"WebKitBrowser" code:1 userInfo:@{NSLocalizedDescriptionKey: @"The extension has no popup."}]);
    }
}

- (void)unloadAll
{
    if (self.controller) {
        for (WKWebExtensionContext *context in self.contexts)
            [self.controller unloadExtensionContext:context error:nil];
    }
    [self.contexts removeAllObjects];
    self.controller = nil;
}

- (void)loadExtensionsWithCompletion:(void (^_Nullable)(NSArray<NSString *> *))completion
{
    if (@available(iOS 18.4, *)) {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSMutableArray<NSString *> *candidates = [NSMutableArray array];
        for (NSString *dirName in [fm contentsOfDirectoryAtPath:self.extensionsDirectory error:nil]) {
            NSString *manifest = [[self.extensionsDirectory stringByAppendingPathComponent:dirName] stringByAppendingPathComponent:@"manifest.json"];
            if (![fm fileExistsAtPath:manifest])
                continue;
            NSString *extensionID = [@"wb" stringByAppendingString:[[self fnv1aHex:dirName.lowercaseString] substringToIndex:MIN((NSUInteger)14, [self fnv1aHex:dirName.lowercaseString].length)]];
            if ([self.enabledIDs containsObject:extensionID] || [self.enabledIDs containsObject:dirName])
                [candidates addObject:dirName];
        }
        if (candidates.count == 0) {
            if (completion)
                dispatch_async(dispatch_get_main_queue(), ^{ completion(@[]); });
            return;
        }
        __block NSInteger pending = (NSInteger)candidates.count;
        NSMutableArray<NSString *> *loaded = [NSMutableArray array];
        __weak WBNativeExtensions *weakSelf = self;
        for (NSString *dirName in candidates) {
            NSString *extensionID = [@"wb" stringByAppendingString:[[self fnv1aHex:dirName.lowercaseString] substringToIndex:MIN((NSUInteger)14, [self fnv1aHex:dirName.lowercaseString].length)]];
            NSString *extensionPath = [self.extensionsDirectory stringByAppendingPathComponent:dirName];
            NSURL *resourceBase = [NSURL fileURLWithPath:extensionPath isDirectory:YES];
            [WKWebExtension extensionWithResourceBaseURL:resourceBase completionHandler:^(WKWebExtension * _Nullable extension, NSError * _Nullable error) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    WBNativeExtensions *strongSelf = weakSelf;
                    if (strongSelf && extension && !error) {
                        WKWebExtensionContext *context = [WKWebExtensionContext contextForExtension:extension];
                        if (context) {
                            context.uniqueIdentifier = extensionID;
                            // The browser has no interactive permission prompt at this layer: requested
                            // permissions and host patterns are granted so Manifest V2 extensions behave
                            // like their Safari counterparts.
                            for (NSString *permission in extension.requestedPermissions)
                                [context setPermissionStatus:WKWebExtensionContextPermissionStatusGrantedImplicitly forPermission:permission];
                            for (WKWebExtensionMatchPattern *pattern in extension.requestedPermissionMatchPatterns)
                                [context setPermissionStatus:WKWebExtensionContextPermissionStatusGrantedImplicitly forMatchPattern:pattern];
                            NSError *loadError = nil;
                            if (strongSelf.controller && [strongSelf.controller loadExtensionContext:context error:&loadError]) {
                                [strongSelf.contexts addObject:context];
                                [loaded addObject:extensionID];
                            } else {
                                NSLog(@"[WebKit Browser] extension %@ failed to load: %@", extensionID, loadError.localizedDescription);
                            }
                        }
                    } else if (error) {
                        NSLog(@"[WebKit Browser] extension %@ could not be parsed: %@", extensionID, error.localizedDescription);
                    }
                    pending -= 1;
                    if (pending <= 0 && completion)
                        completion([loaded copy]);
                });
            }];
        }
    }
}

- (NSString *)fnv1aHex:(NSString *)text
{
    uint64_t hash = 1469598103934665603ULL;
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    const uint8_t *bytes = data.bytes;
    for (NSUInteger i = 0; i < data.length; i++) {
        hash ^= (uint64_t)bytes[i];
        hash *= 1099511628211ULL;
    }
    return [NSString stringWithFormat:@"%016llx", (unsigned long long)hash];
}
#endif

@end
