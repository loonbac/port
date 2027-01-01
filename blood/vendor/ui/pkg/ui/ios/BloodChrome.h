// Native UIKit chrome helpers for pkg/ui/ios: passthrough overlay view,
// sRGB color conversion, Liquid Glass / blur effect reconciliation, ui.Menu v1
// wire framing decoder and anchor layer, sheet detent configuration, and
// UIAlertController construction.
#pragma once

#import <UIKit/UIKit.h>
#import "BloodSeamFrame.h"

NS_ASSUME_NONNULL_BEGIN

/// UIView subclass that passes touches through when no subview claims them.
@interface BloodPassthroughView : UIView
@end

/// Converts a non-premultiplied 8-bit sRGB color into a UIColor.
UIColor *BloodColorFromRgba8(BloodIosRgba8 color);

/// Applies UIGlassEffect (iOS 26+ SDK and runtime, when Reduce Transparency is
/// off) or a blur/opaque fallback. Never sets `alpha < 1.0` or `layer.mask` on
/// `view`.
void BloodApplyGlassEffect(UIVisualEffectView *view,
                           uint8_t style,
                           uint8_t appearance,
                           BOOL hasTint,
                           BloodIosRgba8 tint,
                           float cornerRadius,
                           BOOL capsule,
                           BOOL interactive);

/// Decodes a `ui.Menu` v1 binary wire buffer (pkg/ui/menu.blood) into a
/// `UIMenu`, checking wire framing and safety bounds: version, byte/node/depth/
/// label-length limits, known tags and item flags, non-zero item IDs, valid
/// UTF-8 labels, and balanced submenus. Returns nil on malformed input.
///
/// Semantic policy (hidden/control label scalars, key-chord validity, and
/// duplicate item IDs) stays owned by `pkg/ui/menu.blood` (`ui.Menu` /
/// `ui.decode_menu`) rather than duplicated here. `HAS_KEY` 6-byte suffixes are
/// skipped and are not attached as `UIKeyCommand` shortcuts.
UIMenu * _Nullable BloodDecodeMenuWire(NSData * _Nullable wire,
                                       NSString * _Nullable title,
                                       void (^ _Nullable onPick)(uint32_t itemId));

/// Reconciles native glass slots (and grouped UIGlassContainerEffect wrappers
/// on iOS 26+) in `slots` z-order (later entries stack above earlier ones).
///
/// Contiguous visible slots sharing the same `groupId` and clip merge into one
/// container (wrapped in a `clipsToBounds` view when any member extends outside
/// the shared `clipRect`, keeping members as direct children). An intervening
/// slot or differing clip starts a separate container run so `slots` z-order
/// and clipping are always preserved.
/// `BLOOD_IOS_GLASS_FLAG_PROMINENT` is not yet mapped to a distinct style.
@interface BloodGlassLayer : UIView
/// Stage-space rects for visible slots carrying BLOOD_IOS_GLASS_FLAG_BLOCKS_SCROLL,
/// intersected with `clipRect` when `hasClip` is YES.
@property(nonatomic, copy, readonly) NSArray<NSValue *> *blockingRects;
@property(nonatomic, readonly) NSUInteger slotCount;

- (void)applySlots:(NSArray<BloodGlassSlot *> *)slots;
- (void)refreshForEnvironmentChange;
@end

/// Reconciles PRIMARY_TAP transparent UIButtons and indexes CONTEXT_LONG_PRESS
/// anchors in `anchors` z-order (later entries stack above earlier ones).
/// Callers that attach anchors inside a scroll proxy should partition anchors by
/// `BloodMenuAnchor.scrollSlotId` before calling `applyAnchors:`.
@interface BloodMenuLayer : BloodPassthroughView
@property(nonatomic, copy, readonly) NSArray<UIButton *> *visiblePrimaryButtons;
@property(nonatomic, readonly) NSUInteger totalAnchorCount;
@property(nonatomic, readonly) NSUInteger primaryCount;
@property(nonatomic, readonly) NSUInteger contextCount;

/// Updates primary-tap buttons and context-menu anchors. Primary-tap anchors
/// whose `menuWire` fails `BloodDecodeMenuWire` or whose clipped rect is under
/// 1 pt on either axis are hidden. `blockingRects` are enforced per touch point
/// in `hitTest:withEvent:` for non-OVERLAY anchors so uncovered portions stay
/// tappable. Actions from removed or wire-replaced anchors are ignored; re-runs
/// with identical wire dispatch through the latest `onPick`.
- (void)applyAnchors:(NSArray<BloodMenuAnchor *> *)anchors
       blockingRects:(NSArray<NSValue *> *)blockingRects
              onPick:(void (^ _Nullable)(uint64_t anchorId, uint32_t itemId))onPick;

- (nullable BloodMenuAnchor *)contextAnchorAtPoint:(CGPoint)point
                                     blockingRects:(NSArray<NSValue *> *)blockingRects;
@end

/// Identifier used for custom-height sheet detents.
FOUNDATION_EXPORT UISheetPresentationControllerDetentIdentifier const BloodSheetCustomDetentIdentifier;

/// Configures a UISheetPresentationController from a decoded BloodSheetSpec,
/// ordering `detents` from smallest to largest height as UIKit requires.
/// Pass the current container/safe-area height in `maximumDetentHeight` (and
/// re-call on container size changes) so a custom detent is placed on the right
/// side of `mediumDetent`; the custom resolver also clamps against the live
/// resolved `mediumDetent` (when active) to preserve ascending order across
/// mid-transition geometry changes.
/// `BLOOD_IOS_SHEET_FLAG_GLASS_BACKGROUND` is applied by the hosting sheet
/// view controller rather than the presentation controller.
void BloodConfigureSheetPresentation(UISheetPresentationController *sheet,
                                     BloodSheetSpec *spec,
                                     CGFloat maximumDetentHeight,
                                     BOOL updateSelectedDetent);

/// Builds a UIAlertController (UIAlertControllerStyleAlert) from a decoded
/// BloodAlertSlot. `onResult` receives `slot.alertId` and `UI_ALERT_CONFIRM`
/// or `UI_ALERT_CANCEL` from `ui_host_abi.h`.
UIAlertController *BloodBuildAlertController(BloodAlertSlot *slot,
                                             void (^ _Nullable onResult)(int32_t alertId, int32_t result));

NS_ASSUME_NONNULL_END
