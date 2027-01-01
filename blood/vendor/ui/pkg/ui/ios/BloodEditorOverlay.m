#import "BloodEditorOverlay.h"
#import <QuartzCore/QuartzCore.h>
#include "../ui_ime.h"
#include <math.h>

#if defined(__IPHONE_26_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_26_0
#define BLOOD_IOS_HAS_GLASS_SDK 1
#else
#define BLOOD_IOS_HAS_GLASS_SDK 0
#endif

#if defined(__IPHONE_18_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_18_0
#define BLOOD_IOS_HAS_WRITING_TOOLS_SDK 1
#else
#define BLOOD_IOS_HAS_WRITING_TOOLS_SDK 0
#endif

static UIKeyboardType map_keyboard_type(uint8_t kb) {
    switch (kb) {
        case BLOOD_IOS_KEYBOARD_LINK:     return UIKeyboardTypeURL;
        case BLOOD_IOS_KEYBOARD_EMAIL:    return UIKeyboardTypeEmailAddress;
        case BLOOD_IOS_KEYBOARD_NUMBER:   return UIKeyboardTypeNumberPad;
        case BLOOD_IOS_KEYBOARD_DECIMAL:  return UIKeyboardTypeDecimalPad;
        case BLOOD_IOS_KEYBOARD_PHONE:    return UIKeyboardTypePhonePad;
        case BLOOD_IOS_KEYBOARD_PASSWORD:
        case BLOOD_IOS_KEYBOARD_PLAIN:    return UIKeyboardTypeASCIICapable;
        case BLOOD_IOS_KEYBOARD_SEARCH:
        case BLOOD_IOS_KEYBOARD_MESSAGE:
        case BLOOD_IOS_KEYBOARD_TEXT:
        default:                          return UIKeyboardTypeDefault;
    }
}

static UIReturnKeyType map_return_key(uint8_t ret) {
    switch (ret) {
        case BLOOD_IOS_RETURN_KEY_NEXT:    return UIReturnKeyNext;
        case BLOOD_IOS_RETURN_KEY_SEND:    return UIReturnKeySend;
        case BLOOD_IOS_RETURN_KEY_NEWLINE: return UIReturnKeyDefault;
        case BLOOD_IOS_RETURN_KEY_SEARCH:  return UIReturnKeySearch;
        case BLOOD_IOS_RETURN_KEY_GO:      return UIReturnKeyGo;
        case BLOOD_IOS_RETURN_KEY_DONE:
        default:                           return UIReturnKeyDone;
    }
}

static UITextAutocapitalizationType map_autocap(uint8_t kb, BOOL isSecret) {
    if (isSecret) return UITextAutocapitalizationTypeNone;
    if (kb == BLOOD_IOS_KEYBOARD_TEXT || kb == BLOOD_IOS_KEYBOARD_MESSAGE) {
        return UITextAutocapitalizationTypeSentences;
    }
    return UITextAutocapitalizationTypeNone;
}

static UITextContentType _Nullable map_content_type(NSString * _Nullable ct) {
    if (!ct || ct.length == 0) return nil;
    if ([ct isEqualToString:@"username"]) return UITextContentTypeUsername;
    if ([ct isEqualToString:@"password"]) return UITextContentTypePassword;
    if ([ct isEqualToString:@"newPassword"]) return UITextContentTypeNewPassword;
    if ([ct isEqualToString:@"oneTimeCode"]) return UITextContentTypeOneTimeCode;
    if ([ct isEqualToString:@"emailAddress"] || [ct isEqualToString:@"email"]) return UITextContentTypeEmailAddress;
    if ([ct isEqualToString:@"url"] || [ct isEqualToString:@"URL"]) return UITextContentTypeURL;
    if ([ct isEqualToString:@"name"]) return UITextContentTypeName;
    if ([ct isEqualToString:@"telephoneNumber"]) return UITextContentTypeTelephoneNumber;
    return (UITextContentType)ct;
}

static UIFont *map_font(float sizePt) {
    CGFloat sz = (isfinite(sizePt) && sizePt >= 8.0f && sizePt <= 96.0f) ? (CGFloat)sizePt : 17.0;
    return [UIFont systemFontOfSize:sz weight:UIFontWeightRegular];
}

static inline bool rgba_eq(BloodIosRgba8 a, BloodIosRgba8 b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static bool utf8_fits(NSString *s, uint32_t maxBytes) {
    if (s.length == 0u) return true;
    // lengthOfBytesUsingEncoding: returns 0 when s contains an unpaired surrogate.
    NSUInteger n = [s lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    return n > 0u && n <= (NSUInteger)maxBytes;
}

static NSString *truncate_utf8(NSString *s, uint32_t maxBytes) {
    if (maxBytes == 0u || s.length == 0u) return @"";
    NSData *data = [s dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:NO];
    if (!data) {
        data = [s dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
        if (!data) return @"";
    }
    size_t keep = ui_utf8_clamp((const uint8_t *)data.bytes, (size_t)data.length, (size_t)maxBytes);
    if (keep == 0u) return @"";
    return [[NSString alloc] initWithBytes:data.bytes length:keep encoding:NSUTF8StringEncoding] ?: @"";
}

static void read_text_input_ranges(id<UITextInput> input,
                                   NSUInteger textLen,
                                   uint32_t *selFrom,
                                   uint32_t *selTo,
                                   BOOL *hasMarked,
                                   uint32_t *markedFrom,
                                   uint32_t *markedTo) {
    UITextPosition *docStart = input.beginningOfDocument;
    UITextRange *sel = input.selectedTextRange;
    if (sel && docStart) {
        NSInteger s = [input offsetFromPosition:docStart toPosition:sel.start];
        NSInteger e = [input offsetFromPosition:docStart toPosition:sel.end];
        if (s < 0) s = 0;
        if (e < s) e = s;
        if ((NSUInteger)s > textLen) s = (NSInteger)textLen;
        if ((NSUInteger)e > textLen) e = (NSInteger)textLen;
        *selFrom = (uint32_t)s;
        *selTo = (uint32_t)e;
    } else {
        *selFrom = (uint32_t)textLen;
        *selTo = (uint32_t)textLen;
    }

    UITextRange *marked = input.markedTextRange;
    if (marked && docStart) {
        NSInteger ms = [input offsetFromPosition:docStart toPosition:marked.start];
        NSInteger me = [input offsetFromPosition:docStart toPosition:marked.end];
        if (ms >= 0 && me >= ms && (NSUInteger)me <= textLen) {
            *hasMarked = YES;
            *markedFrom = (uint32_t)ms;
            *markedTo = (uint32_t)me;
            return;
        }
    }
    *hasMarked = NO;
    *markedFrom = 0u;
    *markedTo = 0u;
}

static void set_text_input_selection(id<UITextInput> input,
                                     NSUInteger textLen,
                                     uint32_t fromU16,
                                     uint32_t toU16) {
    UITextPosition *docStart = input.beginningOfDocument;
    if (!docStart) return;
    NSUInteger s = MIN((NSUInteger)fromU16, textLen);
    NSUInteger e = MIN((NSUInteger)toU16, textLen);
    if (e < s) e = s;
    UITextPosition *ps = [input positionFromPosition:docStart offset:(NSInteger)s];
    UITextPosition *pe = [input positionFromPosition:docStart offset:(NSInteger)e];
    if (ps && pe) {
        input.selectedTextRange = [input textRangeFromPosition:ps toPosition:pe];
    }
}

#pragma mark - BloodTextField

@implementation BloodTextField

- (void)setSecretMode:(BOOL)secretMode {
    _secretMode = secretMode;
    self.secureTextEntry = secretMode;
    if (secretMode) {
        self.autocorrectionType = UITextAutocorrectionTypeNo;
        self.spellCheckingType = UITextSpellCheckingTypeNo;
        self.smartQuotesType = UITextSmartQuotesTypeNo;
        self.smartDashesType = UITextSmartDashesTypeNo;
        self.smartInsertDeleteType = UITextSmartInsertDeleteTypeNo;
        self.inlinePredictionType = UITextInlinePredictionTypeNo;
#if BLOOD_IOS_HAS_WRITING_TOOLS_SDK
        if (@available(iOS 18.0, *)) {
            self.writingToolsBehavior = UIWritingToolsBehaviorNone;
        }
#endif
    } else {
        self.smartInsertDeleteType = UITextSmartInsertDeleteTypeDefault;
        self.inlinePredictionType = UITextInlinePredictionTypeDefault;
#if BLOOD_IOS_HAS_WRITING_TOOLS_SDK
        if (@available(iOS 18.0, *)) {
            self.writingToolsBehavior = UIWritingToolsBehaviorDefault;
        }
#endif
    }
}

- (BOOL)canPerformAction:(SEL)action withSender:(nullable id)sender {
    if (_secretMode) {
        // Allowlist public non-exfiltrating actions only (no private selectors).
        BOOL allowed = (action == @selector(paste:) ||
                        action == @selector(select:) ||
                        action == @selector(selectAll:) ||
                        action == @selector(delete:));
        if (!allowed) return NO;
    }
    return [super canPerformAction:action withSender:sender];
}

- (nullable NSUndoManager *)undoManager {
    if (_secretMode) return nil;
    return [super undoManager];
}

- (nullable NSString *)accessibilityValue {
    if (_secretMode) {
        NSUInteger len = self.text.length;
        if (len == 0) return nil;
        NSUInteger bullets = MIN(len, (NSUInteger)12);
        return [@"" stringByPaddingToLength:bullets withString:@"\u2022" startingAtIndex:0];
    }
    return [super accessibilityValue];
}

- (void)clearSecret {
    self.text = @"";
}

@end

#pragma mark - BloodEditorOverlay

@interface BloodEditorOverlay () <UITextFieldDelegate, UITextViewDelegate>
@end

@implementation BloodEditorOverlay {
    // Inline editor.
    UIView *_clipView;
    BloodTextField *_textField;
    UITextView *_textView;

    // Numeric accessory bar.
    UIVisualEffectView *_numericBar;
    UIStackView *_numericStack;
    UIButton *_cancelBtn;
    UIButton *_signBtn;
    UIButton *_minusBtn;
    UIVisualEffectView *_numericPill;
    BloodTextField *_numericField;
    UILabel *_unitLabel;
    UIButton *_plusBtn;
    UIButton *_doneBtn;
    NSLayoutConstraint *_numericBottomConstraint;
    BloodIosRgba8 _lastTint;
    BOOL _lastNegative;
    BOOL _lastDark;

    // State.
    uint64_t _activeId;
    uint64_t _activeRev;
    uint64_t _readySentForId;
    uint32_t _maxBytes;
    uint8_t _activeKeyboard;
    uint8_t _activeReturnKey;
    BOOL _isSecret;
    BOOL _isAccessoryBar;
    BOOL _isMultiline;
    BOOL _isClippedOut;
    BOOL _applying;
    BOOL _pendingFocus;
    BOOL _hasPendingSelection;
    BOOL _pendingSelectAll;
    uint32_t _pendingSelFrom;
    uint32_t _pendingSelTo;
    BOOL _endingEditing;
    CGFloat _lastReportedHeight;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.backgroundColor = UIColor.clearColor;
    self.opaque = NO;
    _lastDark = YES;

    _clipView = [[BloodPassthroughView alloc] initWithFrame:CGRectZero];
    _clipView.backgroundColor = UIColor.clearColor;
    _clipView.clipsToBounds = YES;
    _clipView.hidden = YES;
    [self addSubview:_clipView];

    _textField = [[BloodTextField alloc] initWithFrame:CGRectZero];
    _textField.backgroundColor = UIColor.clearColor;
    _textField.borderStyle = UITextBorderStyleNone;
    _textField.delegate = self;
    _textField.hidden = YES;
    [_textField addTarget:self action:@selector(textFieldEditingChanged:) forControlEvents:UIControlEventEditingChanged];
    [_clipView addSubview:_textField];

    _textView = [[UITextView alloc] initWithFrame:CGRectZero];
    _textView.backgroundColor = UIColor.clearColor;
    _textView.textContainerInset = UIEdgeInsetsZero;
    _textView.textContainer.lineFragmentPadding = 0.0;
    _textView.delegate = self;
    _textView.hidden = YES;
    [_clipView addSubview:_textView];

    [self buildNumericBar];
    return self;
}

- (UIButton *)makeCircleButtonWithAccessibilityLabel:(NSString *)label action:(SEL)action {
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeSystem];
    btn.translatesAutoresizingMaskIntoConstraints = NO;
    btn.accessibilityLabel = label;
    [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    // Keep width just below required so hiding an arranged subview in UIStackView
    // (which installs a required 0-width constraint) does not conflict.
    NSLayoutConstraint *w = [btn.widthAnchor constraintEqualToConstant:44.0];
    w.priority = UILayoutPriorityRequired - 1.0f;
    [NSLayoutConstraint activateConstraints:@[
        w,
        [btn.heightAnchor constraintEqualToConstant:44.0],
    ]];
    return btn;
}

- (void)styleNumericBarChrome {
    BOOL reduceTransparency = UIAccessibilityIsReduceTransparencyEnabled();
    BOOL isDark = _lastDark;
    _numericBar.overrideUserInterfaceStyle = isDark ? UIUserInterfaceStyleDark : UIUserInterfaceStyleLight;
    BOOL useGlass = NO;
#if BLOOD_IOS_HAS_GLASS_SDK
    if (@available(iOS 26.0, *)) {
        useGlass = !reduceTransparency;
    }
    if (useGlass) {
        if (@available(iOS 26.0, *)) {
            UIGlassContainerEffect *container = [[UIGlassContainerEffect alloc] init];
            container.spacing = 8.0;
            _numericBar.effect = container;
            _numericBar.backgroundColor = UIColor.clearColor;
        }
    } else {
        _numericBar.effect = nil;
        _numericBar.backgroundColor = UIColor.clearColor;
    }
#else
    _numericBar.effect = nil;
    _numericBar.backgroundColor = UIColor.clearColor;
#endif

    UIColor *fg = isDark ? UIColor.whiteColor : UIColor.blackColor;
    UIColor *fallbackBg = isDark
        ? [UIColor colorWithRed:0.16 green:0.16 blue:0.19 alpha:1.0]
        : [UIColor colorWithWhite:0.90 alpha:1.0];
    UIImageSymbolConfiguration *symCfg =
        [UIImageSymbolConfiguration configurationWithPointSize:16.0 weight:UIImageSymbolWeightSemibold];

    UIButtonConfiguration *(^secondaryCfg)(UIImage * _Nullable, NSString * _Nullable) =
        ^UIButtonConfiguration *(UIImage * _Nullable img, NSString * _Nullable title) {
        UIButtonConfiguration *cfg = nil;
#if BLOOD_IOS_HAS_GLASS_SDK
        if (useGlass) {
            if (@available(iOS 26.0, *)) {
                cfg = [UIButtonConfiguration glassButtonConfiguration];
            }
        }
#endif
        if (!cfg) {
            cfg = [UIButtonConfiguration filledButtonConfiguration];
            cfg.baseBackgroundColor = fallbackBg;
        }
        cfg.baseForegroundColor = fg;
        cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
        cfg.image = img;
        cfg.preferredSymbolConfigurationForImage = symCfg;
        cfg.title = title;
        cfg.contentInsets = title ? NSDirectionalEdgeInsetsMake(0, 12, 0, 12) : NSDirectionalEdgeInsetsZero;
        return cfg;
    };

    _cancelBtn.configuration = secondaryCfg([UIImage systemImageNamed:@"xmark"], nil);
    _minusBtn.configuration = secondaryCfg([UIImage systemImageNamed:@"minus"], nil);
    _plusBtn.configuration = secondaryCfg([UIImage systemImageNamed:@"plus"], nil);

    NSString *negTitle = _signNegativeTitle.length > 0 ? _signNegativeTitle : @"\u2212";
    NSString *posTitle = _signPositiveTitle.length > 0 ? _signPositiveTitle : @"+";
    UIButtonConfiguration *signCfg = secondaryCfg(nil, _lastNegative ? negTitle : posTitle);
    _signBtn.configuration = signCfg;
    _signBtn.accessibilityLabel = _signAccessibilityLabel.length > 0 ? _signAccessibilityLabel : @"Toggle sign";

    UIColor *accent = (_lastTint.a > 0u) ? BloodColorFromRgba8(_lastTint) : UIColor.systemBlueColor;
    UIButtonConfiguration *doneCfg = nil;
#if BLOOD_IOS_HAS_GLASS_SDK
    if (useGlass) {
        if (@available(iOS 26.0, *)) {
            doneCfg = [UIButtonConfiguration prominentGlassButtonConfiguration];
        }
    }
#else
    (void)useGlass;
#endif
    if (!doneCfg) {
        doneCfg = [UIButtonConfiguration filledButtonConfiguration];
    }
    doneCfg.baseBackgroundColor = accent;
    doneCfg.baseForegroundColor = _accentForegroundColor ?: UIColor.whiteColor;
    doneCfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    doneCfg.image = [UIImage systemImageNamed:@"checkmark"];
    doneCfg.preferredSymbolConfigurationForImage = symCfg;
    doneCfg.contentInsets = NSDirectionalEdgeInsetsZero;
    _doneBtn.configuration = doneCfg;

    _numericField.textColor = fg;
    _unitLabel.textColor = isDark
        ? [UIColor colorWithWhite:0.68 alpha:1.0]
        : [UIColor colorWithWhite:0.35 alpha:1.0];

    uint8_t pillAlpha = reduceTransparency ? 255u : 64u;
    BloodIosRgba8 pillTint = isDark
        ? (BloodIosRgba8){ 0x18u, 0x18u, 0x1Cu, pillAlpha }
        : (BloodIosRgba8){ 0xF2u, 0xF2u, 0xF7u, pillAlpha };
    BloodApplyGlassEffect(_numericPill,
                          BLOOD_IOS_GLASS_STYLE_REGULAR,
                          isDark ? BLOOD_IOS_GLASS_APPEARANCE_DARK : BLOOD_IOS_GLASS_APPEARANCE_LIGHT,
                          YES,
                          pillTint,
                          23.0f,
                          YES,
                          YES);
}

- (void)buildNumericBar {
    _numericBar = [[UIVisualEffectView alloc] initWithEffect:nil];
    _numericBar.translatesAutoresizingMaskIntoConstraints = NO;
    _numericBar.hidden = YES;
    [self addSubview:_numericBar];

    _numericStack = [[UIStackView alloc] init];
    _numericStack.translatesAutoresizingMaskIntoConstraints = NO;
    _numericStack.axis = UILayoutConstraintAxisHorizontal;
    _numericStack.alignment = UIStackViewAlignmentCenter;
    _numericStack.distribution = UIStackViewDistributionFill;
    _numericStack.spacing = 8.0;
    [_numericBar.contentView addSubview:_numericStack];

    _cancelBtn = [self makeCircleButtonWithAccessibilityLabel:@"Cancel" action:@selector(tapCancel)];
    _signBtn = [UIButton buttonWithType:UIButtonTypeSystem];
    _signBtn.translatesAutoresizingMaskIntoConstraints = NO;
    _signBtn.accessibilityLabel = @"Toggle sign";
    [_signBtn addTarget:self action:@selector(tapToggleSign) forControlEvents:UIControlEventTouchUpInside];
    [_signBtn.heightAnchor constraintEqualToConstant:44.0].active = YES;
    [_signBtn setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [_signBtn setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];

    _minusBtn = [self makeCircleButtonWithAccessibilityLabel:@"Decrease" action:@selector(tapMinus)];
    _plusBtn = [self makeCircleButtonWithAccessibilityLabel:@"Increase" action:@selector(tapPlus)];
    _doneBtn = [self makeCircleButtonWithAccessibilityLabel:@"Done" action:@selector(tapDone)];

    _numericPill = [[UIVisualEffectView alloc] initWithEffect:nil];
    _numericPill.translatesAutoresizingMaskIntoConstraints = NO;
    _numericPill.contentView.clipsToBounds = NO;
    [_numericPill.heightAnchor constraintEqualToConstant:46.0].active = YES;
    [_numericPill setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];

    UIStackView *pillInner = [[UIStackView alloc] init];
    pillInner.translatesAutoresizingMaskIntoConstraints = NO;
    pillInner.axis = UILayoutConstraintAxisHorizontal;
    pillInner.alignment = UIStackViewAlignmentCenter;
    pillInner.spacing = 6.0;
    [_numericPill.contentView addSubview:pillInner];

    _numericField = [[BloodTextField alloc] initWithFrame:CGRectZero];
    _numericField.translatesAutoresizingMaskIntoConstraints = NO;
    _numericField.backgroundColor = UIColor.clearColor;
    _numericField.borderStyle = UITextBorderStyleNone;
    _numericField.clipsToBounds = NO;
    _numericField.textAlignment = NSTextAlignmentCenter;
    _numericField.font = [UIFont monospacedDigitSystemFontOfSize:20.0 weight:UIFontWeightSemibold];
    _numericField.autocorrectionType = UITextAutocorrectionTypeNo;
    _numericField.spellCheckingType = UITextSpellCheckingTypeNo;
    _numericField.delegate = self;
    [_numericField addTarget:self action:@selector(textFieldEditingChanged:) forControlEvents:UIControlEventEditingChanged];
    [_numericField setContentHuggingPriority:UILayoutPriorityDefaultHigh forAxis:UILayoutConstraintAxisHorizontal];

    _unitLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    _unitLabel.translatesAutoresizingMaskIntoConstraints = NO;
    _unitLabel.font = [UIFont systemFontOfSize:13.0 weight:UIFontWeightMedium];
    _unitLabel.isAccessibilityElement = NO;
    [_unitLabel setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [_unitLabel setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];

    [pillInner addArrangedSubview:_numericField];
    [pillInner addArrangedSubview:_unitLabel];

    [NSLayoutConstraint activateConstraints:@[
        [pillInner.centerXAnchor constraintEqualToAnchor:_numericPill.contentView.centerXAnchor],
        [pillInner.leadingAnchor constraintGreaterThanOrEqualToAnchor:_numericPill.contentView.leadingAnchor constant:14.0],
        [pillInner.trailingAnchor constraintLessThanOrEqualToAnchor:_numericPill.contentView.trailingAnchor constant:-14.0],
        [pillInner.topAnchor constraintEqualToAnchor:_numericPill.contentView.topAnchor],
        [pillInner.bottomAnchor constraintEqualToAnchor:_numericPill.contentView.bottomAnchor],
        [_numericField.heightAnchor constraintEqualToConstant:46.0],
        [_numericField.widthAnchor constraintGreaterThanOrEqualToConstant:44.0],
    ]];

    [_numericStack addArrangedSubview:_cancelBtn];
    [_numericStack addArrangedSubview:_signBtn];
    [_numericStack addArrangedSubview:_minusBtn];
    [_numericStack addArrangedSubview:_numericPill];
    [_numericStack addArrangedSubview:_plusBtn];
    [_numericStack addArrangedSubview:_doneBtn];

    _numericBottomConstraint = [_numericBar.bottomAnchor constraintEqualToAnchor:self.safeAreaLayoutGuide.bottomAnchor constant:-8.0];
    [NSLayoutConstraint activateConstraints:@[
        [_numericBar.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:12.0],
        [_numericBar.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-12.0],
        [_numericBar.heightAnchor constraintEqualToConstant:52.0],
        _numericBottomConstraint,
        [_numericStack.leadingAnchor constraintEqualToAnchor:_numericBar.contentView.leadingAnchor],
        [_numericStack.trailingAnchor constraintEqualToAnchor:_numericBar.contentView.trailingAnchor],
        [_numericStack.topAnchor constraintEqualToAnchor:_numericBar.contentView.topAnchor],
        [_numericStack.bottomAnchor constraintEqualToAnchor:_numericBar.contentView.bottomAnchor],
    ]];

    [self styleNumericBarChrome];
}

- (void)attachKeyboardLayoutGuide:(UILayoutGuide *)guide {
    _numericBottomConstraint.active = NO;
    _numericBottomConstraint = [_numericBar.bottomAnchor constraintEqualToAnchor:guide.topAnchor constant:-8.0];
    _numericBottomConstraint.active = YES;
}

- (void)refreshForEnvironmentChange {
    [self styleNumericBarChrome];
}

#pragma mark - Accessors

- (uint64_t)activeEditorId { return _activeId; }
- (BOOL)isActive { return _activeId != 0; }
- (BOOL)isSecret { return _isSecret; }
- (BOOL)isAccessoryBar { return _isAccessoryBar; }
- (uint8_t)activeKeyboard { return _activeKeyboard; }

- (CGFloat)accessoryBarHeight {
    return (_activeId != 0 && _isAccessoryBar && !_numericBar.hidden) ? 68.0 : 0.0;
}

- (nullable UIView *)activeResponderView {
    if (_activeId == 0) return nil;
    if (_isAccessoryBar) return _numericField;
    return _isMultiline ? _textView : _textField;
}

- (BOOL)isFirstResponderActive {
    UIView *v = [self activeResponderView];
    return v ? v.isFirstResponder : NO;
}

- (nullable UIView *)activeAccessibilityElement {
    return [self activeResponderView];
}

- (NSArray<id> *)accessoryAccessibilityElements {
    if (_activeId == 0 || !_isAccessoryBar || _numericBar.hidden) return @[];
    NSMutableArray<id> *items = [NSMutableArray arrayWithCapacity:6];
    [items addObject:_cancelBtn];
    if (!_signBtn.hidden) [items addObject:_signBtn];
    if (!_minusBtn.hidden) [items addObject:_minusBtn];
    [items addObject:_numericField];
    if (!_plusBtn.hidden) [items addObject:_plusBtn];
    [items addObject:_doneBtn];
    return items;
}

#pragma mark - Apply / Deactivate

- (void)deactivateInternal {
    if (_activeId == 0 && _clipView.hidden && _numericBar.hidden) return;
    _applying = YES;
    if (_isSecret) {
        [_textField clearSecret];
        [_numericField clearSecret];
        _textView.text = @"";
    }
    if (_textField.isFirstResponder) [_textField resignFirstResponder];
    if (_textView.isFirstResponder) [_textView resignFirstResponder];
    if (_numericField.isFirstResponder) [_numericField resignFirstResponder];
    _clipView.hidden = YES;
    _textField.hidden = YES;
    _textView.hidden = YES;
    _numericBar.hidden = YES;
    _textField.secretMode = NO;
    _numericField.secretMode = NO;
    _activeId = 0;
    _activeRev = 0;
    _readySentForId = 0;
    _maxBytes = 0;
    _activeKeyboard = 0;
    _activeReturnKey = 0;
    _isSecret = NO;
    _isAccessoryBar = NO;
    _isMultiline = NO;
    _isClippedOut = NO;
    _pendingFocus = NO;
    _hasPendingSelection = NO;
    _pendingSelectAll = NO;
    _pendingSelFrom = 0u;
    _pendingSelTo = 0u;
    _endingEditing = NO;
    _lastReportedHeight = 0.0;
    _applying = NO;
}

- (void)consumePendingSelectionOn:(nullable UIView *)resp {
    if (!_hasPendingSelection || !resp || !resp.isFirstResponder) return;
    BOOL selAll = _pendingSelectAll;
    uint32_t from = _pendingSelFrom;
    uint32_t to = _pendingSelTo;
    _hasPendingSelection = NO;
    _applying = YES;
    if ([resp isKindOfClass:UITextField.class]) {
        UITextField *tf = (UITextField *)resp;
        NSUInteger len = tf.text.length;
        set_text_input_selection(tf, len, selAll ? 0u : from, selAll ? (uint32_t)len : to);
    } else if ([resp isKindOfClass:UITextView.class]) {
        UITextView *tv = (UITextView *)resp;
        NSUInteger len = tv.text.length;
        set_text_input_selection(tv, len, selAll ? 0u : from, selAll ? (uint32_t)len : to);
    }
    _applying = NO;
}

- (void)suspendForBackground {
    if (_isSecret) {
        [self dismissActiveEditor];
    } else if (_activeId != 0) {
        _pendingFocus = NO;
        _applying = YES;
        [[self activeResponderView] resignFirstResponder];
        _applying = NO;
    }
}

- (void)dismissActiveEditor {
    uint64_t prev = _activeId;
    [self deactivateInternal];
    if (prev != 0) {
        [_delegate editorOverlay:self didDismissId:prev];
    }
}

- (void)applyEditor:(nullable BloodEditorSync *)editor inLayoutPass:(BOOL)inLayoutPass {
    if (!editor || editor.editorId == 0) {
        [self deactivateInternal];
        return;
    }

    BOOL isAccessory = (editor.flags & BLOOD_IOS_EDITOR_FLAG_ACCESSORY_BAR) != 0u;
    BOOL isSecret = (editor.flags & BLOOD_IOS_EDITOR_FLAG_SECRET) != 0u;
    // Secret fields always route through hardened BloodTextField (never UITextView).
    BOOL isMultiline = !isAccessory && !isSecret && ((editor.flags & BLOOD_IOS_EDITOR_FLAG_MULTILINE) != 0u);
    BOOL isDark = (editor.flags & BLOOD_IOS_EDITOR_FLAG_DARK) != 0u;
    BOOL autocorrect = !isSecret && ((editor.flags & BLOOD_IOS_EDITOR_FLAG_AUTOCORRECT) != 0u);
    BOOL clearBtn = (editor.flags & BLOOD_IOS_EDITOR_FLAG_CLEAR_BUTTON) != 0u;
    BOOL selectAll = (editor.flags & BLOOD_IOS_EDITOR_FLAG_SELECT_ALL) != 0u;
    BOOL idChanged = (editor.editorId != _activeId);
    BOOL revChanged = (editor.revision != _activeRev);
    BOOL secretChanged = (_activeId != 0 && isSecret != _isSecret);
    UIView *prevResponder = [self activeResponderView];
    UIView *targetResponder = isAccessory ? _numericField : (isMultiline ? (UIView *)_textView : (UIView *)_textField);
    BOOL responderChanged = (targetResponder != prevResponder);
    BOOL syncText = idChanged || revChanged || responderChanged || secretChanged;
    BOOL clippedOut = NO;

    _applying = YES;
    if (_isSecret && (idChanged || !isSecret || responderChanged)) {
        [_textField clearSecret];
        [_numericField clearSecret];
    }
    if (responderChanged && prevResponder && prevResponder.isFirstResponder) {
        [prevResponder resignFirstResponder];
    }

    UIKeyboardType kbType = map_keyboard_type(editor.keyboard);
    UIReturnKeyType retType = map_return_key(editor.returnKey);
    UITextContentType ct = map_content_type(editor.contentType);
    UITextAutocapitalizationType cap = map_autocap(editor.keyboard, isSecret);
    UIKeyboardAppearance appearance = isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceLight;
    UIColor *textColor = BloodColorFromRgba8(editor.textColor);
    UIColor *hintColor = [textColor colorWithAlphaComponent:0.45];
    UIColor *caretColor = (editor.tintColor.a > 0u) ? BloodColorFromRgba8(editor.tintColor) : UIColor.systemBlueColor;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];

    if (isAccessory) {
        _clipView.hidden = YES;
        _textField.hidden = YES;
        _textView.hidden = YES;
        _numericBar.hidden = NO;

        BOOL showStep = (editor.flags & BLOOD_IOS_EDITOR_FLAG_ACCESSORY_STEP) != 0u;
        BOOL showSign = (editor.flags & BLOOD_IOS_EDITOR_FLAG_ACCESSORY_SIGN) != 0u;
        BOOL isNeg = (editor.flags & BLOOD_IOS_EDITOR_FLAG_ACCESSORY_NEGATIVE) != 0u;
        _minusBtn.hidden = !showStep;
        _plusBtn.hidden = !showStep;
        _signBtn.hidden = !showSign;

        if (!rgba_eq(editor.tintColor, _lastTint) || isNeg != _lastNegative || isDark != _lastDark) {
            _lastTint = editor.tintColor;
            _lastNegative = isNeg;
            _lastDark = isDark;
            [self styleNumericBarChrome];
        }

        UIKeyboardType numKb = (kbType == UIKeyboardTypeNumberPad || kbType == UIKeyboardTypeDecimalPad)
            ? kbType
            : UIKeyboardTypeDecimalPad;
        BOOL numTraitsChanged = (_numericField.keyboardType != numKb) ||
                                (_numericField.keyboardAppearance != appearance) ||
                                (_numericField.secretMode != isSecret);
        _numericField.secretMode = isSecret;
        _numericField.keyboardType = numKb;
        _numericField.keyboardAppearance = appearance;
        _numericField.returnKeyType = UIReturnKeyDone;
        if (secretChanged && _numericField.isFirstResponder) {
            [_numericField resignFirstResponder];
        } else if (numTraitsChanged && _numericField.isFirstResponder) {
            [_numericField reloadInputViews];
        }
        _numericField.tintColor = caretColor;
        _numericField.accessibilityLabel = editor.placeholder.length > 0 ? editor.placeholder : @"Value";
        _numericField.accessibilityHint = editor.accessoryLabel.length > 0 ? editor.accessoryLabel : nil;
        if (editor.placeholder.length > 0) {
            UIColor *phColor = isDark ? [UIColor colorWithWhite:0.5 alpha:1.0] : [UIColor colorWithWhite:0.45 alpha:1.0];
            _numericField.attributedPlaceholder = [[NSAttributedString alloc]
                initWithString:editor.placeholder
                    attributes:@{NSForegroundColorAttributeName: phColor}];
        } else {
            _numericField.attributedPlaceholder = nil;
        }
        _unitLabel.text = editor.accessoryLabel;
        _unitLabel.hidden = (editor.accessoryLabel.length == 0);

        if (syncText) {
            _numericField.text = editor.text;
            NSUInteger len = _numericField.text.length;
            set_text_input_selection(_numericField, len,
                                     selectAll ? 0u : editor.selectionFromUtf16,
                                     selectAll ? (uint32_t)len : editor.selectionToUtf16);
        }
    } else {
        _numericBar.hidden = YES;
        CGRect rect = editor.rect;
        clippedOut = editor.hasClip && (editor.clipRect.size.width <= 0.0 ||
                                        editor.clipRect.size.height <= 0.0 ||
                                        CGRectIsEmpty(CGRectIntersection(rect, editor.clipRect)));
        CGRect clip = clippedOut ? CGRectZero : (editor.hasClip ? editor.clipRect : rect);
        _clipView.hidden = clippedOut;
        if (!CGRectEqualToRect(_clipView.frame, clip)) {
            _clipView.frame = clip;
        }
        CGRect localRect = CGRectOffset(rect, -clip.origin.x, -clip.origin.y);
        UIFont *font = map_font(editor.fontPt);

        if (isMultiline) {
            _textField.hidden = YES;
            _textView.hidden = NO;
            if (!CGRectEqualToRect(_textView.frame, localRect)) {
                _textView.frame = localRect;
            }
            _textView.font = font;
            _textView.textColor = textColor;
            _textView.tintColor = caretColor;
            BOOL tvTraitsChanged = (_textView.keyboardType != kbType) ||
                (_textView.returnKeyType != retType) ||
                (_textView.keyboardAppearance != appearance);
            _textView.keyboardAppearance = appearance;
            _textView.keyboardType = kbType;
            _textView.returnKeyType = retType;
            _textView.textContentType = ct;
            _textView.autocapitalizationType = cap;
            _textView.autocorrectionType = autocorrect ? UITextAutocorrectionTypeYes : UITextAutocorrectionTypeNo;
            _textView.spellCheckingType = autocorrect ? UITextSpellCheckingTypeYes : UITextSpellCheckingTypeNo;
            _textView.smartQuotesType = autocorrect ? UITextSmartQuotesTypeDefault : UITextSmartQuotesTypeNo;
            _textView.smartDashesType = autocorrect ? UITextSmartDashesTypeDefault : UITextSmartDashesTypeNo;
            _textView.secureTextEntry = NO;
            if (tvTraitsChanged && _textView.isFirstResponder) {
                [_textView reloadInputViews];
            }
            _textView.accessibilityLabel = editor.placeholder.length > 0 ? editor.placeholder : nil;

            if (syncText) {
                _textView.text = editor.text;
                NSUInteger len = _textView.text.length;
                set_text_input_selection(_textView, len,
                                         selectAll ? 0u : editor.selectionFromUtf16,
                                         selectAll ? (uint32_t)len : editor.selectionToUtf16);
                _lastReportedHeight = 0.0;
            }
        } else {
            _textView.hidden = YES;
            _textField.hidden = NO;
            if (!CGRectEqualToRect(_textField.frame, localRect)) {
                _textField.frame = localRect;
            }
            _textField.font = font;
            _textField.textColor = textColor;
            _textField.tintColor = caretColor;
            BOOL tfTraitsChanged = (_textField.keyboardType != kbType) ||
                (_textField.returnKeyType != retType) ||
                (_textField.keyboardAppearance != appearance) ||
                (_textField.secretMode != isSecret);
            _textField.keyboardAppearance = appearance;
            _textField.keyboardType = kbType;
            _textField.returnKeyType = retType;
            _textField.textContentType = ct;
            _textField.autocapitalizationType = cap;
            _textField.autocorrectionType = autocorrect ? UITextAutocorrectionTypeYes : UITextAutocorrectionTypeNo;
            _textField.spellCheckingType = autocorrect ? UITextSpellCheckingTypeYes : UITextSpellCheckingTypeNo;
            _textField.smartQuotesType = autocorrect ? UITextSmartQuotesTypeDefault : UITextSmartQuotesTypeNo;
            _textField.smartDashesType = autocorrect ? UITextSmartDashesTypeDefault : UITextSmartDashesTypeNo;
            _textField.secretMode = isSecret;
            if (secretChanged && _textField.isFirstResponder) {
                // Force a full responder cycle when flipping secureTextEntry so iOS
                // drops any non-secure or third-party keyboard session.
                [_textField resignFirstResponder];
            } else if (tfTraitsChanged && _textField.isFirstResponder) {
                [_textField reloadInputViews];
            }
            _textField.clearButtonMode = clearBtn ? UITextFieldViewModeWhileEditing : UITextFieldViewModeNever;
            _textField.accessibilityLabel = editor.placeholder.length > 0 ? editor.placeholder : nil;
            if (editor.placeholder.length > 0) {
                _textField.attributedPlaceholder = [[NSAttributedString alloc]
                    initWithString:editor.placeholder
                        attributes:@{NSForegroundColorAttributeName: hintColor}];
            } else {
                _textField.attributedPlaceholder = nil;
            }

            if (syncText) {
                _textField.text = editor.text;
                NSUInteger len = _textField.text.length;
                set_text_input_selection(_textField, len,
                                         selectAll ? 0u : editor.selectionFromUtf16,
                                         selectAll ? (uint32_t)len : editor.selectionToUtf16);
            }
        }
    }

    [CATransaction commit];

    _activeId = editor.editorId;
    _activeRev = editor.revision;
    _maxBytes = editor.maxBytes;
    _activeKeyboard = editor.keyboard;
    _activeReturnKey = editor.returnKey;
    _isSecret = isSecret;
    _isAccessoryBar = isAccessory;
    _isMultiline = isMultiline;
    _isClippedOut = clippedOut;
    _applying = NO;

    uint64_t expectedId = _activeId;
    if (syncText) {
        // UITextField drops selectedTextRange assigned while unfocused; store
        // the latest requested selection until focus actually succeeds.
        if (!targetResponder.isFirstResponder) {
            _hasPendingSelection = YES;
            _pendingSelectAll = selectAll;
            _pendingSelFrom = editor.selectionFromUtf16;
            _pendingSelTo = editor.selectionToUtf16;
        } else {
            _hasPendingSelection = NO;
        }
    }
    if (idChanged || secretChanged || responderChanged) {
        _pendingFocus = YES;
        _endingEditing = NO;
    } else if (targetResponder.isFirstResponder) {
        _pendingFocus = NO;
    }
    // Gate becomeFirstResponder on _pendingFocus && !_endingEditing so an
    // EV_INSETS frame arriving mid interactive keyboard dismiss cannot re-focus.
    BOOL needsFocus = (_pendingFocus && !_endingEditing && !targetResponder.isFirstResponder);
    uint64_t desiredReady = clippedOut ? 0u : expectedId;
    BOOL needsReady = (!_endingEditing && _readySentForId != desiredReady);

    if (needsFocus || needsReady) {
        if (inLayoutPass || !self.window) {
            __weak typeof(self) weakSelf = self;
            dispatch_async(dispatch_get_main_queue(), ^{
                __strong typeof(weakSelf) s = weakSelf;
                if (!s || s->_activeId != expectedId || !s.window || s->_endingEditing) return;
                UIView *resp = [s activeResponderView];
                if (resp && s->_pendingFocus && !resp.isFirstResponder) {
                    s->_applying = YES;
                    [resp becomeFirstResponder];
                    s->_applying = NO;
                    if (resp.isFirstResponder) {
                        s->_pendingFocus = NO;
                        [s consumePendingSelectionOn:resp];
                    }
                } else if (resp && resp.isFirstResponder) {
                    s->_pendingFocus = NO;
                    [s consumePendingSelectionOn:resp];
                }
                if (s->_activeId == expectedId) {
                    uint64_t readyNow = s->_isClippedOut ? 0u : expectedId;
                    if (s->_readySentForId != readyNow) {
                        s->_readySentForId = readyNow;
                        [s->_delegate editorOverlay:s didBecomeReadyForId:readyNow];
                    }
                }
            });
        } else {
            if (needsFocus) {
                _applying = YES;
                [targetResponder becomeFirstResponder];
                _applying = NO;
                if (targetResponder.isFirstResponder) {
                    _pendingFocus = NO;
                    [self consumePendingSelectionOn:targetResponder];
                }
            }
            if (_activeId == expectedId) {
                uint64_t readyNow = _isClippedOut ? 0u : expectedId;
                if (!_endingEditing && _readySentForId != readyNow) {
                    _readySentForId = readyNow;
                    [_delegate editorOverlay:self didBecomeReadyForId:readyNow];
                }
            }
        }
    }
}

#pragma mark - Numeric Bar Actions

- (void)tapCancel {
    if (_activeId) [_delegate editorOverlay:self didTriggerAction:BLOOD_IOS_EDITOR_ACTION_CANCEL forId:_activeId];
}

- (void)tapDone {
    if (_activeId) [_delegate editorOverlay:self didTriggerAction:BLOOD_IOS_EDITOR_ACTION_DONE forId:_activeId];
}

- (void)tapMinus {
    if (_activeId) [_delegate editorOverlay:self didTriggerAction:BLOOD_IOS_EDITOR_ACTION_STEP_MINUS forId:_activeId];
}

- (void)tapPlus {
    if (_activeId) [_delegate editorOverlay:self didTriggerAction:BLOOD_IOS_EDITOR_ACTION_STEP_PLUS forId:_activeId];
}

- (void)tapToggleSign {
    if (_activeId) [_delegate editorOverlay:self didTriggerAction:BLOOD_IOS_EDITOR_ACTION_TOGGLE_SIGN forId:_activeId];
}

#pragma mark - Change Emission & Validation

- (void)emitChangeForText:(NSString *)text input:(id<UITextInput>)input {
    if (_applying || _activeId == 0) return;
    NSString *safe = text ?: @"";
    if (input.markedTextRange == nil && !utf8_fits(safe, _maxBytes)) {
        safe = truncate_utf8(safe, _maxBytes);
        _applying = YES;
        if ([input isKindOfClass:UITextField.class]) {
            ((UITextField *)input).text = safe;
        } else if ([input isKindOfClass:UITextView.class]) {
            ((UITextView *)input).text = safe;
        }
        set_text_input_selection(input, safe.length, (uint32_t)safe.length, (uint32_t)safe.length);
        _applying = NO;
    }
    uint32_t sf = 0u, st = 0u, mf = 0u, mt = 0u;
    BOOL hasMarked = NO;
    read_text_input_ranges(input, safe.length, &sf, &st, &hasMarked, &mf, &mt);
    [_delegate editorOverlay:self
              didChangeText:safe
                      forId:_activeId
                   revision:_activeRev
              selectionFrom:sf
                selectionTo:st
                  hasMarked:hasMarked
                 markedFrom:mf
                   markedTo:mt
                   isSecret:_isSecret];
}

- (void)textFieldEditingChanged:(UITextField *)sender {
    if (sender != [self activeResponderView]) return;
    [self emitChangeForText:sender.text ?: @"" input:sender];
}

- (void)textFieldDidChangeSelection:(UITextField *)textField {
    if (_applying || textField != [self activeResponderView]) return;
    // The numeric accessory bar only reports text edits; selection-only moves
    // must not mark an untouched numeric entry as user-typed.
    if (textField == _numericField) return;
    [self emitChangeForText:textField.text ?: @"" input:textField];
}

- (BOOL)textField:(UITextField *)textField
    shouldChangeCharactersInRange:(NSRange)range
                replacementString:(NSString *)string {
    if (_applying || textField.markedTextRange != nil) return YES;

    NSString *current = textField.text ?: @"";
    if (range.location > current.length || range.length > current.length - range.location) return NO;

    NSCharacterSet *newlines = NSCharacterSet.newlineCharacterSet;
    if ([string rangeOfCharacterFromSet:newlines].location != NSNotFound) {
        NSString *stripped = [[string componentsSeparatedByCharactersInSet:newlines] componentsJoinedByString:@""];
        if (stripped.length == 0 && range.length == 0) return NO;
        NSString *candidate = [current stringByReplacingCharactersInRange:range withString:stripped];
        if (!utf8_fits(candidate, _maxBytes)) return NO;
        _applying = YES;
        textField.text = candidate;
        uint32_t caret = (uint32_t)(range.location + stripped.length);
        set_text_input_selection(textField, candidate.length, caret, caret);
        _applying = NO;
        [self emitChangeForText:candidate input:textField];
        return NO;
    }

    NSString *candidate = [current stringByReplacingCharactersInRange:range withString:string];
    return utf8_fits(candidate, _maxBytes);
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    if (_activeId == 0 || textField != [self activeResponderView]) return YES;
    if (textField.markedTextRange != nil) return NO;
    uint64_t eid = _activeId;
    uint8_t rk = _activeReturnKey;
    [_delegate editorOverlay:self didSubmitId:eid returnKey:rk];
    if (_activeId == eid && textField.isFirstResponder) {
        [textField resignFirstResponder];
    }
    return NO;
}

- (BOOL)textFieldShouldEndEditing:(UITextField *)textField {
    if (!_applying && _activeId != 0 && textField == [self activeResponderView]) {
        _endingEditing = YES;
        _pendingFocus = NO;
    }
    return YES;
}

- (void)textFieldDidEndEditing:(UITextField *)textField {
    if (_applying || _activeId == 0 || textField != [self activeResponderView]) return;
    uint64_t eid = _activeId;
    // Deactivate (and clearSecret under _applying = YES) before notifying so
    // clearing never fires a blank edit that wipes a secret draft before save.
    [self deactivateInternal];
    [_delegate editorOverlay:self didDismissId:eid];
}

- (void)textViewDidChange:(UITextView *)textView {
    if (_applying || textView != [self activeResponderView]) return;
    uint64_t eid = _activeId;
    [self emitChangeForText:textView.text ?: @"" input:textView];
    if (_activeId != eid || textView != [self activeResponderView]) return;
    CGFloat w = textView.bounds.size.width;
    if (w > 1.0) {
        CGFloat h = ceil([textView sizeThatFits:CGSizeMake(w, CGFLOAT_MAX)].height);
        if (fabs(h - _lastReportedHeight) >= 0.5) {
            _lastReportedHeight = h;
            [_delegate editorOverlay:self didChangeHeight:h forId:eid];
        }
    }
}

- (void)textViewDidChangeSelection:(UITextView *)textView {
    if (_applying || textView != [self activeResponderView]) return;
    [self emitChangeForText:textView.text ?: @"" input:textView];
}

- (BOOL)textView:(UITextView *)textView shouldChangeTextInRange:(NSRange)range replacementText:(NSString *)text {
    if (_applying || textView.markedTextRange != nil) return YES;
    NSString *current = textView.text ?: @"";
    if (range.location > current.length || range.length > current.length - range.location) return NO;
    NSString *candidate = [current stringByReplacingCharactersInRange:range withString:text];
    return utf8_fits(candidate, _maxBytes);
}

- (BOOL)textViewShouldEndEditing:(UITextView *)textView {
    if (!_applying && _activeId != 0 && textView == [self activeResponderView]) {
        _endingEditing = YES;
        _pendingFocus = NO;
    }
    return YES;
}

- (void)textViewDidEndEditing:(UITextView *)textView {
    if (_applying || _activeId == 0 || textView != [self activeResponderView]) return;
    uint64_t eid = _activeId;
    [self deactivateInternal];
    [_delegate editorOverlay:self didDismissId:eid];
}

@end
