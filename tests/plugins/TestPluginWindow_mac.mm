// The test synths' editor on macOS: an NSView child of the host's view,
// painted like the Windows one (teal, the plugin's name in white).

#include "TestPluginWindow.h"

#import <Cocoa/Cocoa.h>

// Each test plugin binary has its own copy of this class. The Objective-C
// runtime has one class namespace per process, so the name carries the
// plugin's target name (RGSDAW_TEST_VIEW_CLASS, set by CMake): two test
// plugins loaded in one host don't clash.
#ifndef RGSDAW_TEST_VIEW_CLASS
#define RGSDAW_TEST_VIEW_CLASS RgsDawTestPluginView
#endif

@interface RGSDAW_TEST_VIEW_CLASS : NSView
@property(nonatomic, copy) NSString* text;
@end

@implementation RGSDAW_TEST_VIEW_CLASS
- (BOOL)isFlipped {
    return YES;
}
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [[NSColor colorWithSRGBRed:24 / 255.0 green:120 / 255.0 blue:116 / 255.0 alpha:1.0] setFill];
    NSRectFill(self.bounds);
    NSMutableParagraphStyle* centred = [[NSMutableParagraphStyle alloc] init];
    centred.alignment = NSTextAlignmentCenter;
    NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont boldSystemFontOfSize:13],
        NSForegroundColorAttributeName : [NSColor whiteColor],
        NSParagraphStyleAttributeName : centred,
    };
    const NSRect bounds = self.bounds;
    const NSSize size = [self.text boundingRectWithSize:bounds.size options:NSStringDrawingUsesLineFragmentOrigin attributes:attrs]
                            .size;
    const NSRect box = NSMakeRect(0, (bounds.size.height - size.height) / 2, bounds.size.width, size.height);
    [self.text drawWithRect:box options:NSStringDrawingUsesLineFragmentOrigin attributes:attrs];
}
@end

namespace rgsdaw_test {

void* CreateTestView(void* parent, const char* text) {
    NSView* host = (__bridge NSView*)parent;
    if (host == nil) return nullptr;
    RGSDAW_TEST_VIEW_CLASS* view =
        [[RGSDAW_TEST_VIEW_CLASS alloc] initWithFrame:NSMakeRect(0, 0, kViewWidth, kViewHeight)];
    view.text = [NSString stringWithUTF8String:text];
    [host addSubview:view];
    return (__bridge_retained void*)view; // the plugin owns it until DestroyTestView
}

void DestroyTestView(void* view) {
    if (view == nullptr) return;
    NSView* v = (__bridge_transfer NSView*)view;
    [v removeFromSuperview];
}

void ShowTestView(void* view, bool show) {
    if (view != nullptr) ((__bridge NSView*)view).hidden = !show;
}

} // namespace rgsdaw_test
