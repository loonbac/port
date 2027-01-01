// Native UIKit text-editor overlay for pkg/ui/ios: hardened secret-capable
// UITextField (BloodTextField) and BloodEditorOverlay hosting either a clipped
// inline UITextField/UITextView or a glass numeric accessory bar pinned above
// the keyboardLayoutGuide. Never logs field text.
#pragma once

#import <UIKit/UIKit.h>
#import "BloodChrome.h"

NS_ASSUME_NONNULL_BEGIN

/// UITextField subclass that hardens secret input using a public-selector
/// allowlist (paste/select/selectAll/delete only; blocks copy, cut, share,
/// lookup, and other actions without referencing private selectors), disables
/// the undo manager and predictive/writing-tools features, and masks
/// `accessibilityValue` to at most 12 bullets.
@interface BloodTextField : UITextField
@property(nonatomic) BOOL secretMode;
- (void)clearSecret;
@end

@class BloodEditorOverlay;

@protocol BloodEditorOverlayDelegate <NSObject>
/// Reports a text or selection change matching `EditorEdit` in `seams.blood`.
/// When `hasMarked` is NO, `markedFrom` and `markedTo` are both 0.
- (void)editorOverlay:(BloodEditorOverlay *)overlay
        didChangeText:(NSString *)text
                forId:(uint64_t)editorId
             revision:(uint64_t)revision
        selectionFrom:(uint32_t)selectionFrom
          selectionTo:(uint32_t)selectionTo
            hasMarked:(BOOL)hasMarked
           markedFrom:(uint32_t)markedFrom
             markedTo:(uint32_t)markedTo
             isSecret:(BOOL)isSecret;
/// Called when the user presses Return on a single-line field with no active
/// marked IME text (`returnKey` is `BLOOD_IOS_RETURN_KEY_*`). Resigns first
/// responder afterward if the same editor remains active. Multiline
/// `UITextView` inserts newlines instead.
- (void)editorOverlay:(BloodEditorOverlay *)overlay
          didSubmitId:(uint64_t)editorId
            returnKey:(uint8_t)returnKey;
/// Called after a user edit in a multiline `UITextView` when its fitted
/// content height changes by >= 0.5 pt.
- (void)editorOverlay:(BloodEditorOverlay *)overlay
      didChangeHeight:(CGFloat)height
                forId:(uint64_t)editorId;
/// Called when a numeric accessory bar button is tapped (`action` is
/// `BLOOD_IOS_EDITOR_ACTION_*`).
- (void)editorOverlay:(BloodEditorOverlay *)overlay
     didTriggerAction:(uint32_t)action
                forId:(uint64_t)editorId;
/// Reports readiness transitions matching `BLOOD_IOS_EV_EDITOR_READY`: the
/// active field id when visible, or 0 when an active inline editor becomes
/// clipped out.
- (void)editorOverlay:(BloodEditorOverlay *)overlay didBecomeReadyForId:(uint64_t)editorId;
- (void)editorOverlay:(BloodEditorOverlay *)overlay didDismissId:(uint64_t)editorId;
@end

/// Hosts either a clipped inline native UITextField/UITextView or a glass
/// numeric accessory bar pinned above `keyboardLayoutGuide`.
///
/// - Secret fields (`BLOOD_IOS_EDITOR_FLAG_SECRET`) always route through
///   `BloodTextField` (never `UITextView`), clear text before dismissing or
///   switching away, and dismiss on `suspendForBackground`.
/// - `selectionFromUtf16`/`selectionToUtf16` are clamped to the decoded text's
///   UTF-16 length before setting `selectedTextRange`.
/// - `maxBytes` is enforced in UTF-8 bytes (including `maxBytes == 0`, which
///   permits only the empty string); committed IME text exceeding `maxBytes` is
///   normalized and clamped to a valid UTF-8 prefix via `ui_utf8_clamp` before
///   emitting, and unmarked replacements containing unpaired surrogates are
///   rejected (active IME composition is validated on commit).
/// - `contentType` maps common names (`username`, `password`, `newPassword`,
///   `oneTimeCode`, `emailAddress`/`email`, `url`, `name`, `telephoneNumber`)
///   to UIKit `UITextContentType` constants and passes other non-empty strings
///   through as `UITextContentType`.
/// - `BLOOD_IOS_EDITOR_FLAG_OVERLAY` is consumed by the hosting view controller
///   for layer placement rather than by this view.
@interface BloodEditorOverlay : BloodPassthroughView

@property(nonatomic, weak, nullable) id<BloodEditorOverlayDelegate> delegate;
@property(nonatomic, strong, nullable) UIColor *accentForegroundColor;
@property(nonatomic, copy, nullable) NSString *signNegativeTitle;
@property(nonatomic, copy, nullable) NSString *signPositiveTitle;
@property(nonatomic, copy, nullable) NSString *signAccessibilityLabel;

@property(nonatomic, readonly) uint64_t activeEditorId;
@property(nonatomic, readonly) BOOL isActive;
@property(nonatomic, readonly) BOOL isFirstResponderActive;
@property(nonatomic, readonly) BOOL isSecret;
@property(nonatomic, readonly) BOOL isAccessoryBar;
@property(nonatomic, readonly) uint8_t activeKeyboard;
@property(nonatomic, readonly) CGFloat accessoryBarHeight;
@property(nonatomic, readonly, nullable) UIView *activeAccessibilityElement;
@property(nonatomic, copy, readonly) NSArray<id> *accessoryAccessibilityElements;

- (void)attachKeyboardLayoutGuide:(UILayoutGuide *)guide;
- (void)applyEditor:(nullable BloodEditorSync *)editor inLayoutPass:(BOOL)inLayoutPass;
- (void)refreshForEnvironmentChange;
- (void)suspendForBackground;
- (void)dismissActiveEditor;

@end

NS_ASSUME_NONNULL_END
