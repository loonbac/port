// Objective-C model objects and strict little-endian decoder for pkg/ui/ios's
// SeamFrame v1 wire format (BloodIosAbi.h). Free of UIKit so it can be compiled
// and tested directly against Foundation + CoreGraphics on macOS as well as iOS.
#pragma once

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include "BloodIosAbi.h"

NS_ASSUME_NONNULL_BEGIN

/// Non-premultiplied 8-bit sRGB color decoded from a SeamFrame record.
typedef struct BloodIosRgba8 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} BloodIosRgba8;

/// Decoded ScrollSlot (48 B wire record).
@interface BloodScrollSlot : NSObject
@property(nonatomic) uint64_t slotId;
@property(nonatomic) CGRect rect;
@property(nonatomic) float contentHeight;
@property(nonatomic) float offsetY;
@property(nonatomic) uint32_t offsetRevision;
@property(nonatomic) float topInset;
@property(nonatomic) float bottomInset;
@property(nonatomic) uint8_t flags;
@property(nonatomic) uint8_t keyboardDismiss;
@end

/// Decoded GlassSlot (56 B wire record).
@interface BloodGlassSlot : NSObject
@property(nonatomic) uint64_t slotId;
@property(nonatomic) BOOL hasGroup;
@property(nonatomic) uint32_t groupId;
@property(nonatomic) CGRect rect;
@property(nonatomic) BOOL hasClip;
@property(nonatomic) CGRect clipRect;
@property(nonatomic) float cornerRadius;
@property(nonatomic) BOOL hasTint;
@property(nonatomic) BloodIosRgba8 tint;
@property(nonatomic) uint8_t style;
@property(nonatomic) uint8_t appearance;
/// Public GlassSlot.Flag bits (wire-only presence bits stripped).
@property(nonatomic) uint8_t flags;
@end

/// Decoded MenuAnchor (56 B header + ui.Menu v1 wire bytes).
@interface BloodMenuAnchor : NSObject
@property(nonatomic) uint64_t anchorId;
/// Owning ScrollSlot id, or 0 when attached directly to the viewport.
@property(nonatomic) uint64_t scrollSlotId;
@property(nonatomic) CGRect rect;
@property(nonatomic) BOOL hasClip;
@property(nonatomic) CGRect clipRect;
/// Public MenuAnchor.Flag bits (wire-only presence bit stripped).
@property(nonatomic) uint8_t flags;
@property(nonatomic, copy) NSData *menuWire;
@end

/// Decoded EditorSync (92 B header + UTF-8 payloads).
/// Never log `text`: it may hold a secret field's value (`-description` omits it).
@interface BloodEditorSync : NSObject
@property(nonatomic) uint64_t editorId;
@property(nonatomic) uint64_t revision;
@property(nonatomic) CGRect rect;
@property(nonatomic) BOOL hasClip;
@property(nonatomic) CGRect clipRect;
@property(nonatomic) uint32_t selectionFromUtf16;
@property(nonatomic) uint32_t selectionToUtf16;
@property(nonatomic) uint32_t maxBytes;
@property(nonatomic) float fontPt;
@property(nonatomic) BloodIosRgba8 textColor;
@property(nonatomic) BloodIosRgba8 tintColor;
/// Public EditorSync.Flag bits (wire-only presence bits stripped).
@property(nonatomic) uint16_t flags;
@property(nonatomic) uint8_t keyboard;
@property(nonatomic) uint8_t returnKey;
@property(nonatomic, copy) NSString *text;
@property(nonatomic, copy) NSString *placeholder;
@property(nonatomic, copy, nullable) NSString *contentType;
@property(nonatomic, copy) NSString *accessoryLabel;
@end

/// Decoded SheetSpec (16 B wire record).
@interface BloodSheetSpec : NSObject
@property(nonatomic) uint64_t sheetId;
@property(nonatomic) BOOL hasCustomHeight;
@property(nonatomic) float customHeight;
@property(nonatomic) uint8_t detents;
@property(nonatomic) uint8_t selectedDetent;
/// Public SheetSpec.Flag bits (wire-only presence bit stripped).
@property(nonatomic) uint8_t flags;
- (BOOL)matchesPresentationOf:(nullable BloodSheetSpec *)other;
@end

/// Decoded AlertSlot (20 B header + UTF-8 strings).
@interface BloodAlertSlot : NSObject
/// Positive token (1..=INT32_MAX) echoed in UI_EV_ALERT.a.
@property(nonatomic) int32_t alertId;
/// Packed UI_ALERT_* flags from ui_host_abi.h.
@property(nonatomic) uint32_t flags;
@property(nonatomic, copy) NSString *title;
@property(nonatomic, copy) NSString *message;
@property(nonatomic, copy) NSString *confirm;
@property(nonatomic, copy, nullable) NSString *cancel;
@end

/// Decoded SeamFrame v1 snapshot.
@interface BloodSeamFrame : NSObject
/// Public SeamFrame.Flag bits (wire-only presence bits stripped).
@property(nonatomic) uint16_t flags;
@property(nonatomic) uint32_t seq;
@property(nonatomic) uint16_t navDepth;
@property(nonatomic, copy) NSArray<BloodScrollSlot *> *scrolls;
@property(nonatomic, copy) NSArray<BloodGlassSlot *> *glass;
@property(nonatomic, copy) NSArray<BloodMenuAnchor *> *menus;
@property(nonatomic, strong, nullable) BloodEditorSync *editor;
@property(nonatomic, strong, nullable) BloodSheetSpec *sheet;
@property(nonatomic, strong, nullable) BloodAlertSlot *alert;

/// Strictly decodes one complete SeamFrame v1 buffer using unaligned-safe byte
/// loads. Returns nil on NULL/truncated/trailing input, bad magic or version,
/// unknown flags or enum tags, non-zero reserved padding, invalid geometry,
/// invalid alert bounds/NUL bytes, or invalid UTF-8.
+ (nullable instancetype)decodeBytes:(nullable const uint8_t *)bytes length:(size_t)length;
@end

NS_ASSUME_NONNULL_END
