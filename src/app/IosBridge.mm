#include "app/IosBridge.h"

#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

@interface PLPickerDelegate : NSObject <UIDocumentPickerDelegate>
@property(nonatomic) void (*done)(void*, const char*);
@property(nonatomic) void* userdata;
@end

@implementation PLPickerDelegate
- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    if (urls.count > 0 && self.done) self.done(self.userdata, urls[0].fileSystemRepresentation);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
}
@end

namespace pl::ios {

static PLPickerDelegate* gDelegate;  // the picker holds its delegate weakly

static UIViewController* topController() {
    UIWindow* window = nil;
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:UIWindowScene.class]) continue;
        for (UIWindow* w in ((UIWindowScene*)scene).windows)
            if (w.isKeyWindow) window = w;
    }
    UIViewController* vc = window.rootViewController;
    while (vc.presentedViewController) vc = vc.presentedViewController;
    return vc;
}

void pickFile(void (*done)(void*, const char*), void* userdata) {
    @autoreleasepool {
        // Game Boy files have no system file type: allow any file (asCopy: we get our own copy).
        UIDocumentPickerViewController* picker =
            [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[ UTTypeItem ] asCopy:YES];
        gDelegate = [PLPickerDelegate new];
        gDelegate.done = done;
        gDelegate.userdata = userdata;
        picker.delegate = gDelegate;
        picker.allowsMultipleSelection = NO;
        [topController() presentViewController:picker animated:YES completion:nil];
    }
}

std::string documentsDir() {
    @autoreleasepool {
        NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        if (dirs.count == 0) return {};
        return std::string(dirs[0].fileSystemRepresentation) + "/";
    }
}

void openSideStore() {
    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:@"sidestore://"];
        [UIApplication.sharedApplication openURL:url options:@{} completionHandler:nil];
    }
}

}  // namespace pl::ios
