#import "BloodChrome.h"
#import "BloodWireReader.h"
#import <QuartzCore/QuartzCore.h>
#include "../ui_host_abi.h"
#include <math.h>

#if defined(__IPHONE_26_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_26_0
#define BLOOD_IOS_HAS_GLASS_SDK 1
#else
#define BLOOD_IOS_HAS_GLASS_SDK 0
#endif

UISheetPresentationControllerDetentIdentifier const BloodSheetCustomDetentIdentifier = @"blood.sheet.custom";

#pragma mark - Shared Helpers

@implementation BloodPassthroughView
- (nullable UIView *)hitTest:(CGPoint)point withEvent:(nullable UIEvent *)event {
    UIView *hit = [super hitTest:point withEvent:event];
    return (hit == self) ? nil : hit;
}
@end

UIColor *BloodColorFromRgba8(BloodIosRgba8 c) {
    return [UIColor colorWithRed:(CGFloat)c.r / 255.0
                           green:(CGFloat)c.g / 255.0
                            blue:(CGFloat)c.b / 255.0
                           alpha:(CGFloat)c.a / 255.0];
}

static inline bool rgba_equal(BloodIosRgba8 a, BloodIosRgba8 b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static void sync_subview_order(UIView *parent, NSArray<UIView *> *desired) {
    NSArray<UIView *> *current = parent.subviews;
    if (current.count == desired.count) {
        BOOL same = YES;
        for (NSUInteger i = 0; i < desired.count; i++) {
            if (current[i] != desired[i]) {
                same = NO;
                break;
            }
        }
        if (same) return;
    }
    for (UIView *v in desired) {
        [parent bringSubviewToFront:v];
    }
}

static NSArray *dedup_keep_last(NSArray *items) {
    if (items.count <= 1u) return items;
    NSHashTable *seen = [NSHashTable hashTableWithOptions:NSPointerFunctionsObjectPointerPersonality | NSPointerFunctionsStrongMemory];
    NSMutableArray *rev = [NSMutableArray arrayWithCapacity:items.count];
    for (id obj in [items reverseObjectEnumerator]) {
        if (![seen containsObject:obj]) {
            [seen addObject:obj];
            [rev addObject:obj];
        }
    }
    return [[rev reverseObjectEnumerator] allObjects];
}

static CGRect visible_rect_for_clip(CGRect rect, BOOL hasClip, CGRect clipRect) {
    if (rect.size.width <= 0.0 || rect.size.height <= 0.0) return CGRectNull;
    if (!hasClip) return rect;
    if (clipRect.size.width <= 0.0 || clipRect.size.height <= 0.0) return CGRectNull;
    CGRect inter = CGRectIntersection(rect, clipRect);
    if (CGRectIsNull(inter) || inter.size.width <= 0.0 || inter.size.height <= 0.0) return CGRectNull;
    return inter;
}

static BOOL point_is_blocked(CGPoint point, NSArray<NSValue *> *blockingRects) {
    for (NSValue *bv in blockingRects) {
        if (CGRectContainsPoint(bv.CGRectValue, point)) return YES;
    }
    return NO;
}

static UIView *ensure_clip_view(NSMutableDictionary<NSNumber *, UIView *> *map,
                                NSNumber *key,
                                UIView *parent,
                                CGRect clipRect) {
    UIView *cv = map[key];
    if (!cv) {
        cv = [[UIView alloc] initWithFrame:CGRectZero];
        cv.backgroundColor = UIColor.clearColor;
        cv.clipsToBounds = YES;
        cv.userInteractionEnabled = NO;
        map[key] = cv;
        [parent addSubview:cv];
    }
    if (!CGRectEqualToRect(cv.frame, clipRect)) {
        cv.frame = clipRect;
    }
    return cv;
}

void BloodApplyGlassEffect(UIVisualEffectView *view,
                           uint8_t style,
                           uint8_t appearance,
                           BOOL hasTint,
                           BloodIosRgba8 tint,
                           float cornerRadius,
                           BOOL capsule,
                           BOOL interactive) {
    BOOL isLight = (appearance == BLOOD_IOS_GLASS_APPEARANCE_LIGHT);
    view.overrideUserInterfaceStyle = isLight ? UIUserInterfaceStyleLight : UIUserInterfaceStyleDark;
    BOOL reduceTransparency = UIAccessibilityIsReduceTransparencyEnabled();
    BOOL useTint = hasTint && tint.a > 0u;
    CGFloat tintAlpha = useTint ? (CGFloat)tint.a / 255.0 : 0.0;
    CGFloat radius = isfinite(cornerRadius) ? (CGFloat)fmaxf(cornerRadius, 0.0f) : 0.0;

#if BLOOD_IOS_HAS_GLASS_SDK
    if (@available(iOS 26.0, *)) {
        UICornerConfiguration *corners = capsule
            ? [UICornerConfiguration capsuleConfiguration]
            : [UICornerConfiguration configurationWithRadius:[UICornerRadius fixedRadius:radius]];
        if (!reduceTransparency) {
            UIGlassEffectStyle gStyle = (style == BLOOD_IOS_GLASS_STYLE_CLEAR)
                ? UIGlassEffectStyleClear
                : UIGlassEffectStyleRegular;
            UIGlassEffect *glass = [UIGlassEffect effectWithStyle:gStyle];
            glass.interactive = interactive;
            glass.tintColor = useTint ? BloodColorFromRgba8(tint) : nil;
            view.backgroundColor = UIColor.clearColor;
            view.contentView.backgroundColor = UIColor.clearColor;
            view.clipsToBounds = NO;
            view.layer.cornerRadius = 0.0;
            view.effect = glass;
            view.cornerConfiguration = corners;
            return;
        }
        // Keep cornerConfiguration in sync when Reduce Transparency turns on.
        view.cornerConfiguration = corners;
    }
#else
    (void)style;
    (void)interactive;
#endif

    // Fallback for Reduce Transparency, iOS < 26, or SDKs older than iOS 26.
    CGFloat effRadius = capsule ? MIN(view.bounds.size.width, view.bounds.size.height) * 0.5 : radius;
    view.layer.cornerRadius = effRadius;
    view.layer.cornerCurve = kCACornerCurveContinuous;
    view.clipsToBounds = YES;
    if (reduceTransparency) {
        view.effect = nil;
        if (tintAlpha > 0.5) {
            BloodIosRgba8 opaque = { tint.r, tint.g, tint.b, 255u };
            view.backgroundColor = BloodColorFromRgba8(opaque);
        } else {
            view.backgroundColor = isLight
                ? [UIColor colorWithWhite:0.93 alpha:1.0]
                : [UIColor colorWithRed:0.11 green:0.11 blue:0.13 alpha:1.0];
        }
        view.contentView.backgroundColor = (useTint && tintAlpha <= 0.5)
            ? BloodColorFromRgba8(tint)
            : UIColor.clearColor;
    } else {
        UIBlurEffectStyle bStyle = isLight
            ? UIBlurEffectStyleSystemThickMaterialLight
            : UIBlurEffectStyleSystemThickMaterialDark;
        view.effect = [UIBlurEffect effectWithStyle:bStyle];
        view.backgroundColor = UIColor.clearColor;
        view.contentView.backgroundColor = useTint ? BloodColorFromRgba8(tint) : UIColor.clearColor;
    }
}

#pragma mark - ui.Menu v1 Wire Decoder

@interface BloodMenuBuilderFrame : NSObject
@property(nonatomic, copy) NSString *title;
@property(nonatomic, strong) NSMutableArray<NSMutableArray<UIMenuElement *> *> *sections;
- (instancetype)initWithTitle:(NSString *)title;
- (UIMenu *)buildMenu;
@end

@implementation BloodMenuBuilderFrame
- (instancetype)initWithTitle:(NSString *)title {
    if (!(self = [super init])) return nil;
    _title = [title copy] ?: @"";
    _sections = [NSMutableArray arrayWithObject:[NSMutableArray array]];
    return self;
}

- (UIMenu *)buildMenu {
    NSMutableArray<NSArray<UIMenuElement *> *> *nonEmpty = [NSMutableArray array];
    for (NSMutableArray<UIMenuElement *> *sec in _sections) {
        if (sec.count > 0) [nonEmpty addObject:sec];
    }
    if (nonEmpty.count == 0) {
        return [UIMenu menuWithTitle:_title children:@[]];
    }
    if (nonEmpty.count == 1) {
        return [UIMenu menuWithTitle:_title children:nonEmpty[0]];
    }
    NSMutableArray<UIMenuElement *> *children = [NSMutableArray arrayWithCapacity:nonEmpty.count];
    for (NSArray<UIMenuElement *> *sec in nonEmpty) {
        [children addObject:[UIMenu menuWithTitle:@""
                                            image:nil
                                       identifier:nil
                                          options:UIMenuOptionsDisplayInline
                                         children:sec]];
    }
    return [UIMenu menuWithTitle:_title children:children];
}
@end

static const uint8_t kMenuItemFlagsMask =
    BLOOD_IOS_MENU_ITEM_ENABLED |
    BLOOD_IOS_MENU_ITEM_CHECKED |
    BLOOD_IOS_MENU_ITEM_HAS_KEY;

UIMenu * _Nullable BloodDecodeMenuWire(NSData * _Nullable wire,
                                       NSString * _Nullable title,
                                       void (^ _Nullable onPick)(uint32_t itemId)) {
    if (!wire || wire.length == 0u || wire.length > BLOOD_IOS_MAX_MENU_WIRE_BYTES) return nil;
    const uint8_t *bytes = (const uint8_t *)wire.bytes;
    if (!bytes) return nil;
    BloodWireReader r = { .data = bytes, .len = (size_t)wire.length, .pos = 0u };

    uint8_t ver = 0;
    if (!wr_u8(&r, &ver) || ver != BLOOD_IOS_MENU_WIRE_VERSION) return nil;

    NSString *rootTitle = title ?: @"";
    NSMutableArray<BloodMenuBuilderFrame *> *stack =
        [NSMutableArray arrayWithObject:[[BloodMenuBuilderFrame alloc] initWithTitle:rootTitle]];
    size_t nodeCount = 0u;
    uint32_t depth = 0u;

    while (r.pos < r.len) {
        if (nodeCount >= BLOOD_IOS_MAX_MENU_NODES) return nil;
        uint8_t tag = 0;
        if (!wr_u8(&r, &tag)) return nil;
        if (tag == BLOOD_IOS_MENU_TAG_ITEM) {
            uint8_t flags = 0;
            uint32_t itemId = 0;
            uint16_t labelLen = 0;
            if (!wr_u8(&r, &flags) || !wr_u32(&r, &itemId) || !wr_u16(&r, &labelLen)) return nil;
            if ((flags & (uint8_t)~kMenuItemFlagsMask) != 0u || itemId == 0u) return nil;
            if (labelLen > BLOOD_IOS_MAX_MENU_LABEL_BYTES) return nil;
            NSString *label = wr_utf8(&r, labelLen, false);
            if (!label) return nil;
            if (flags & BLOOD_IOS_MENU_ITEM_HAS_KEY) {
                // Skip [key_code: u32 LE][mods: u16 LE]; policy is owned by pkg/ui/menu.blood.
                if (!wr_has(&r, 6u)) return nil;
                r.pos += 6u;
            }
            UIAction *action = [UIAction actionWithTitle:label
                                                   image:nil
                                              identifier:nil
                                                 handler:^(__kindof UIAction * _Nonnull act) {
                (void)act;
                if (onPick) onPick(itemId);
            }];
            action.attributes = (flags & BLOOD_IOS_MENU_ITEM_ENABLED) ? 0 : UIMenuElementAttributesDisabled;
            action.state = (flags & BLOOD_IOS_MENU_ITEM_CHECKED) ? UIMenuElementStateOn : UIMenuElementStateOff;
            [stack.lastObject.sections.lastObject addObject:action];
        } else if (tag == BLOOD_IOS_MENU_TAG_LINE) {
            BloodMenuBuilderFrame *top = stack.lastObject;
            if (top.sections.lastObject.count > 0) {
                [top.sections addObject:[NSMutableArray array]];
            }
        } else if (tag == BLOOD_IOS_MENU_TAG_SUBMENU_START) {
            if (depth >= BLOOD_IOS_MAX_MENU_DEPTH) return nil;
            uint16_t labelLen = 0;
            if (!wr_u16(&r, &labelLen) || labelLen > BLOOD_IOS_MAX_MENU_LABEL_BYTES) return nil;
            NSString *label = wr_utf8(&r, labelLen, false);
            if (!label) return nil;
            depth += 1u;
            [stack addObject:[[BloodMenuBuilderFrame alloc] initWithTitle:label]];
        } else if (tag == BLOOD_IOS_MENU_TAG_SUBMENU_END) {
            if (depth == 0u) return nil;
            depth -= 1u;
            BloodMenuBuilderFrame *sub = stack.lastObject;
            [stack removeLastObject];
            [stack.lastObject.sections.lastObject addObject:[sub buildMenu]];
        } else {
            return nil;
        }
        nodeCount += 1u;
    }

    if (depth != 0u) return nil;
    return [stack.firstObject buildMenu];
}

#pragma mark - BloodGlassLayer

@interface BloodGlassAppliedStyle : NSObject
@property(nonatomic) uint8_t style;
@property(nonatomic) uint8_t appearance;
@property(nonatomic) BOOL hasTint;
@property(nonatomic) BloodIosRgba8 tint;
@property(nonatomic) float cornerRadius;
@property(nonatomic) uint8_t styleFlags;
@property(nonatomic) CGSize size;
@end

@implementation BloodGlassAppliedStyle
+ (instancetype)fromSlot:(BloodGlassSlot *)slot styleMask:(uint8_t)mask {
    BloodGlassAppliedStyle *s = [[BloodGlassAppliedStyle alloc] init];
    s.style = slot.style;
    s.appearance = slot.appearance;
    s.hasTint = slot.hasTint;
    s.tint = slot.tint;
    s.cornerRadius = slot.cornerRadius;
    s.styleFlags = (uint8_t)(slot.flags & mask);
    s.size = slot.rect.size;
    return s;
}
@end

@implementation BloodGlassLayer {
    NSMutableDictionary<NSNumber *, UIVisualEffectView *> *_slotViews;
    NSMutableDictionary<NSNumber *, UIView *> *_clipViews;
    NSMutableDictionary<NSNumber *, BloodGlassAppliedStyle *> *_appliedStyles;
    NSMutableDictionary<NSNumber *, UIView *> *_groupViews;
    NSMutableDictionary<NSNumber *, UIView *> *_groupClipViews;
    NSArray<BloodGlassSlot *> *_lastSlots;
    NSArray<NSValue *> *_blockingRects;
    BOOL _lastReduceTransparency;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.backgroundColor = UIColor.clearColor;
    self.opaque = NO;
    self.userInteractionEnabled = NO;
    self.accessibilityElementsHidden = YES;
    _slotViews = [[NSMutableDictionary alloc] init];
    _clipViews = [[NSMutableDictionary alloc] init];
    _appliedStyles = [[NSMutableDictionary alloc] init];
    _groupViews = [[NSMutableDictionary alloc] init];
    _groupClipViews = [[NSMutableDictionary alloc] init];
    _lastSlots = @[];
    _blockingRects = @[];
    return self;
}

- (NSArray<NSValue *> *)blockingRects {
    return _blockingRects;
}

- (NSUInteger)slotCount {
    return _slotViews.count;
}

- (UIView *)ensureGroupViewForKey:(NSNumber *)key useGlassContainer:(BOOL)useGlassContainer {
    UIView *existing = _groupViews[key];
    BOOL isEffectView = [existing isKindOfClass:UIVisualEffectView.class];
    if (existing && isEffectView == useGlassContainer) {
        return existing;
    }
    [existing removeFromSuperview];
    UIView *created = nil;
#if BLOOD_IOS_HAS_GLASS_SDK
    if (useGlassContainer) {
        if (@available(iOS 26.0, *)) {
            UIGlassContainerEffect *container = [[UIGlassContainerEffect alloc] init];
            container.spacing = 10.0;
            UIVisualEffectView *ev = [[UIVisualEffectView alloc] initWithEffect:container];
            ev.backgroundColor = UIColor.clearColor;
            ev.clipsToBounds = NO;
            ev.contentView.clipsToBounds = NO;
            ev.userInteractionEnabled = NO;
            created = ev;
        }
    }
#else
    (void)useGlassContainer;
#endif
    if (!created) {
        created = [[UIView alloc] initWithFrame:CGRectZero];
        created.backgroundColor = UIColor.clearColor;
        created.clipsToBounds = NO;
        created.userInteractionEnabled = NO;
    }
    _groupViews[key] = created;
    return created;
}

- (void)applySlots:(NSArray<BloodGlassSlot *> *)slots {
    _lastSlots = [slots copy] ?: @[];
    BOOL reduceTransparency = UIAccessibilityIsReduceTransparencyEnabled();
    BOOL rtChanged = (reduceTransparency != _lastReduceTransparency);
    _lastReduceTransparency = reduceTransparency;
    BOOL useGlassContainer = NO;
#if BLOOD_IOS_HAS_GLASS_SDK
    if (@available(iOS 26.0, *)) {
        useGlassContainer = !reduceTransparency;
    }
#endif

    // Single pass: collect visible slots, blocking rects, and contiguous (groupId, clip) runs.
    // Splitting on intervening slots or differing clips preserves exact z-order and clipping.
    NSMutableArray<BloodGlassSlot *> *visibleSlots = [NSMutableArray arrayWithCapacity:_lastSlots.count];
    NSMutableArray<id> *slotRunKeys = [NSMutableArray arrayWithCapacity:_lastSlots.count];
    NSMutableArray<NSValue *> *blocking = [NSMutableArray array];
    NSMutableDictionary<NSNumber *, NSNumber *> *groupRunCounts = [NSMutableDictionary dictionary];
    NSMutableDictionary<NSNumber *, NSValue *> *groupUnions = [NSMutableDictionary dictionary];
    NSMutableDictionary<NSNumber *, NSValue *> *groupClips = [NSMutableDictionary dictionary];
    BOOL prevGrouped = NO;
    uint32_t prevGroupId = 0u;
    BOOL prevHasClip = NO;
    CGRect prevClip = CGRectZero;
    NSNumber *curRunKey = nil;

    for (BloodGlassSlot *slot in _lastSlots) {
        CGRect vis = visible_rect_for_clip(slot.rect, slot.hasClip, slot.clipRect);
        if (CGRectIsNull(vis)) continue;
        [visibleSlots addObject:slot];
        if (slot.flags & BLOOD_IOS_GLASS_FLAG_BLOCKS_SCROLL) {
            [blocking addObject:[NSValue valueWithCGRect:vis]];
        }
        if (!slot.hasGroup) {
            prevGrouped = NO;
            curRunKey = nil;
            [slotRunKeys addObject:NSNull.null];
            continue;
        }
        BOOL sameRun = prevGrouped && slot.groupId == prevGroupId &&
                       slot.hasClip == prevHasClip &&
                       (!slot.hasClip || CGRectEqualToRect(slot.clipRect, prevClip));
        if (!sameRun) {
            NSNumber *gid = @(slot.groupId);
            uint32_t runIdx = groupRunCounts[gid].unsignedIntValue;
            groupRunCounts[gid] = @(runIdx + 1u);
            curRunKey = @(((uint64_t)slot.groupId << 32u) | (uint64_t)runIdx);
            prevGrouped = YES;
            prevGroupId = slot.groupId;
            prevHasClip = slot.hasClip;
            prevClip = slot.hasClip ? slot.clipRect : CGRectZero;
        }
        [slotRunKeys addObject:curRunKey];
        if (slot.hasClip && !CGRectContainsRect(slot.clipRect, slot.rect)) {
            groupClips[curRunKey] = [NSValue valueWithCGRect:slot.clipRect];
        }
        NSValue *prev = groupUnions[curRunKey];
        CGRect u = prev ? CGRectUnion(prev.CGRectValue, slot.rect) : slot.rect;
        groupUnions[curRunKey] = [NSValue valueWithCGRect:u];
    }
    _blockingRects = [blocking copy];

    [CATransaction begin];
    [CATransaction setDisableActions:YES];

    NSMutableSet<NSNumber *> *liveGroups = [NSMutableSet setWithArray:groupUnions.allKeys];
    NSMutableSet<NSNumber *> *liveGroupClips = [NSMutableSet set];
    NSMutableDictionary<NSNumber *, UIView *> *groupTopViews = [NSMutableDictionary dictionary];
    for (NSNumber *gKey in [groupUnions.allKeys copy]) {
        CGRect u = CGRectInset(groupUnions[gKey].CGRectValue, -8.0, -8.0);
        groupUnions[gKey] = [NSValue valueWithCGRect:u];
        UIView *gv = [self ensureGroupViewForKey:gKey useGlassContainer:useGlassContainer];
        UIView *gParent = self;
        CGRect gFrame = u;
        UIView *top = gv;
        NSValue *clipVal = groupClips[gKey];
        if (clipVal) {
            CGRect clip = clipVal.CGRectValue;
            [liveGroupClips addObject:gKey];
            UIView *gcv = ensure_clip_view(_groupClipViews, gKey, self, clip);
            gParent = gcv;
            gFrame = CGRectOffset(u, -clip.origin.x, -clip.origin.y);
            top = gcv;
        }
        if (gv.superview != gParent) {
            [gParent addSubview:gv];
        }
        if (!CGRectEqualToRect(gv.frame, gFrame)) {
            gv.frame = gFrame;
        }
        groupTopViews[gKey] = top;
    }

    NSMutableSet<NSNumber *> *liveSlots = [NSMutableSet setWithCapacity:visibleSlots.count];
    NSMutableSet<NSNumber *> *liveClips = [NSMutableSet set];
    NSMutableArray<UIView *> *orderedTop = [NSMutableArray arrayWithCapacity:visibleSlots.count];
    NSMutableDictionary<NSNumber *, NSMutableArray<UIView *> *> *orderedGroupChildren = [NSMutableDictionary dictionary];

    for (NSUInteger i = 0; i < visibleSlots.count; i++) {
        BloodGlassSlot *slot = visibleSlots[i];
        id runObj = slotRunKeys[i];
        NSNumber *sKey = @(slot.slotId);
        [liveSlots addObject:sKey];
        UIVisualEffectView *ev = _slotViews[sKey];
        if (!ev) {
            ev = [[UIVisualEffectView alloc] initWithEffect:nil];
            ev.userInteractionEnabled = NO;
            _slotViews[sKey] = ev;
        }

        BOOL partial = slot.hasClip && !CGRectContainsRect(slot.clipRect, slot.rect);
        UIView *targetParent = self;
        CGRect localRect = slot.rect;
        if (runObj != NSNull.null) {
            NSNumber *gKey = (NSNumber *)runObj;
            UIView *gv = _groupViews[gKey];
            CGRect u = groupUnions[gKey].CGRectValue;
            targetParent = [gv isKindOfClass:UIVisualEffectView.class]
                ? ((UIVisualEffectView *)gv).contentView
                : gv;
            localRect = CGRectOffset(slot.rect, -u.origin.x, -u.origin.y);
            [orderedTop addObject:groupTopViews[gKey]];
            NSMutableArray<UIView *> *gList = orderedGroupChildren[gKey];
            if (!gList) {
                gList = [NSMutableArray array];
                orderedGroupChildren[gKey] = gList;
            }
            [gList addObject:ev];
        } else if (partial) {
            // Clip via a wrapper view rather than layer.mask on the UIVisualEffectView.
            [liveClips addObject:sKey];
            UIView *cv = ensure_clip_view(_clipViews, sKey, self, slot.clipRect);
            targetParent = cv;
            localRect = CGRectOffset(slot.rect, -slot.clipRect.origin.x, -slot.clipRect.origin.y);
            [orderedTop addObject:cv];
        } else {
            [orderedTop addObject:ev];
        }
        if (ev.superview != targetParent) {
            [targetParent addSubview:ev];
        }
        if (!CGRectEqualToRect(ev.frame, localRect)) {
            ev.frame = localRect;
        }

        uint8_t styleMask = BLOOD_IOS_GLASS_FLAG_CAPSULE | BLOOD_IOS_GLASS_FLAG_INTERACTIVE;
        BOOL capsule = (slot.flags & BLOOD_IOS_GLASS_FLAG_CAPSULE) != 0u;
        BOOL interactive = (slot.flags & BLOOD_IOS_GLASS_FLAG_INTERACTIVE) != 0u;
        BloodGlassAppliedStyle *prev = _appliedStyles[sKey];
        BOOL needsEffect = !prev || rtChanged ||
            prev.style != slot.style ||
            prev.appearance != slot.appearance ||
            prev.hasTint != slot.hasTint ||
            (slot.hasTint && !rgba_equal(prev.tint, slot.tint)) ||
            fabsf(prev.cornerRadius - slot.cornerRadius) > 0.0005f ||
            prev.styleFlags != (uint8_t)(slot.flags & styleMask) ||
            (!useGlassContainer && capsule && !CGSizeEqualToSize(prev.size, slot.rect.size));
        if (needsEffect) {
            BloodApplyGlassEffect(ev,
                                  slot.style,
                                  slot.appearance,
                                  slot.hasTint,
                                  slot.tint,
                                  slot.cornerRadius,
                                  capsule,
                                  interactive);
            _appliedStyles[sKey] = [BloodGlassAppliedStyle fromSlot:slot styleMask:styleMask];
        }
    }

    for (NSNumber *sKey in [_slotViews.allKeys copy]) {
        if (![liveSlots containsObject:sKey]) {
            [_slotViews[sKey] removeFromSuperview];
            [_slotViews removeObjectForKey:sKey];
            [_appliedStyles removeObjectForKey:sKey];
        }
    }
    for (NSNumber *cKey in [_clipViews.allKeys copy]) {
        if (![liveClips containsObject:cKey]) {
            [_clipViews[cKey] removeFromSuperview];
            [_clipViews removeObjectForKey:cKey];
        }
    }
    for (NSNumber *gKey in [_groupViews.allKeys copy]) {
        if (![liveGroups containsObject:gKey]) {
            [_groupViews[gKey] removeFromSuperview];
            [_groupViews removeObjectForKey:gKey];
        }
    }
    for (NSNumber *gKey in [_groupClipViews.allKeys copy]) {
        if (![liveGroupClips containsObject:gKey]) {
            [_groupClipViews[gKey] removeFromSuperview];
            [_groupClipViews removeObjectForKey:gKey];
        }
    }

    sync_subview_order(self, dedup_keep_last(orderedTop));
    for (NSNumber *gKey in orderedGroupChildren) {
        UIView *gv = _groupViews[gKey];
        UIView *container = [gv isKindOfClass:UIVisualEffectView.class]
            ? ((UIVisualEffectView *)gv).contentView
            : gv;
        sync_subview_order(container, dedup_keep_last(orderedGroupChildren[gKey]));
    }

    [CATransaction commit];
}

- (void)refreshForEnvironmentChange {
    [_appliedStyles removeAllObjects];
    [self applySlots:_lastSlots];
}

@end

#pragma mark - BloodMenuLayer

@interface BloodMenuButtonEntry : NSObject
@property(nonatomic, strong) UIButton *button;
@property(nonatomic, copy) NSData *wire;
@property(nonatomic) uint64_t generation;
@property(nonatomic) BOOL valid;
@property(nonatomic) BOOL isOverlay;
@end

@implementation BloodMenuButtonEntry
@end

@implementation BloodMenuLayer {
    NSMutableDictionary<NSNumber *, BloodMenuButtonEntry *> *_primaryEntries;
    NSArray<BloodMenuButtonEntry *> *_orderedEntries;
    NSArray<UIButton *> *_visiblePrimaryButtons;
    NSArray<BloodMenuAnchor *> *_contextAnchors;
    NSArray<NSValue *> *_blockingRects;
    void (^_onPick)(uint64_t anchorId, uint32_t itemId);
    uint64_t _nextGeneration;
    NSUInteger _totalAnchorCount;
    NSUInteger _primaryCount;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.backgroundColor = UIColor.clearColor;
    self.opaque = NO;
    _primaryEntries = [[NSMutableDictionary alloc] init];
    _orderedEntries = @[];
    _visiblePrimaryButtons = @[];
    _contextAnchors = @[];
    _blockingRects = @[];
    return self;
}

- (NSArray<UIButton *> *)visiblePrimaryButtons {
    return _visiblePrimaryButtons;
}

- (NSUInteger)totalAnchorCount {
    return _totalAnchorCount;
}

- (NSUInteger)primaryCount {
    return _primaryCount;
}

- (NSUInteger)contextCount {
    return _contextAnchors.count;
}

- (void)dispatchPickForAnchor:(uint64_t)anchorId generation:(uint64_t)gen itemId:(uint32_t)itemId {
    BloodMenuButtonEntry *entry = _primaryEntries[@(anchorId)];
    if (!entry || entry.generation != gen) return;
    void (^cb)(uint64_t, uint32_t) = _onPick;
    if (cb) cb(anchorId, itemId);
}

- (nullable UIView *)hitTest:(CGPoint)point withEvent:(nullable UIEvent *)event {
    if (self.hidden || !self.userInteractionEnabled || self.alpha < 0.01 || ![self pointInside:point withEvent:event]) {
        return nil;
    }
    BOOL blocked = point_is_blocked(point, _blockingRects);
    for (BloodMenuButtonEntry *entry in [_orderedEntries reverseObjectEnumerator]) {
        UIButton *btn = entry.button;
        if (btn.hidden) continue;
        if (blocked && !entry.isOverlay) continue;
        CGPoint local = [self convertPoint:point toView:btn];
        UIView *hit = [btn hitTest:local withEvent:event];
        if (hit) return hit;
    }
    return nil;
}

- (void)applyAnchors:(NSArray<BloodMenuAnchor *> *)anchors
       blockingRects:(NSArray<NSValue *> *)blockingRects
              onPick:(void (^ _Nullable)(uint64_t anchorId, uint32_t itemId))onPick {
    _onPick = [onPick copy];
    _blockingRects = [blockingRects copy] ?: @[];
    _totalAnchorCount = anchors.count;
    NSMutableSet<NSNumber *> *livePrimary = [NSMutableSet set];
    NSMutableArray<BloodMenuButtonEntry *> *orderedEntries = [NSMutableArray array];
    NSMutableArray<UIView *> *orderedButtons = [NSMutableArray array];
    NSMutableArray<UIButton *> *visible = [NSMutableArray array];
    NSMutableArray<BloodMenuAnchor *> *context = [NSMutableArray array];
    NSUInteger primaryTotal = 0;

    [CATransaction begin];
    [CATransaction setDisableActions:YES];

    __weak typeof(self) weakSelf = self;
    for (BloodMenuAnchor *anchor in anchors) {
        if (anchor.flags & BLOOD_IOS_MENU_FLAG_CONTEXT_LONG_PRESS) {
            [context addObject:anchor];
        }
        if (!(anchor.flags & BLOOD_IOS_MENU_FLAG_PRIMARY_TAP)) continue;
        primaryTotal += 1;

        NSNumber *key = @(anchor.anchorId);
        [livePrimary addObject:key];
        BloodMenuButtonEntry *entry = _primaryEntries[key];
        if (!entry) {
            UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
            btn.backgroundColor = UIColor.clearColor;
            btn.showsMenuAsPrimaryAction = YES;
            btn.accessibilityLabel = @"Menu";
            entry = [[BloodMenuButtonEntry alloc] init];
            entry.button = btn;
            _primaryEntries[key] = entry;
            [self addSubview:btn];
        }
        entry.isOverlay = (anchor.flags & BLOOD_IOS_MENU_FLAG_OVERLAY) != 0u;

        if (!entry.wire || ![entry.wire isEqualToData:anchor.menuWire]) {
            uint64_t aid = anchor.anchorId;
            uint64_t gen = ++_nextGeneration;
            entry.generation = gen;
            entry.wire = anchor.menuWire;
            UIMenu *decoded = BloodDecodeMenuWire(anchor.menuWire, @"", ^(uint32_t itemId) {
                [weakSelf dispatchPickForAnchor:aid generation:gen itemId:itemId];
            });
            entry.valid = (decoded != nil);
            entry.button.menu = decoded;
        }

        CGRect vis = visible_rect_for_clip(anchor.rect, anchor.hasClip, anchor.clipRect);
        BOOL hidden = !entry.valid || CGRectIsNull(vis) || vis.size.width < 1.0 || vis.size.height < 1.0;
        entry.button.hidden = hidden;
        if (!hidden) {
            if (!CGRectEqualToRect(entry.button.frame, vis)) {
                entry.button.frame = vis;
            }
            [visible addObject:entry.button];
        }

        [orderedEntries addObject:entry];
        [orderedButtons addObject:entry.button];
    }

    for (NSNumber *key in [_primaryEntries.allKeys copy]) {
        if (![livePrimary containsObject:key]) {
            [_primaryEntries[key].button removeFromSuperview];
            [_primaryEntries removeObjectForKey:key];
        }
    }

    NSArray<UIView *> *uniqueButtons = dedup_keep_last(orderedButtons);
    sync_subview_order(self, uniqueButtons);

    [CATransaction commit];

    _primaryCount = primaryTotal;
    _orderedEntries = dedup_keep_last(orderedEntries);
    _visiblePrimaryButtons = [visible copy];
    _contextAnchors = [context copy];
}

- (nullable BloodMenuAnchor *)contextAnchorAtPoint:(CGPoint)point
                                     blockingRects:(NSArray<NSValue *> *)blockingRects {
    BOOL blocked = point_is_blocked(point, blockingRects);
    for (BloodMenuAnchor *anchor in [_contextAnchors reverseObjectEnumerator]) {
        if (blocked && !(anchor.flags & BLOOD_IOS_MENU_FLAG_OVERLAY)) continue;
        if (anchor.hasClip && (anchor.clipRect.size.width <= 0.0 || anchor.clipRect.size.height <= 0.0 ||
                               !CGRectContainsPoint(anchor.clipRect, point))) {
            continue;
        }
        if (CGRectContainsPoint(anchor.rect, point)) return anchor;
    }
    return nil;
}

@end

#pragma mark - Sheet & Alert Helpers

void BloodConfigureSheetPresentation(UISheetPresentationController *sheet,
                                     BloodSheetSpec *spec,
                                     CGFloat maximumDetentHeight,
                                     BOOL updateSelectedDetent) {
    NSMutableArray<UISheetPresentationControllerDetent *> *detents = [NSMutableArray array];
    BOOL hasValidCustom = (spec.detents & BLOOD_IOS_DETENT_FLAG_CUSTOM) != 0u &&
                          spec.hasCustomHeight && isfinite(spec.customHeight) && spec.customHeight > 0.0f;
    BOOL hasMedium = (spec.detents & BLOOD_IOS_DETENT_FLAG_MEDIUM) != 0u;
    BOOL hasLarge = (spec.detents & BLOOD_IOS_DETENT_FLAG_LARGE) != 0u;
    CGFloat target = hasValidCustom ? (CGFloat)spec.customHeight : 0.0;
    BOOL customAfterMedium = hasValidCustom && hasMedium &&
                             isfinite(maximumDetentHeight) && maximumDetentHeight > 0.0 &&
                             target > maximumDetentHeight * 0.5;

    UISheetPresentationControllerDetent *custom = nil;
    if (hasValidCustom) {
        custom = [UISheetPresentationControllerDetent
            customDetentWithIdentifier:BloodSheetCustomDetentIdentifier
                              resolver:^CGFloat(id<UISheetPresentationControllerDetentResolutionContext> context) {
            CGFloat val = MIN(target, context.maximumDetentValue);
            if (hasMedium) {
                CGFloat med = [UISheetPresentationControllerDetent.mediumDetent resolvedValueInContext:context];
                if (med != UISheetPresentationControllerDetentInactive && isfinite(med)) {
                    val = customAfterMedium ? MAX(val, med) : MIN(val, med);
                }
            }
            return MIN(val, context.maximumDetentValue);
        }];
    }

    if (custom && !customAfterMedium) {
        [detents addObject:custom];
    }
    if (hasMedium) {
        [detents addObject:UISheetPresentationControllerDetent.mediumDetent];
    }
    if (custom && customAfterMedium) {
        [detents addObject:custom];
    }
    if (hasLarge) {
        [detents addObject:UISheetPresentationControllerDetent.largeDetent];
    }
    if (detents.count == 0) {
        [detents addObject:UISheetPresentationControllerDetent.mediumDetent];
        [detents addObject:UISheetPresentationControllerDetent.largeDetent];
    }
    sheet.detents = detents;
    sheet.prefersGrabberVisible = (spec.flags & BLOOD_IOS_SHEET_FLAG_GRABBER) != 0u;
    sheet.prefersScrollingExpandsWhenScrolledToEdge = (spec.flags & BLOOD_IOS_SHEET_FLAG_SCROLL_EXPANDS) != 0u;
    sheet.largestUndimmedDetentIdentifier = (spec.flags & BLOOD_IOS_SHEET_FLAG_UNDIMMED_MEDIUM)
        ? UISheetPresentationControllerDetentIdentifierMedium
        : nil;

    if (updateSelectedDetent) {
        if (spec.selectedDetent == BLOOD_IOS_DETENT_MEDIUM && hasMedium) {
            sheet.selectedDetentIdentifier = UISheetPresentationControllerDetentIdentifierMedium;
        } else if (spec.selectedDetent == BLOOD_IOS_DETENT_LARGE && hasLarge) {
            sheet.selectedDetentIdentifier = UISheetPresentationControllerDetentIdentifierLarge;
        } else if (spec.selectedDetent == BLOOD_IOS_DETENT_CUSTOM && hasValidCustom) {
            sheet.selectedDetentIdentifier = BloodSheetCustomDetentIdentifier;
        }
    }
}

UIAlertController *BloodBuildAlertController(BloodAlertSlot *slot,
                                             void (^ _Nullable onResult)(int32_t alertId, int32_t result)) {
    NSString *title = slot.title.length > 0 ? slot.title : nil;
    NSString *message = slot.message.length > 0 ? slot.message : nil;
    UIAlertController *ac = [UIAlertController alertControllerWithTitle:title
                                                                message:message
                                                         preferredStyle:UIAlertControllerStyleAlert];
    int32_t alertId = slot.alertId;
    if (slot.cancel && slot.cancel.length > 0) {
        [ac addAction:[UIAlertAction actionWithTitle:slot.cancel
                                               style:UIAlertActionStyleCancel
                                             handler:^(UIAlertAction * _Nonnull a) {
            (void)a;
            if (onResult) onResult(alertId, UI_ALERT_CANCEL);
        }]];
    }
    UIAlertActionStyle confirmStyle = ((uint64_t)slot.flags & UI_ALERT_DESTRUCTIVE)
        ? UIAlertActionStyleDestructive
        : UIAlertActionStyleDefault;
    [ac addAction:[UIAlertAction actionWithTitle:slot.confirm
                                           style:confirmStyle
                                         handler:^(UIAlertAction * _Nonnull a) {
        (void)a;
        if (onResult) onResult(alertId, UI_ALERT_CONFIRM);
    }]];
    return ac;
}
