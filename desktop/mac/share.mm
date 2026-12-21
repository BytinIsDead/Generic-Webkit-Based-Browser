// macOS native share sheet (NSSharingServicePicker).
#import <Cocoa/Cocoa.h>

extern "C" void wbShowSharePicker(void* nsView, const char* url, const char* title)
{
    @autoreleasepool {
        NSView* view = (__bridge NSView*)nsView;
        if (!view)
            return;
        NSString* urlString = url ? [NSString stringWithUTF8String:url] : @"";
        NSString* titleString = title ? [NSString stringWithUTF8String:title] : @"";
        NSMutableArray* items = [NSMutableArray array];
        NSURL* nsUrl = urlString.length ? [NSURL URLWithString:urlString] : nil;
        if (nsUrl)
            [items addObject:nsUrl];
        if (titleString.length)
            [items addObject:titleString];
        if (items.count == 0)
            return;
        NSSharingServicePicker* picker = [[NSSharingServicePicker alloc] initWithItems:items];
        NSRect anchor = NSMakeRect(NSMidX(view.bounds) - 1.0, NSMaxY(view.bounds) - 48.0, 2.0, 2.0);
        [picker showRelativeToRect:anchor ofView:view preferredEdge:NSRectEdgeMinY];
    }
}
