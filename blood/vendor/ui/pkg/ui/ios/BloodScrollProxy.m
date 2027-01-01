#import "BloodScrollProxy.h"
#import <QuartzCore/QuartzCore.h>

@interface BloodScrollProxy () <UIScrollViewDelegate>
@end

@implementation BloodScrollProxy {
    BOOL _applying;
    BOOL _hasAppliedOnce;
    BOOL _wantsScrollsToTop;
    BOOL _suppressTapUntilEnd;
    BOOL _deceleratingAtHitTest;
    BOOL _panDisabledForCapture;
    uint32_t _lastOffsetRevision;
    __weak UITouch *_activeTouch;
}

- (instancetype)initWithSlotId:(uint64_t)slotId {
    if (!(self = [super initWithFrame:CGRectZero])) return nil;
    _slotId = slotId;
    _blockingRects = @[];
    self.backgroundColor = UIColor.clearColor;
    self.opaque = NO;
    self.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    self.delaysContentTouches = NO;
    self.canCancelContentTouches = YES;
    self.indicatorStyle = UIScrollViewIndicatorStyleDefault;
    self.keyboardDismissMode = UIScrollViewKeyboardDismissModeNone;
    self.showsHorizontalScrollIndicator = NO;
    self.showsVerticalScrollIndicator = YES;
    self.multipleTouchEnabled = NO;
    self.delegate = self;
    return self;
}

- (uint32_t)lastOffsetRevision {
    return _lastOffsetRevision;
}

- (void)setModalPresented:(BOOL)modalPresented {
    if (_modalPresented == modalPresented) return;
    _modalPresented = modalPresented;
    self.scrollsToTop = _wantsScrollsToTop && !_modalPresented;
}

- (void)restorePanIfCaptured {
    if (_panDisabledForCapture) {
        self.panGestureRecognizer.enabled = YES;
        _panDisabledForCapture = NO;
    }
}

- (nullable UIView *)hitTest:(CGPoint)point withEvent:(nullable UIEvent *)event {
    if (!_activeTouch) {
        [self restorePanIfCaptured];
    }
    UIView *hit = [super hitTest:point withEvent:event];
    if (hit == self) {
        _deceleratingAtHitTest = self.isDecelerating;
    }
    return hit;
}

- (BOOL)pointInside:(CGPoint)point withEvent:(nullable UIEvent *)event {
    if (![super pointInside:point withEvent:event]) return NO;
    UIView *stage = _stageView;
    if (_blockingRects.count > 0 && stage) {
        CGPoint stagePt = [self convertPoint:point toView:stage];
        for (NSValue *val in _blockingRects) {
            if (CGRectContainsPoint(val.CGRectValue, stagePt)) {
                return NO;
            }
        }
    }
    return YES;
}

- (BOOL)touchesShouldCancelInContentView:(UIView *)view {
    (void)view;
    return YES;
}

- (void)updateIndicatorInsetsForViewportHeight:(CGFloat)viewportHeight
                                    safeBottom:(CGFloat)safeBottom
                                keyboardBottom:(CGFloat)keyboardBottom {
    CGFloat bottomOcclusion = MAX(safeBottom, keyboardBottom);
    CGFloat bottomInset = MAX(0.0, CGRectGetMaxY(self.frame) - (viewportHeight - bottomOcclusion));
    UIEdgeInsets insets = UIEdgeInsetsMake(0.0, 0.0, bottomInset, 0.0);
    if (!UIEdgeInsetsEqualToEdgeInsets(self.verticalScrollIndicatorInsets, insets)) {
        self.verticalScrollIndicatorInsets = insets;
    }
}

- (void)applySlot:(BloodScrollSlot *)slot
   viewportHeight:(CGFloat)viewportHeight
       safeBottom:(CGFloat)safeBottom
   keyboardBottom:(CGFloat)keyboardBottom {
    _applying = YES;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];

    if (!CGRectEqualToRect(self.frame, slot.rect)) {
        self.frame = slot.rect;
    }
    CGSize contentSize = CGSizeMake(slot.rect.size.width, (CGFloat)slot.contentHeight);
    if (!CGSizeEqualToSize(self.contentSize, contentSize)) {
        self.contentSize = contentSize;
    }
    UIEdgeInsets contentInset = UIEdgeInsetsMake((CGFloat)slot.topInset, 0.0, (CGFloat)slot.bottomInset, 0.0);
    if (!UIEdgeInsetsEqualToEdgeInsets(self.contentInset, contentInset)) {
        self.contentInset = contentInset;
    }

    switch (slot.keyboardDismiss) {
        case BLOOD_IOS_KB_DISMISS_INTERACTIVE:
            self.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
            break;
        case BLOOD_IOS_KB_DISMISS_ON_DRAG:
            self.keyboardDismissMode = UIScrollViewKeyboardDismissModeOnDrag;
            break;
        default:
            self.keyboardDismissMode = UIScrollViewKeyboardDismissModeNone;
            break;
    }
    self.alwaysBounceVertical = (slot.flags & BLOOD_IOS_SCROLL_FLAG_ALWAYS_BOUNCE_VERTICAL) != 0u;
    self.showsVerticalScrollIndicator = (slot.flags & BLOOD_IOS_SCROLL_FLAG_SHOW_INDICATOR) != 0u;
    _wantsScrollsToTop = (slot.flags & BLOOD_IOS_SCROLL_FLAG_SCROLLS_TO_TOP) != 0u;
    self.scrollsToTop = _wantsScrollsToTop && !_modalPresented;

    [self updateIndicatorInsetsForViewportHeight:viewportHeight
                                      safeBottom:safeBottom
                                  keyboardBottom:keyboardBottom];

    if (!_hasAppliedOnce || (!self.dragging && !self.decelerating)) {
        if (!_hasAppliedOnce || slot.offsetRevision != _lastOffsetRevision) {
            CGPoint target = CGPointMake(0.0, (CGFloat)slot.offsetY);
            if (!CGPointEqualToPoint(self.contentOffset, target)) {
                [self setContentOffset:target animated:NO];
            }
        }
        _lastOffsetRevision = slot.offsetRevision;
    }
    _hasAppliedOnce = YES;

    [CATransaction commit];
    _applying = NO;
}

#pragma mark - Touch Forwarding

- (CGPoint)stagePointForTouch:(UITouch *)touch {
    UIView *target = _stageView ?: self.superview ?: self;
    return [touch locationInView:target];
}

- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
    BOOL wasDecelerating = self.isDecelerating || _deceleratingAtHitTest;
    _deceleratingAtHitTest = NO;
    [super touchesBegan:touches withEvent:event];
    if (_activeTouch) return;
    [self restorePanIfCaptured];
    UITouch *touch = touches.anyObject;
    if (!touch) return;
    _activeTouch = touch;
    if (wasDecelerating) {
        _suppressTapUntilEnd = YES;
        return;
    }
    _suppressTapUntilEnd = NO;
    BOOL captured = [_proxyDelegate scrollProxy:self touchBegan:touch atStagePoint:[self stagePointForTouch:touch]];
    if (captured) {
        self.panGestureRecognizer.enabled = NO;
        _panDisabledForCapture = YES;
    }
}

- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
    [super touchesMoved:touches withEvent:event];
    UITouch *touch = _activeTouch;
    if (!touch || ![touches containsObject:touch] || _suppressTapUntilEnd) return;
    [_proxyDelegate scrollProxy:self touchMoved:touch atStagePoint:[self stagePointForTouch:touch]];
}

- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
    [super touchesEnded:touches withEvent:event];
    UITouch *touch = _activeTouch;
    if (!touch || ![touches containsObject:touch]) return;
    _activeTouch = nil;
    [self restorePanIfCaptured];
    if (_suppressTapUntilEnd) {
        _suppressTapUntilEnd = NO;
        return;
    }
    [_proxyDelegate scrollProxy:self touchEnded:touch atStagePoint:[self stagePointForTouch:touch]];
}

- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
    [super touchesCancelled:touches withEvent:event];
    UITouch *touch = _activeTouch;
    if (!touch) {
        [self restorePanIfCaptured];
        return;
    }
    if (![touches containsObject:touch]) return;
    _activeTouch = nil;
    [self restorePanIfCaptured];
    if (_suppressTapUntilEnd) {
        _suppressTapUntilEnd = NO;
        return;
    }
    [_proxyDelegate scrollProxy:self touchCancelled:touch atStagePoint:[self stagePointForTouch:touch]];
}

#pragma mark - UIScrollViewDelegate

- (void)emitSyncWithPhase:(uint32_t)phase {
    if (_applying) return;
    [_proxyDelegate scrollProxy:self
                didSyncOffsetY:self.contentOffset.y
                         phase:phase
                offsetRevision:_lastOffsetRevision];
}

- (void)scrollViewWillBeginDragging:(UIScrollView *)scrollView {
    (void)scrollView;
    if (_activeTouch) {
        _suppressTapUntilEnd = YES;
    }
    [_proxyDelegate scrollProxyWillBeginDragging:self];
}

- (void)scrollViewDidScroll:(UIScrollView *)scrollView {
    (void)scrollView;
    uint32_t phase = BLOOD_IOS_SCROLL_PHASE_IDLE;
    if (self.dragging) {
        phase = BLOOD_IOS_SCROLL_PHASE_DRAGGING;
    } else if (self.decelerating) {
        phase = BLOOD_IOS_SCROLL_PHASE_DECELERATING;
    }
    [self emitSyncWithPhase:phase];
}

- (void)scrollViewDidEndDragging:(UIScrollView *)scrollView willDecelerate:(BOOL)decelerate {
    (void)scrollView;
    if (!decelerate) {
        [self emitSyncWithPhase:BLOOD_IOS_SCROLL_PHASE_IDLE];
    }
}

- (void)scrollViewDidEndDecelerating:(UIScrollView *)scrollView {
    (void)scrollView;
    [self emitSyncWithPhase:BLOOD_IOS_SCROLL_PHASE_IDLE];
}

- (void)scrollViewDidEndScrollingAnimation:(UIScrollView *)scrollView {
    (void)scrollView;
    [self emitSyncWithPhase:BLOOD_IOS_SCROLL_PHASE_IDLE];
}

- (void)scrollViewDidScrollToTop:(UIScrollView *)scrollView {
    (void)scrollView;
    [self emitSyncWithPhase:BLOOD_IOS_SCROLL_PHASE_IDLE];
}

@end
