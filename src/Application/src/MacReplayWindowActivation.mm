#import <AppKit/AppKit.h>

// Cocoa background replay deliberately starts without a foreground transform.
// Only an explicit click on this process's registered Journal tool opts into
// normal foreground activation. This never targets another process.
void activateMacReplayApplication() {
    if ([NSApp activationPolicy] != NSApplicationActivationPolicyRegular)
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp activateIgnoringOtherApps:YES];
}
