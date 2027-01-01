#import <UIKit/UIKit.h>
#include "BloodIosAbi.h"

/// One Blood window per controller. Link the app's generated BloodApp.h and
/// archive (or pass BloodIosCallbacks), this adapter, and mac/metal_mac.m.
/// Main thread only.
@interface BloodViewController : UIViewController
- (instancetype)initWithSnapshotURL:(NSURL *)url;
- (instancetype)initWithCallbacks:(const BloodIosCallbacks *)callbacks;
- (instancetype)initWithSnapshotURL:(NSURL *)url
                          callbacks:(const BloodIosCallbacks *)callbacks;
@end
