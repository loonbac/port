package org.bloodlang.ui;

import android.animation.ValueAnimator;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.os.Build;
import android.text.Editable;
import android.text.InputType;
import android.text.Layout;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.TypefaceSpan;
import android.util.TypedValue;
import android.view.ActionMode;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.Menu;
import android.view.MenuItem;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.ViewConfiguration;
import android.view.ViewTreeObserver;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.view.inputmethod.InputConnection;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.OverScroller;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;

/** Android owns the live Editable, including its composing spans and undo history. */
final class BloodEditor extends EditText {
    private static final int HEADER_BYTES = 96;
    private static final int SPAN_BYTES = 16;
    private static final int SPAN_MEDIUM = 1;
    private static final int ACTION_HOLD_IME = 0x40000000;
    private static final int ACTION_NO_CAP_SENTENCES = 0x20000000;
    private static final int ACTION_SHOW_IME_WHILE_HELD = 0x10000000;
    private static final int ACTION_FORWARD_ARROWS = 0x08000000;
    private static final int ACTION_TOP_INSET = 0x04000000;
    private static final int ACTION_SWIPE_DISMISS = 0x02000000;
    private static final int ACTION_FOLLOW_CARET = 0x01000000;
    private static final int ACTION_SMOOTH_IME_STEP = 0x00800000;
    private static final int ACTION_HIDE_PAINT = 0x00400000;
    private static final int ACTION_IME_FOLLOW = 0x00200000;
    private static final int ACTION_BG_RGB = 0x00100000;
    private static final int ACTION_MASK = 0x000fffff;
    private static final int IME_FOLLOW_NONE = 0;
    private static final int IME_FOLLOW_DRIVE = 1;
    private static final int IME_FOLLOW_FINISH_HIDDEN = 2;
    private static final int IME_FOLLOW_FINISH_SHOWN = 3;
    private static final int IME_FOLLOW_HIDE_WHILE_HELD = 4;
    private static final int IME_FOLLOW_SCALE = 10000;
    private static final int IME_FOLLOW_RESERVED_MASK = 0x0000ff00;
    private static final int EV_EDITOR_TAP = 271;
    private static final int TAP_FLAG_LAST_VISIBLE_LINE = 1;
    private static final float TAP_SLOP_DP = 10f;
    private static final long TAP_MAX_DURATION_MS = 350L;
    private static final float SWIPE_MIN_DP = 18f;
    private static final float SWIPE_PREDICTED_DP = 60f;
    private static final float SWIPE_FLING_MIN_DP = 10f;
    private static final float SWIPE_VERTICAL_RATIO = 1.3f;
    private static final float SWIPE_DECISION_DP = 8f;
    private static final float SWIPE_SELECTION_REACH_DP = 24f;
    private static final float SWIPE_PROJECT_SECONDS = 0.15f;
    private static final double SWIPE_HOLD_SECONDS = 0.45;
    private static final float CARET_MARGIN_PX = 2f;
    // Matches Compose BringIntoViewSpec default spring(dampingRatio = 1f, stiffness = 1500f).
    private static final double CARET_SPRING_OMEGA = Math.sqrt(1500.0);
    private static final double CARET_SPRING_POS_EPS = 0.5;
    private static final double CARET_SPRING_VEL_EPS = 31.25;
    private static final Rect EMPTY_CLIP = new Rect(0, 0, 0, 0);
    private static final byte[] EMPTY_SPANS = new byte[0];

    private final BloodView owner;
    private final InputMethodManager ime;
    private final int touchSlop;
    private final int defaultHighlightColor;
    private long field, revision;
    private int kind, action;
    private boolean updating, holdIme, hidePaint, heldDirty, noCapSentences, showImeWhileHeld, hideImeWhileHeld, forwardArrows;
    private boolean swipeDismiss, followCaretEnabled, smoothImeStep;
    private boolean followsCaret, pinsToEnd, scrollTouchActive, scrollMoved, scrollHadSelection;
    private int scrollDownScrollY, scrollPointerId, lastMaxScrollY = -1;
    private float scrollDownY;
    private VelocityTracker scrollVelocity;
    private final OverScroller flingScroller;
    private final int minFlingVelocity, maxFlingVelocity;
    private boolean applyingScroll, suppressAutoScroll, caretSpringActive;
    private int caretSpringTarget;
    private double caretSpringPos, caretSpringVel;
    private long caretSpringLastNs;
    private final Choreographer.FrameCallback caretSpringTick = this::stepCaretSpring;
    private boolean swipeTracking, swipeDismissed, swipeScrollingUp, swipeStartsOnSelection;
    private int swipePointerId, swipeSelStart, swipeSelEnd, swipeTextOwned;
    private float swipeDownX, swipeDownY;
    private long swipeDownTime;
    private VelocityTracker swipeVelocity;
    private boolean tapTracking;
    private int tapPointerId, tapDownScrollX, tapDownScrollY;
    private float tapDownX, tapDownY;
    private long tapDownTime, tapField, tapRevision;
    private int topInsetPx;
    private Path insetHighlightPath;
    private Paint insetHighlightPaint;
    private boolean imeSuspendWanted, imeSuspended;
    private long drawnField, pendingDrawnField;
    private int pendingDrawnGen;
    private boolean pendingSawDraw, preDrawArmed;
    private Runnable pendingCommit;
    private final ViewTreeObserver.OnPreDrawListener preDraw = () -> {
        if (holdIme || hidePaint || imeSuspendWanted || imeSuspended || field == 0
                || drawnField == field || pendingDrawnField == field) {
            disarmPreDraw();
            return true;
        }
        if (canReportDrawn(true)) {
            disarmPreDraw();
            scheduleDrawn(field, false);
        }
        return true;
    };
    private ActionMode activeActionMode;
    private float density;
    private int lastHeight;
    private int lastFace;
    private int lastCaret, bgColor;
    private float lastSize, lastLine;
    private final ArrayList<Object> ownedSpans = new ArrayList<>();
    private byte[] lastSpans = EMPTY_SPANS;
    private String lastSpanText;
    private Typeface lastMediumFont;

    BloodEditor(BloodView owner) {
        super(owner.getContext());
        this.owner = owner;
        ViewConfiguration vc = ViewConfiguration.get(owner.getContext());
        touchSlop = vc.getScaledTouchSlop();
        defaultHighlightColor = getHighlightColor();
        minFlingVelocity = vc.getScaledMinimumFlingVelocity();
        maxFlingVelocity = vc.getScaledMaximumFlingVelocity();
        flingScroller = new OverScroller(owner.getContext());
        ime = getContext().getSystemService(InputMethodManager.class);
        setBackground(null);
        setPadding(0, 0, 0, 0);
        setMinWidth(0);
        setMinHeight(0);
        setIncludeFontPadding(false);
        setSaveEnabled(false);
        setVisibility(GONE);
        setOnEditorActionListener((v, code, event) -> {
            if (holdIme) return true;
            boolean commandReturn = event != null && (event.isCtrlPressed() || event.isMetaPressed());
            if (kind == 1 && event != null && event.isShiftPressed() && !commandReturn) return false;
            if (action == 3 && !commandReturn) return false;
            if (event == null || event.getAction() == KeyEvent.ACTION_DOWN) submit(commandReturn);
            return true;
        });
        ActionMode.Callback guardActionMode = new ActionMode.Callback() {
            @Override public boolean onCreateActionMode(ActionMode mode, Menu menu) {
                if (holdIme || hidePaint) return false;
                activeActionMode = mode;
                return true;
            }
            @Override public boolean onPrepareActionMode(ActionMode mode, Menu menu) { return false; }
            @Override public boolean onActionItemClicked(ActionMode mode, MenuItem item) { return false; }
            @Override public void onDestroyActionMode(ActionMode mode) {
                if (activeActionMode == mode) activeActionMode = null;
            }
        };
        setCustomSelectionActionModeCallback(guardActionMode);
        setCustomInsertionActionModeCallback(guardActionMode);
    }

    private boolean canReportDrawn(boolean requireCleanLayout) {
        if (holdIme || hidePaint || imeSuspendWanted || imeSuspended || field == 0
                || drawnField == field || getVisibility() != VISIBLE
                || getWidth() <= 0 || getHeight() <= 0 || getLayout() == null) {
            return false;
        }
        if (requireCleanLayout && isLayoutRequested()) return false;
        Rect clip = getClipBounds();
        return clip == null || !clip.isEmpty();
    }

    private void armPreDraw() {
        if (preDrawArmed || Build.VERSION.SDK_INT < 29 || !isAttachedToWindow()
                || holdIme || hidePaint || imeSuspendWanted || imeSuspended || field == 0
                || drawnField == field || pendingDrawnField == field) {
            return;
        }
        ViewTreeObserver observer = getViewTreeObserver();
        if (!observer.isAlive()) return;
        preDrawArmed = true;
        observer.addOnPreDrawListener(preDraw);
    }

    private void disarmPreDraw() {
        if (!preDrawArmed) return;
        preDrawArmed = false;
        ViewTreeObserver observer = getViewTreeObserver();
        if (observer.isAlive()) observer.removeOnPreDrawListener(preDraw);
    }

    private void cancelPendingDrawn() {
        disarmPreDraw();
        pendingDrawnField = 0;
        pendingSawDraw = false;
        pendingDrawnGen++;
        if (pendingCommit == null) return;
        Runnable commit = pendingCommit;
        pendingCommit = null;
        if (Build.VERSION.SDK_INT >= 29) {
            ViewTreeObserver observer = getViewTreeObserver();
            if (observer.isAlive()) observer.unregisterFrameCommitCallback(commit);
        }
        removeCallbacks(commit);
    }

    private void clearDrawn() {
        cancelPendingDrawn();
        if (drawnField == 0) return;
        drawnField = 0;
        owner.editorReady(0);
    }

    private void finishDrawn(long id, int gen) {
        if (gen != pendingDrawnGen || pendingDrawnField != id) return;
        boolean sawDraw = pendingSawDraw;
        pendingDrawnField = 0;
        pendingSawDraw = false;
        pendingCommit = null;
        if (!isAttachedToWindow() || field != id || !canReportDrawn(false)) return;
        if (!sawDraw) {
            armPreDraw();
            invalidate();
            return;
        }
        drawnField = id;
        owner.editorReady(id);
    }

    // onDraw only records the display list; keep the SurfaceView painting the
    // field until RenderThread has committed a frame containing this editor.
    // Registering from OnPreDrawListener catches the current frame before
    // ViewRootImpl snapshots frame-commit callbacks; the onDraw fallback
    // requests one follow-up draw.
    private void scheduleDrawn(long id, boolean needFollowUpDraw) {
        cancelPendingDrawn();
        pendingDrawnField = id;
        final int gen = pendingDrawnGen;
        if (Build.VERSION.SDK_INT >= 29) {
            ViewTreeObserver observer = getViewTreeObserver();
            if (observer.isAlive()) {
                Runnable commit = () -> owner.postMain(() -> finishDrawn(id, gen));
                pendingCommit = commit;
                observer.registerFrameCommitCallback(commit);
                if (needFollowUpDraw) postInvalidateOnAnimation();
                return;
            }
        }
        Runnable commit = () -> finishDrawn(id, gen);
        pendingCommit = commit;
        postOnAnimation(commit);
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        armPreDraw();
    }

    @Override protected void onDetachedFromWindow() {
        tapTracking = false;
        resetSwipe();
        resetScrollVelocity();
        stopScrollMotion();
        scrollTouchActive = false;
        scrollMoved = false;
        hideImeWhileHeld = false;
        owner.releaseImeFollow(false);
        cancelPendingDrawn();
        super.onDetachedFromWindow();
    }

    private void drawTopInsetBand(Canvas canvas, Layout layout, int sx, int sy, int w) {
        int save = canvas.save();
        canvas.clipRect(sx, sy, sx + w, sy + topInsetPx);
        canvas.translate(getCompoundPaddingLeft(), topInsetPx);
        Path highlight = null;
        Paint highlightPaint = null;
        int selStart = getSelectionStart(), selEnd = getSelectionEnd();
        if (selStart >= 0 && selEnd >= 0 && selStart != selEnd && isFocused()) {
            if (insetHighlightPath == null) insetHighlightPath = new Path();
            if (insetHighlightPaint == null) insetHighlightPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
            insetHighlightPath.reset();
            layout.getSelectionPath(Math.min(selStart, selEnd), Math.max(selStart, selEnd), insetHighlightPath);
            insetHighlightPaint.setColor(getHighlightColor());
            highlight = insetHighlightPath;
            highlightPaint = insetHighlightPaint;
        }
        layout.draw(canvas, highlight, highlightPaint, 0);
        canvas.restoreToCount(save);
    }

    @Override protected void onDraw(Canvas canvas) {
        if (holdIme || imeSuspended || hidePaint) return;
        int sy = getScrollY();
        if (bgColor != 0) {
            // Fill only the resting text rect so the scrollable topInsetPx band
            // never covers the panel border or chips above the field.
            int sx = getScrollX(), w = getWidth(), h = getHeight();
            if (w > 0 && h > topInsetPx) {
                int save = canvas.save();
                canvas.clipRect(sx, sy + topInsetPx, sx + w, sy + h);
                canvas.drawColor(bgColor);
                canvas.restoreToCount(save);
            }
        }
        Layout layout = getLayout();
        if (topInsetPx > 0 && sy > 0 && layout != null && kind == 1) {
            // TextView clips scrolled text at extendedPaddingTop; split cleanly at that seam
            // so scrolled lines remain visible inside the top inset band up to mClipBounds.
            int sx = getScrollX(), w = getWidth(), h = getHeight();
            int save = canvas.save();
            canvas.clipRect(sx, sy + topInsetPx, sx + w, sy + h);
            super.onDraw(canvas);
            canvas.restoreToCount(save);
            drawTopInsetBand(canvas, layout, sx, sy, w);
        } else {
            super.onDraw(canvas);
        }
        if (pendingDrawnField == field && field != 0) {
            pendingSawDraw = true;
            return;
        }
        if (canReportDrawn(true)) {
            scheduleDrawn(field, true);
            pendingSawDraw = true;
        }
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        if (holdIme) return false;
        return super.dispatchTouchEvent(event);
    }

    private void resetSwipe() {
        swipeTracking = false;
        swipeDismissed = false;
        swipeScrollingUp = false;
        swipeStartsOnSelection = false;
        swipeTextOwned = 0;
        if (swipeVelocity != null) {
            swipeVelocity.recycle();
            swipeVelocity = null;
        }
    }

    private int maxScrollY() {
        Layout layout = getLayout();
        if (layout == null) return 0;
        int viewport = getHeight() - getTotalPaddingTop() - getTotalPaddingBottom();
        if (viewport <= 0) return 0;
        return Math.max(0, layout.getHeight() - viewport);
    }

    private boolean selectionClaims(float vx, float vy) {
        if (!hasFocus() || !hasSelection() || density <= 0f) return false;
        Layout layout = getLayout();
        if (layout == null) return false;
        int len = layout.getText().length();
        int start = Math.max(0, Math.min(getSelectionStart(), len));
        int end = Math.max(0, Math.min(getSelectionEnd(), len));
        if (start == end) return false;
        if (start > end) {
            int tmp = start;
            start = end;
            end = tmp;
        }
        float reach = SWIPE_SELECTION_REACH_DP * density;
        float lx = vx - getTotalPaddingLeft() + getScrollX();
        float ly = vy - getTotalPaddingTop() + getScrollY();
        int firstLine = layout.getLineForOffset(start);
        int lastLine = layout.getLineForOffset(end);
        for (int line = firstLine; line <= lastLine; line++) {
            float top = layout.getLineTop(line);
            float bottom = layout.getLineBottom(line);
            float left = line == firstLine ? layout.getPrimaryHorizontal(start) : layout.getLineLeft(line);
            float right = line == lastLine ? layout.getPrimaryHorizontal(end) : layout.getLineRight(line);
            if (left > right) {
                float tmp = left;
                left = right;
                right = tmp;
            }
            if (lx >= left - reach && lx <= right + reach && ly >= top - reach && ly <= bottom + reach) {
                return true;
            }
        }
        return false;
    }

    private static boolean shouldDismissKeyboard(float dxDp, float dyDp, float predictedYDp) {
        if (dyDp <= 0f || dyDp <= Math.abs(dxDp) * SWIPE_VERTICAL_RATIO) return false;
        return dyDp >= SWIPE_MIN_DP || (dyDp >= SWIPE_FLING_MIN_DP && predictedYDp >= SWIPE_PREDICTED_DP);
    }

    private static float animatorDurationScale() {
        if (Build.VERSION.SDK_INT >= 33) {
            return ValueAnimator.getDurationScale();
        }
        return ValueAnimator.areAnimatorsEnabled() ? 1f : 0f;
    }

    private void resetScrollVelocity() {
        if (scrollVelocity != null) {
            scrollVelocity.recycle();
            scrollVelocity = null;
        }
    }

    private void stopFling() {
        if (flingScroller != null && !flingScroller.isFinished()) {
            flingScroller.abortAnimation();
        }
    }

    private void stopCaretSpring() {
        if (!caretSpringActive) return;
        caretSpringActive = false;
        caretSpringVel = 0.0;
        Choreographer.getInstance().removeFrameCallback(caretSpringTick);
    }

    private void stopScrollMotion() {
        stopFling();
        stopCaretSpring();
    }

    private boolean isScrollMotionActive() {
        return caretSpringActive || (flingScroller != null && !flingScroller.isFinished());
    }

    private void applyScrollY(int y) {
        applyingScroll = true;
        try {
            super.scrollTo(getScrollX(), y);
        } finally {
            applyingScroll = false;
        }
    }

    @Override public void scrollTo(int x, int y) {
        if (applyingScroll) {
            super.scrollTo(x, y);
            return;
        }
        if (suppressAutoScroll) {
            if (x != getScrollX()) super.scrollTo(x, getScrollY());
            return;
        }
        stopScrollMotion();
        super.scrollTo(x, y);
    }

    @Override protected void onScrollChanged(int horiz, int vert, int oldHoriz, int oldVert) {
        super.onScrollChanged(horiz, vert, oldHoriz, oldVert);
        if ((horiz != oldHoriz || vert != oldVert)
                && !updating && field != 0 && getVisibility() == VISIBLE
                && !holdIme && !hidePaint && !imeSuspended) {
            owner.noteInputBoost();
        }
    }

    @Override public boolean bringPointIntoView(int offset) {
        if (followCaretEnabled && kind == 1 && (followsCaret || caretSpringActive)) return false;
        return super.bringPointIntoView(offset);
    }

    @Override public boolean onPreDraw() {
        if (!followCaretEnabled || kind != 1 || (!followsCaret && !caretSpringActive)) {
            return super.onPreDraw();
        }
        suppressAutoScroll = true;
        try {
            return super.onPreDraw();
        } finally {
            suppressAutoScroll = false;
        }
    }

    @Override public void computeScroll() {
        super.computeScroll();
        if (flingScroller == null || flingScroller.isFinished() || !flingScroller.computeScrollOffset()) {
            return;
        }
        if (!followCaretEnabled || kind != 1 || holdIme || getVisibility() != VISIBLE || !isAttachedToWindow()) {
            flingScroller.abortAnimation();
            return;
        }
        int maxScroll = maxScrollY();
        int rawY = flingScroller.getCurrY();
        int nextY = Math.max(0, Math.min(maxScroll, rawY));
        if (nextY != getScrollY()) {
            applyScrollY(nextY);
        }
        if (rawY != nextY || (nextY == 0 && flingScroller.getFinalY() <= 0)
                || (nextY == maxScroll && flingScroller.getFinalY() >= maxScroll)) {
            flingScroller.abortAnimation();
        } else if (!flingScroller.isFinished()) {
            postInvalidateOnAnimation();
        }
    }

    private void startCaretSpring(int target) {
        stopFling();
        float scale = animatorDurationScale();
        if (!ValueAnimator.areAnimatorsEnabled() || !Float.isFinite(scale) || scale <= 0f
                || !isAttachedToWindow() || getVisibility() != VISIBLE || holdIme || imeSuspended || hidePaint) {
            scrollTo(getScrollX(), target);
            return;
        }
        caretSpringTarget = target;
        if (caretSpringActive) return;
        caretSpringActive = true;
        caretSpringPos = getScrollY();
        caretSpringVel = 0.0;
        // Anchor on the first Choreographer frame (matching Compose withFrameNanos) so layout latency does not skip the opening step.
        caretSpringLastNs = 0L;
        Choreographer.getInstance().postFrameCallback(caretSpringTick);
    }

    private void stepCaretSpring(long frameTimeNanos) {
        if (!caretSpringActive) return;
        if (!isAttachedToWindow() || !followCaretEnabled || kind != 1 || holdIme || getVisibility() != VISIBLE) {
            stopCaretSpring();
            return;
        }
        int maxScroll = maxScrollY();
        int target = Math.max(0, Math.min(maxScroll, caretSpringTarget));
        caretSpringTarget = target;
        float scale = animatorDurationScale();
        if (!ValueAnimator.areAnimatorsEnabled() || !Float.isFinite(scale) || scale <= 0f || imeSuspended || hidePaint) {
            stopCaretSpring();
            if (getScrollY() != target) applyScrollY(target);
            return;
        }
        if (caretSpringLastNs == 0L || frameTimeNanos <= caretSpringLastNs) {
            caretSpringLastNs = frameTimeNanos;
            Choreographer.getInstance().postFrameCallback(caretSpringTick);
            return;
        }
        long deltaNs = frameTimeNanos - caretSpringLastNs;
        caretSpringLastNs = frameTimeNanos;
        double dt = (deltaNs / 1_000_000_000.0) / scale;
        double x0 = caretSpringPos - target;
        double v0 = caretSpringVel;
        double c2 = v0 + CARET_SPRING_OMEGA * x0;
        double exp = Math.exp(-CARET_SPRING_OMEGA * dt);
        double x1 = (x0 + c2 * dt) * exp;
        double v1 = (v0 - CARET_SPRING_OMEGA * c2 * dt) * exp;
        if (Math.abs(x1) < CARET_SPRING_POS_EPS && Math.abs(v1) < CARET_SPRING_VEL_EPS) {
            stopCaretSpring();
            if (getScrollY() != target) {
                applyScrollY(target);
                invalidate();
            }
            return;
        }
        caretSpringPos = target + x1;
        caretSpringVel = v1;
        int nextY = Math.max(0, Math.min(maxScroll, (int) Math.round(caretSpringPos)));
        if (nextY != getScrollY()) {
            applyScrollY(nextY);
            // View.scrollTo calls postInvalidateOnAnimation() without scrollbars; invalidate now so this frame draws it.
            invalidate();
        }
        Choreographer.getInstance().postFrameCallback(caretSpringTick);
    }

    private void moveCaretScroll(int target, boolean animate) {
        if (caretSpringActive && target == caretSpringTarget) return;
        if (target == getScrollY()) {
            stopScrollMotion();
            return;
        }
        if (animate) {
            startCaretSpring(target);
        } else {
            scrollTo(getScrollX(), target);
        }
    }

    private void applyCaretFollow() {
        Layout layout = getLayout();
        if (layout == null || getHeight() <= 0) return;
        int maxScroll = maxScrollY();
        int prevMaxScroll = lastMaxScrollY;
        lastMaxScrollY = maxScroll;
        if (maxScroll <= 0) {
            followsCaret = false;
            if (getScrollY() != 0 || isScrollMotionActive()) scrollTo(getScrollX(), 0);
            return;
        }
        if (pinsToEnd) {
            if (getScrollY() != maxScroll || isScrollMotionActive()) scrollTo(getScrollX(), maxScroll);
            return;
        }
        if (!followsCaret) {
            if (caretSpringActive && caretSpringTarget > maxScroll) caretSpringTarget = maxScroll;
            if (getScrollY() > maxScroll) scrollTo(getScrollX(), maxScroll);
            return;
        }
        followsCaret = false;
        boolean grew = prevMaxScroll > 0 && maxScroll > prevMaxScroll;
        int curY = getScrollY();
        Editable text = getText();
        int len = text != null ? text.length() : 0;
        int selStart = getSelectionStart();
        int selEnd = getSelectionEnd();
        if (selStart == len && selEnd == len) {
            boolean wasAtEnd = curY >= prevMaxScroll || (caretSpringActive && caretSpringTarget >= prevMaxScroll);
            moveCaretScroll(maxScroll, grew && wasAtEnd);
            return;
        }
        int offset = Math.max(0, Math.min(selEnd < 0 ? len : selEnd, layout.getText().length()));
        int line = layout.getLineForOffset(offset);
        float top = layout.getLineTop(line) + topInsetPx - CARET_MARGIN_PX;
        float bottom = layout.getLineBottom(line) + topInsetPx + CARET_MARGIN_PX;
        float viewport = getHeight();
        float visibleTop = curY;
        float visibleBottom = visibleTop + viewport;
        if (bottom > visibleBottom) {
            int target = (int) Math.min((float) maxScroll, bottom - viewport);
            int growth = maxScroll - prevMaxScroll;
            boolean pushedByGrowth = grew && (target - curY <= growth + Math.round(CARET_MARGIN_PX) || caretSpringActive);
            moveCaretScroll(target, pushedByGrowth);
        } else if (top < visibleTop) {
            moveCaretScroll((int) Math.max(0f, top), false);
        }
    }

    private boolean handleSwipeDismiss(MotionEvent event) {
        int masked = event.getActionMasked();
        if (masked == MotionEvent.ACTION_DOWN) {
            resetSwipe();
            if (event.getPointerCount() == 1 && hasFocus() && density > 0f) {
                swipeTracking = true;
                swipePointerId = event.getPointerId(0);
                swipeDownX = event.getX();
                swipeDownY = event.getY();
                swipeDownTime = event.getEventTime();
                swipeScrollingUp = maxScrollY() > 0 && getScrollY() > 0;
                swipeSelStart = getSelectionStart();
                swipeSelEnd = getSelectionEnd();
                swipeStartsOnSelection = selectionClaims(swipeDownX, swipeDownY);
                swipeTextOwned = swipeStartsOnSelection ? 1 : 0;
                swipeVelocity = VelocityTracker.obtain();
                swipeVelocity.addMovement(event);
            }
            return false;
        }
        if (swipeDismissed) {
            if (masked == MotionEvent.ACTION_UP || masked == MotionEvent.ACTION_CANCEL) resetSwipe();
            return true;
        }
        if (!swipeTracking) return false;
        if (masked == MotionEvent.ACTION_CANCEL || masked == MotionEvent.ACTION_POINTER_DOWN) {
            resetSwipe();
            return false;
        }
        if (masked != MotionEvent.ACTION_MOVE && masked != MotionEvent.ACTION_UP) return false;
        int index = event.findPointerIndex(swipePointerId);
        if (index < 0 || density <= 0f) {
            resetSwipe();
            return false;
        }
        if (swipeVelocity != null) swipeVelocity.addMovement(event);
        float dxPx = event.getX(index) - swipeDownX;
        float dyPx = event.getY(index) - swipeDownY;
        boolean textGestureBegan = hasSelection()
                && (getSelectionStart() != swipeSelStart || getSelectionEnd() != swipeSelEnd);
        double heldFor = Math.max(0.0, (event.getEventTime() - swipeDownTime) / 1000.0);
        if (swipeTextOwned == 0 && Math.hypot(dxPx, dyPx) >= SWIPE_DECISION_DP * density) {
            swipeTextOwned = (swipeStartsOnSelection || textGestureBegan || heldFor >= SWIPE_HOLD_SECONDS) ? 1 : -1;
        } else if (swipeTextOwned == -1 && textGestureBegan) {
            swipeTextOwned = 1;
        }
        if (swipeTextOwned != 1 && !swipeScrollingUp && hasFocus()) {
            float vyDp = 0f;
            if (swipeVelocity != null) {
                swipeVelocity.computeCurrentVelocity(1000);
                vyDp = swipeVelocity.getYVelocity(swipePointerId) / density;
            }
            float dxDp = dxPx / density;
            float dyDp = dyPx / density;
            float predictedYDp = dyDp + vyDp * SWIPE_PROJECT_SECONDS;
            if (shouldDismissKeyboard(dxDp, dyDp, predictedYDp)) {
                swipeDismissed = true;
                MotionEvent cancel = MotionEvent.obtain(event);
                cancel.setAction(MotionEvent.ACTION_CANCEL);
                super.onTouchEvent(cancel);
                cancel.recycle();
                ime.hideSoftInputFromWindow(getWindowToken(), 0);
                owner.editorDismiss(field);
                if (masked == MotionEvent.ACTION_UP) resetSwipe();
                return true;
            }
        }
        if (masked == MotionEvent.ACTION_UP) resetSwipe();
        return false;
    }

    private void emitEditorTap(float downX, float downY, int scrollX, int scrollY,
            long beganMs, long endedMs) {
        if (password()) return;
        if (field == 0 || holdIme || kind != 1 || !(density > 0f) || !Float.isFinite(density)) return;
        if (!Float.isFinite(downX) || !Float.isFinite(downY) || beganMs < 0L || endedMs < beganMs) return;
        Layout layout = getLayout();
        Editable text = getText();
        if (layout == null || text == null) return;
        int lineCount = layout.getLineCount();
        if (lineCount <= 0) return;
        int padLeft = getTotalPaddingLeft();
        int padTop = getTotalPaddingTop();
        int fieldW = getWidth() - padLeft - getTotalPaddingRight();
        int viewportH = getHeight() - padTop - getTotalPaddingBottom();
        if (fieldW <= 0 || viewportH <= 0) return;
        float localX = downX - padLeft;
        float localY = downY - padTop;
        float lx = localX + scrollX;
        float ly = localY + scrollY;
        if (!Float.isFinite(lx) || !Float.isFinite(ly)) return;
        int line = layout.getLineForVertical(Math.round(ly));
        if (line < 0) line = 0;
        else if (line >= lineCount) line = lineCount - 1;
        int utf16 = layout.getOffsetForHorizontal(line, lx);
        int utf8Offset = utf16ToUtf8(text, utf16);
        int lineTop = layout.getLineTop(line);
        int lineBottom = layout.getLineBottom(line);
        float lineHeight = Math.max(1f, (float) lineBottom - (float) lineTop);
        float visibleBottom = (float) scrollY + (float) viewportH;
        int lastLine = lineCount - 1;
        float lineCenterY = ((float) lineTop + (float) lineBottom) * 0.5f;
        float lastCenterY = ((float) layout.getLineTop(lastLine) + (float) layout.getLineBottom(lastLine)) * 0.5f;
        boolean onLastVisibleLine = line == lastLine
                || (float) lineBottom + lineHeight > visibleBottom + 1f
                || Math.abs(lastCenterY - lineCenterY) < lineHeight * 0.5f;
        float localXDp = localX / density;
        float localYDp = localY / density;
        float fieldWDp = fieldW / density;
        float viewportHDp = viewportH / density;
        if (!Float.isFinite(localXDp) || !Float.isFinite(localYDp)
                || !Float.isFinite(fieldWDp) || !Float.isFinite(viewportHDp)) {
            return;
        }
        ByteBuffer payload = header(40)
                .putFloat(localXDp)
                .putFloat(localYDp)
                .putFloat(fieldWDp)
                .putFloat(viewportHDp)
                .putLong(beganMs)
                .putLong(endedMs)
                .putInt(utf8Offset)
                .putInt(onLastVisibleLine ? TAP_FLAG_LAST_VISIBLE_LINE : 0);
        owner.editorEvent(EV_EDITOR_TAP, 0, 0, payload.array());
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        if (holdIme) {
            tapTracking = false;
            return false;
        }
        int masked = event.getActionMasked();
        boolean wasScrollMoved = scrollMoved;
        boolean emitTap = false;
        long tapEndedMs = 0L;
        if (masked == MotionEvent.ACTION_DOWN) {
            tapTracking = kind == 1 && !password() && field != 0 && density > 0f && Float.isFinite(density)
                    && event.getPointerCount() == 1
                    && event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER;
            if (tapTracking) {
                tapPointerId = event.getPointerId(0);
                tapDownX = event.getX();
                tapDownY = event.getY();
                tapDownScrollX = getScrollX();
                tapDownScrollY = getScrollY();
                tapDownTime = event.getEventTime();
                tapField = field;
                tapRevision = revision;
            }
        } else if (masked == MotionEvent.ACTION_MOVE) {
            if (tapTracking && (event.getPointerCount() != 1
                    || event.getPointerId(0) != tapPointerId
                    || event.getToolType(0) != MotionEvent.TOOL_TYPE_FINGER
                    || getScrollX() != tapDownScrollX
                    || getScrollY() != tapDownScrollY
                    || !(Math.hypot(event.getX() - tapDownX, event.getY() - tapDownY) <= TAP_SLOP_DP * density))) {
                tapTracking = false;
            }
        } else if (masked == MotionEvent.ACTION_UP) {
            if (tapTracking) {
                tapEndedMs = event.getEventTime();
                long dur = tapEndedMs - tapDownTime;
                emitTap = !wasScrollMoved && kind == 1 && !password() && field != 0
                        && field == tapField && revision == tapRevision
                        && event.getPointerCount() == 1
                        && event.getPointerId(0) == tapPointerId
                        && event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER
                        && getScrollX() == tapDownScrollX
                        && getScrollY() == tapDownScrollY
                        && tapDownTime >= 0L && tapEndedMs >= tapDownTime
                        && dur < TAP_MAX_DURATION_MS
                        && dur < ViewConfiguration.getLongPressTimeout()
                        && Math.hypot(event.getX() - tapDownX, event.getY() - tapDownY) <= TAP_SLOP_DP * density;
                tapTracking = false;
            }
        } else if (masked == MotionEvent.ACTION_POINTER_DOWN
                || masked == MotionEvent.ACTION_POINTER_UP
                || masked == MotionEvent.ACTION_CANCEL) {
            tapTracking = false;
        }
        boolean cancelScrollUp = false;
        int flingVy = 0;
        if (followCaretEnabled && kind == 1) {
            if (masked == MotionEvent.ACTION_DOWN) {
                stopScrollMotion();
                resetScrollVelocity();
                scrollDownY = event.getY();
                scrollDownScrollY = getScrollY();
                scrollHadSelection = hasSelection();
                scrollMoved = false;
                scrollTouchActive = true;
                if (event.getPointerCount() == 1 && maxScrollY() > 0) {
                    scrollPointerId = event.getPointerId(0);
                    scrollVelocity = VelocityTracker.obtain();
                    scrollVelocity.addMovement(event);
                }
            } else if (masked == MotionEvent.ACTION_MOVE) {
                if (scrollVelocity != null) scrollVelocity.addMovement(event);
                if (scrollTouchActive && Math.abs(event.getY() - scrollDownY) > touchSlop && maxScrollY() > 0) {
                    pinsToEnd = false;
                    followsCaret = false;
                    scrollTouchActive = false;
                }
            } else if (masked == MotionEvent.ACTION_POINTER_DOWN) {
                resetScrollVelocity();
            } else if (masked == MotionEvent.ACTION_UP) {
                cancelScrollUp = scrollMoved && !scrollHadSelection && !hasSelection();
                if (cancelScrollUp && scrollVelocity != null && event.findPointerIndex(scrollPointerId) >= 0) {
                    scrollVelocity.computeCurrentVelocity(1000, maxFlingVelocity);
                    float vy = scrollVelocity.getYVelocity(scrollPointerId);
                    if (Math.abs(vy) >= minFlingVelocity) flingVy = Math.round(-vy);
                }
                resetScrollVelocity();
                scrollTouchActive = false;
                scrollMoved = false;
            } else if (masked == MotionEvent.ACTION_CANCEL) {
                resetScrollVelocity();
                scrollTouchActive = false;
                scrollMoved = false;
            }
        }
        if (swipeDismiss && kind == 1 && handleSwipeDismiss(event)) {
            tapTracking = false;
            resetScrollVelocity();
            stopScrollMotion();
            scrollTouchActive = false;
            scrollMoved = false;
            return true;
        }
        if (cancelScrollUp) {
            tapTracking = false;
            // Match a scrollable text field: lifting after a vertical scroll keeps the caret put.
            MotionEvent cancel = MotionEvent.obtain(event);
            cancel.setAction(MotionEvent.ACTION_CANCEL);
            super.onTouchEvent(cancel);
            cancel.recycle();
            if (flingVy != 0) {
                int maxScroll = maxScrollY();
                int curY = getScrollY();
                if (maxScroll > 0 && ((flingVy < 0 && curY > 0) || (flingVy > 0 && curY < maxScroll))) {
                    flingScroller.fling(0, curY, 0, flingVy, 0, 0, 0, maxScroll);
                    postInvalidateOnAnimation();
                }
            }
            return true;
        }
        boolean handled = super.onTouchEvent(event);
        if (followCaretEnabled && kind == 1 && masked == MotionEvent.ACTION_MOVE
                && getScrollY() != scrollDownScrollY) {
            if (!scrollMoved && !scrollHadSelection && !hasSelection() && event.getPointerCount() == 1) {
                // Match Compose verticalScroll: consume touchSlop before scrolling instead of jumping by it.
                float rawDy = scrollDownY - event.getY();
                if (Math.abs(rawDy) >= touchSlop) {
                    float overSlop = rawDy > 0f ? rawDy - touchSlop : rawDy + touchSlop;
                    int targetY = Math.max(0, Math.min(maxScrollY(), scrollDownScrollY + Math.round(overSlop)));
                    if (targetY != getScrollY()) applyScrollY(targetY);
                }
            }
            scrollMoved = true;
            pinsToEnd = false;
            followsCaret = false;
        }
        if (tapTracking && (scrollMoved || getScrollX() != tapDownScrollX || getScrollY() != tapDownScrollY)) {
            tapTracking = false;
        }
        if (emitTap && !holdIme && !password() && field == tapField && revision == tapRevision && !hasSelection()) {
            emitEditorTap(tapDownX, tapDownY, tapDownScrollX, tapDownScrollY, tapDownTime, tapEndedMs);
        }
        return handled;
    }

    @Override public InputConnection onCreateInputConnection(EditorInfo info) {
        InputConnection connection = super.onCreateInputConnection(info);
        // TextView adds NO_ENTER_ACTION for every multiline input.
        if (action != 3) info.imeOptions &= ~EditorInfo.IME_FLAG_NO_ENTER_ACTION;
        return connection;
    }

    // Gboard may still have edits in transit when Android delivers a tap
    // or Ctrl+Enter. Keep the action behind a short burst of edits.
    private long lastEdit;
    private final ArrayDeque<Runnable> pending = new ArrayDeque<>();

    void afterTyping(Runnable action) {
        if (pending.isEmpty()) {
            long elapsed = android.os.SystemClock.uptimeMillis() - lastEdit;
            long delay = ViewConfiguration.getTapTimeout() - elapsed;
            if (field == 0 || delay <= 0) {
                action.run();
                return;
            }
            postDelayed(() -> {
                while (!pending.isEmpty()) pending.removeFirst().run();
            }, delay);
        }
        pending.addLast(action);
    }

    private void submit(boolean commandReturn) {
        if (holdIme) return;
        long id = field, version = revision;
        afterTyping(() -> {
            if (isAttachedToWindow() && !holdIme && field == id && revision == version) submitCurrent(commandReturn);
        });
    }

    private void submitCurrent(boolean commandReturn) {
        if (holdIme) return;
        publish();
        int sentAction = commandReturn && action == 2 && forwardArrows ? 3 : action;
        owner.editorEvent(261, sentAction, 0, header(0).array());
        if (action == 1) owner.tab(false);
        if (action == 0) ime.hideSoftInputFromWindow(getWindowToken(), 0);
    }

    @Override public boolean onKeyDown(int code, KeyEvent event) {
        if (code == KeyEvent.KEYCODE_ENTER || code == KeyEvent.KEYCODE_NUMPAD_ENTER) {
            if (holdIme) return true;
            boolean commandReturn = event.isCtrlPressed() || event.isMetaPressed();
            boolean shiftNewline = kind == 1 && event.isShiftPressed() && !commandReturn;
            if (!shiftNewline && (action != 3 || commandReturn)) {
                if (event.getRepeatCount() == 0) submit(commandReturn);
                return true;
            }
        }
        return super.onKeyDown(code, event);
    }

    private ByteBuffer header(int extra) {
        return ByteBuffer.allocate(16 + extra).order(ByteOrder.LITTLE_ENDIAN).putLong(field).putLong(revision);
    }

    @Override protected void onTextChanged(CharSequence text, int start, int before, int count) {
        super.onTextChanged(text, start, before, count);
        if (field != 0 && !updating) {
            if (holdIme) {
                heldDirty = true;
                return;
            }
            lastEdit = android.os.SystemClock.uptimeMillis();
            lastSpanText = null;
            if (followCaretEnabled && kind == 1) {
                stopFling();
                pinsToEnd = false;
                followsCaret = true;
            }
        }
        if (field != 0 && kind == 1 && !holdIme) requestLayout();
        publish();
    }

    @Override protected void onSelectionChanged(int start, int end) {
        super.onSelectionChanged(start, end);
        if (field != 0 && !updating && holdIme) {
            heldDirty = true;
            return;
        }
        if (field != 0 && !updating && followCaretEnabled && kind == 1 && hasFocus()) {
            if (!followsCaret) stopCaretSpring();
            Editable text = getText();
            int len = text != null ? text.length() : 0;
            if (start != len || end != len) pinsToEnd = false;
        }
        publish();
    }

    private void updatePaintVisibility() {
        boolean hidden = holdIme || imeSuspended || hidePaint;
        setCursorVisible(!hidden);
        setAlpha(hidden ? 0f : 1f);
    }

    boolean forwardsArrows() { return forwardArrows && !holdIme; }
    boolean smoothsImeStep() { return smoothImeStep && !holdIme && field != 0; }

    private void setHoldIme(boolean hold) {
        if (holdIme == hold) return;
        holdIme = hold;
        if (hold) {
            tapTracking = false;
            resetSwipe();
            resetScrollVelocity();
            stopScrollMotion();
            scrollTouchActive = false;
            scrollMoved = false;
            if (activeActionMode != null) {
                activeActionMode.finish();
                activeActionMode = null;
            }
            clearDrawn();
        }
        updatePaintVisibility();
        if (!hold) armPreDraw();
        invalidate();
    }

    // Visually hide text, hint, and caret while keeping focus, InputConnection,
    // showSoftInput, edits, submits, and touches active.
    private void setHidePaint(boolean hide) {
        if (hidePaint == hide) return;
        hidePaint = hide;
        if (hide) {
            if (activeActionMode != null) {
                activeActionMode.finish();
                activeActionMode = null;
            }
            clearDrawn();
        }
        updatePaintVisibility();
        if (!hide) armPreDraw();
        invalidate();
    }

    // Visually hand text painting back to the SurfaceView while the IME moves,
    // keeping focus and the live InputConnection active so typing is never lost.
    // Returns true when the caller must render a SurfaceView frame before hiding.
    boolean beginImeMove() {
        if (imeSuspendWanted) return false;
        imeSuspendWanted = true;
        cancelPendingDrawn();
        if (drawnField == 0) {
            if (!imeSuspended) {
                imeSuspended = true;
                updatePaintVisibility();
                invalidate();
            }
            return false;
        }
        clearDrawn();
        return true;
    }

    void commitImeMove(boolean moving) {
        if (moving) {
            if (!imeSuspendWanted || imeSuspended) return;
            if (activeActionMode != null) {
                activeActionMode.finish();
                activeActionMode = null;
            }
            imeSuspended = true;
            updatePaintVisibility();
            invalidate();
            return;
        }
        if (!imeSuspendWanted && !imeSuspended) return;
        imeSuspendWanted = false;
        imeSuspended = false;
        updatePaintVisibility();
        armPreDraw();
        invalidate();
    }

    long fieldId() { return field; }
    boolean password() { return kind == 2; }

    private void publish() {
        if (field == 0 || updating || holdIme || getSelectionStart() < 0 || getSelectionEnd() < 0) return;
        String text = getText().toString();
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        int anchor = text.substring(0, getSelectionStart()).getBytes(StandardCharsets.UTF_8).length;
        int caret = text.substring(0, getSelectionEnd()).getBytes(StandardCharsets.UTF_8).length;
        owner.editorEvent(260, anchor, caret, header(bytes.length).put(bytes).array());
    }

    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        super.onLayout(changed, l, t, r, b);
        if (field != 0 && !holdIme && !hidePaint && !imeSuspendWanted && drawnField != field) {
            armPreDraw();
            invalidate();
        }
        if (field == 0 || holdIme || kind != 1 || getLayout() == null) return;
        if (followCaretEnabled) applyCaretFollow();
        int height = Math.round(16 * getLayout().getHeight() / density) + 128;
        if (height == lastHeight) return;
        lastHeight = height;
        owner.editorEvent(262, height, 0, header(0).array());
    }

    private void configure(int face, float size, float line, Typeface font) {
        int type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT;
        if (kind == 1) {
            type |= InputType.TYPE_TEXT_FLAG_MULTI_LINE;
            if (!noCapSentences) type |= InputType.TYPE_TEXT_FLAG_CAP_SENTENCES;
        }
        if (kind == 2) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD;
        if (kind == 3) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
        if (kind == 4) type = InputType.TYPE_CLASS_NUMBER;
        if (kind == 5) type = InputType.TYPE_CLASS_TEXT;
        if (kind == 6) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS;
        if (kind == 7) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_FILTER;
        if (kind == 8) type = InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL;
        if (kind == 9) type = InputType.TYPE_CLASS_PHONE;
        setSingleLine(kind != 1);
        setInputType(type);
        int[] actions = { EditorInfo.IME_ACTION_DONE, EditorInfo.IME_ACTION_NEXT,
                EditorInfo.IME_ACTION_SEND, EditorInfo.IME_ACTION_NONE,
                EditorInfo.IME_ACTION_SEARCH, EditorInfo.IME_ACTION_GO };
        setImeOptions(actions[action] | EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        setGravity(Gravity.START | (kind == 1 ? Gravity.TOP : Gravity.CENTER_VERTICAL));
        int[] weights = {400, 500, 600, 700, 400, 300, 400};
        Typeface base = face == 4 || face == 6 ? Typeface.MONOSPACE : Typeface.SANS_SERIF;
        setTypeface(font != null ? font : Typeface.create(base, face < weights.length ? weights[face] : 400, false));
        setTextSize(TypedValue.COMPLEX_UNIT_PX, size);
        setLineHeight(Math.round(line));
        lastFace = face;
        lastSize = size;
        lastLine = line;
    }

    private void applyImeFollow(boolean hold, boolean fieldChanged, boolean showWhileHeld,
            int mode, float fraction) {
        if (fieldChanged) {
            hideImeWhileHeld = false;
            boolean wantShown = mode == IME_FOLLOW_FINISH_SHOWN
                    || (mode != IME_FOLLOW_FINISH_HIDDEN && mode != IME_FOLLOW_HIDE_WHILE_HELD
                            && (!hold || showWhileHeld));
            owner.releaseImeFollow(wantShown);
        }
        if (!hold) {
            hideImeWhileHeld = false;
            if (mode == IME_FOLLOW_FINISH_HIDDEN) {
                owner.releaseImeFollow(false);
            } else if (mode == IME_FOLLOW_FINISH_SHOWN) {
                owner.releaseImeFollow(true);
            } else {
                owner.cancelImeFollow();
            }
            return;
        }
        if (mode == IME_FOLLOW_DRIVE) {
            hideImeWhileHeld = false;
            owner.followIme(fraction);
        } else if (mode == IME_FOLLOW_FINISH_HIDDEN) {
            hideImeWhileHeld = false;
            owner.releaseImeFollow(false);
        } else if (mode == IME_FOLLOW_FINISH_SHOWN) {
            hideImeWhileHeld = false;
            owner.releaseImeFollow(true);
        } else if (mode == IME_FOLLOW_HIDE_WHILE_HELD) {
            owner.releaseImeFollow(false);
            if (!hideImeWhileHeld) {
                hideImeWhileHeld = true;
                if (!owner.hideIme()) {
                    android.os.IBinder token = getWindowToken();
                    if (token != null) ime.hideSoftInputFromWindow(token, 0);
                }
            }
        } else {
            hideImeWhileHeld = false;
            owner.cancelImeFollow();
        }
    }

    void sync(byte[] bytes, float scale, Typeface font, Typeface mediumFont) {
        if (bytes == null) {
            hideImeWhileHeld = false;
            owner.releaseImeFollow(false);
            if (field == 0) return;
            field = 0;
            clearDrawn();
            setHoldIme(false);
            setHidePaint(false);
            heldDirty = false;
            noCapSentences = false;
            showImeWhileHeld = false;
            forwardArrows = false;
            swipeDismiss = false;
            followCaretEnabled = false;
            smoothImeStep = false;
            followsCaret = false;
            pinsToEnd = false;
            scrollTouchActive = false;
            scrollMoved = false;
            lastMaxScrollY = -1;
            resetScrollVelocity();
            stopScrollMotion();
            tapTracking = false;
            resetSwipe();
            if (topInsetPx != 0) {
                topInsetPx = 0;
                setPadding(0, 0, 0, 0);
            }
            bgColor = 0;
            ownedSpans.clear();
            lastSpans = EMPTY_SPANS;
            lastSpanText = null;
            lastMediumFont = null;
            ime.hideSoftInputFromWindow(getWindowToken(), 0);
            setVisibility(GONE);
            setText("");
            owner.requestFocus();
            return;
        }
        if (bytes.length < HEADER_BYTES) {
            hideImeWhileHeld = false;
            owner.cancelImeFollow();
            return;
        }
        density = scale;
        ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        long id = data.getLong(), version = data.getLong();
        int anchor = data.getInt(), caret = data.getInt();
        int x = px(data), y = px(data), w = px(data), h = px(data);
        int clipX = px(data), clipY = px(data);
        int clipW = px(data), clipH = px(data);
        float size = data.getFloat() * scale, line = data.getFloat() * scale;
        int color = data.getInt() | 0xff000000, face = data.getInt();
        int keyboard = data.getInt(), actionWord = data.getInt();
        boolean hasTopInset = (actionWord & ACTION_TOP_INSET) != 0;
        boolean hasImeFollow = (actionWord & ACTION_IME_FOLLOW) != 0;
        boolean hasBgRgb = (actionWord & ACTION_BG_RGB) != 0;
        int tailBytes = (hasTopInset ? 4 : 0) + (hasImeFollow ? 4 : 0) + (hasBgRgb ? 4 : 0);
        if (bytes.length < HEADER_BYTES + tailBytes) {
            hideImeWhileHeld = false;
            owner.cancelImeFollow();
            return;
        }
        int tailAt = bytes.length - tailBytes;
        int nextTopInset = 0;
        if (hasTopInset) {
            if (keyboard == 1) {
                float insetDp = data.getFloat(tailAt);
                if (Float.isFinite(insetDp) && insetDp > 0f) {
                    nextTopInset = Math.round(insetDp * scale);
                }
            }
            tailAt += 4;
        }
        int imeFollowMode = IME_FOLLOW_NONE;
        float imeFollowFraction = 0f;
        if (hasImeFollow) {
            int followWord = data.getInt(tailAt);
            if ((followWord & IME_FOLLOW_RESERVED_MASK) == 0) {
                int rawMode = followWord & 0xff;
                int rawFrac = (followWord >>> 16) & 0xffff;
                if (rawMode == IME_FOLLOW_DRIVE) {
                    if (rawFrac > IME_FOLLOW_SCALE) rawFrac = IME_FOLLOW_SCALE;
                    imeFollowMode = rawMode;
                    imeFollowFraction = rawFrac / (float) IME_FOLLOW_SCALE;
                } else if (rawMode >= IME_FOLLOW_FINISH_HIDDEN
                        && rawMode <= IME_FOLLOW_HIDE_WHILE_HELD
                        && rawFrac == 0) {
                    imeFollowMode = rawMode;
                }
            }
            tailAt += 4;
        }
        int nextBgColor = hasBgRgb ? (data.getInt(tailAt) | 0xff000000) : 0;
        int viewY = y - nextTopInset;
        int viewH = h + nextTopInset;
        int left = clipX - x, top = clipY - viewY;
        int enter = actionWord & ACTION_MASK;
        boolean hold = (actionWord & ACTION_HOLD_IME) != 0;
        boolean hide = (actionWord & ACTION_HIDE_PAINT) != 0;
        boolean noCaps = (actionWord & ACTION_NO_CAP_SENTENCES) != 0;
        boolean showWhileHeld = (actionWord & ACTION_SHOW_IME_WHILE_HELD) != 0;
        forwardArrows = (actionWord & ACTION_FORWARD_ARROWS) != 0;
        swipeDismiss = keyboard == 1 && (actionWord & ACTION_SWIPE_DISMISS) != 0;
        followCaretEnabled = keyboard == 1 && (actionWord & ACTION_FOLLOW_CARET) != 0;
        smoothImeStep = keyboard == 1 && (actionWord & ACTION_SMOOTH_IME_STEP) != 0;
        if (field != id || keyboard != 1) tapTracking = false;
        if (!swipeDismiss) resetSwipe();
        if (!followCaretEnabled) {
            followsCaret = false;
            pinsToEnd = false;
            scrollTouchActive = false;
            scrollMoved = false;
            lastMaxScrollY = -1;
            resetScrollVelocity();
            stopScrollMotion();
        }
        boolean wasHeld = holdIme;
        long activeDrawn = drawnField != 0 ? drawnField : pendingDrawnField;
        if (activeDrawn != 0 && (activeDrawn != id || (!hold && (clipW <= 0 || clipH <= 0)))) {
            clearDrawn();
        }
        if (imeSuspendWanted && !imeSuspended && field != id) {
            imeSuspended = true;
            updatePaintVisibility();
        }
        if (hold) {
            setClipBounds(EMPTY_CLIP);
        } else {
            if (topInsetPx != nextTopInset) {
                topInsetPx = nextTopInset;
                setPadding(0, topInsetPx, 0, 0);
            }
            setClipBounds(new Rect(left, top, left + clipW, top + clipH));
            FrameLayout.LayoutParams params = (FrameLayout.LayoutParams)getLayoutParams();
            if (params.width != w || params.height != viewH) {
                params.width = w;
                params.height = viewH;
                setLayoutParams(params);
            } else if ((getX() != x || getY() != viewY) && !isLayoutRequested()) {
                // Recompute the window's transparent region over the SurfaceView.
                requestLayout();
            }
            setX(x);
            setY(viewY);
        }
        setHoldIme(hold);
        setHidePaint(hide);
        if (getCurrentTextColor() != color) setTextColor(color);
        int hintColor = data.getInt() | 0xff000000, length = data.getInt();
        int caretColor = data.getInt();
        int spanCount = data.getInt();
        int bodyLen = bytes.length - HEADER_BYTES - tailBytes;
        if (length < 0 || length > bodyLen || spanCount < 0 || spanCount > (bodyLen - length) / SPAN_BYTES) {
            hideImeWhileHeld = false;
            owner.cancelImeFollow();
            return;
        }
        if (bgColor != nextBgColor) {
            bgColor = nextBgColor;
            invalidate();
        }
        int spanBytes = spanCount * SPAN_BYTES;
        int valueStart = HEADER_BYTES + length;
        int valueLen = bodyLen - length - spanBytes;
        int spansStart = valueStart + valueLen;
        String hint = new String(bytes, HEADER_BYTES, length, StandardCharsets.UTF_8);
        if (getCurrentHintTextColor() != hintColor) setHintTextColor(hintColor);
        if (!android.text.TextUtils.equals(getHint(), hint)) setHint(hint);
        if (caretColor != lastCaret && Build.VERSION.SDK_INT >= 29) {
            Drawable cursor = tintDrawable(getTextCursorDrawable(), caretColor);
            if (cursor != null) setTextCursorDrawable(cursor);
            setHighlightColor(caretColor == 0 ? defaultHighlightColor : ((caretColor & 0x00ffffff) | 0x66000000));
            Drawable handle = tintDrawable(getTextSelectHandle(), caretColor);
            if (handle != null) setTextSelectHandle(handle);
            Drawable handleLeft = tintDrawable(getTextSelectHandleLeft(), caretColor);
            if (handleLeft != null) setTextSelectHandleLeft(handleLeft);
            Drawable handleRight = tintDrawable(getTextSelectHandleRight(), caretColor);
            if (handleRight != null) setTextSelectHandleRight(handleRight);
            lastCaret = caretColor;
        }
        boolean wantShowWhileHeld = hold && showWhileHeld && imeFollowMode != IME_FOLLOW_HIDE_WHILE_HELD;
        boolean requestHeldIme = wantShowWhileHeld && !showImeWhileHeld;
        showImeWhileHeld = wantShowWhileHeld;
        applyImeFollow(hold, field != id, showWhileHeld, imeFollowMode, imeFollowFraction);
        boolean changed = field != id || keyboard != kind || action != enter || noCapSentences != noCaps;
        boolean restore = wasHeld && !hold && heldDirty;
        // An echo, even one several frames old, must never reset the live Editable.
        if (!changed && !restore && revision == version) {
            boolean fontChanged = face != lastFace || size != lastSize || line != lastLine;
            if (fontChanged) {
                configure(face, size, line, font);
                if (hold || imeSuspended || hide) setCursorVisible(false);
            }
            if (requestHeldIme) {
                if (getVisibility() != VISIBLE) setVisibility(VISIBLE);
                if (!hasFocus()) requestFocus();
                post(() -> {
                    if (hasFocus() && field == id && !hideImeWhileHeld) ime.showSoftInput(this, 0);
                });
            }
            if (spanCount == 0 && ownedSpans.isEmpty()) return;
            Editable live = getText();
            if (live == null) return;
            String value = new String(bytes, valueStart, valueLen, StandardCharsets.UTF_8);
            if (!value.equals(live.toString())) return;
            if (!fontChanged && mediumFont == lastMediumFont && value.equals(lastSpanText)
                    && sameSpanBytes(bytes, spansStart, spanBytes)) {
                return;
            }
            applySpans(data, bytes, valueStart, valueLen, spansStart, spanCount, value, face, mediumFont);
            return;
        }
        updating = true;
        field = id;
        revision = version;
        kind = keyboard;
        action = enter;
        noCapSentences = noCaps;
        heldDirty = false;
        BaseInputConnection.removeComposingSpans(getText());
        configure(face, size, line, font);
        if (hold || imeSuspended || hide) setCursorVisible(false);
        ownedSpans.clear();
        lastSpans = EMPTY_SPANS;
        lastSpanText = null;
        lastMediumFont = null;
        String value = new String(bytes, valueStart, valueLen, StandardCharsets.UTF_8);
        setText(value);
        int selAnchor = utf8ToUtf16(bytes, valueStart, valueLen, anchor, value.length());
        int selCaret = utf8ToUtf16(bytes, valueStart, valueLen, caret, value.length());
        setSelection(selAnchor, selCaret);
        stopScrollMotion();
        lastMaxScrollY = -1;
        pinsToEnd = followCaretEnabled && selAnchor == value.length() && selCaret == value.length();
        followsCaret = false;
        if (spanCount > 0) {
            applySpans(data, bytes, valueStart, valueLen, spansStart, spanCount, value, face, mediumFont);
        }
        lastHeight = 0;
        setVisibility(VISIBLE);
        armPreDraw();
        requestFocus();
        updating = false;
        ime.restartInput(this);
        if ((changed && (!hold || wantShowWhileHeld)) || requestHeldIme) post(() -> {
            if (hasFocus() && field == id && !hideImeWhileHeld) ime.showSoftInput(this, 0);
        });
    }

    private boolean sameSpanBytes(byte[] bytes, int start, int len) {
        if (lastSpans.length != len) return false;
        for (int i = 0; i < len; i++) {
            if (lastSpans[i] != bytes[start + i]) return false;
        }
        return true;
    }

    private void applySpans(ByteBuffer data, byte[] bytes, int valueStart, int valueLen,
            int spansStart, int spanCount, String value, int face, Typeface mediumFont) {
        Editable editable = getText();
        if (editable == null) return;
        boolean prevUpdating = updating;
        updating = true;
        try {
            // Remove only spans created by BloodEditor so IME composing spans stay intact.
            for (int i = 0; i < ownedSpans.size(); i++) {
                editable.removeSpan(ownedSpans.get(i));
            }
            ownedSpans.clear();
            int maxChars = editable.length();
            Typeface medium = null;
            for (int i = 0; i < spanCount; i++) {
                int at = spansStart + i * SPAN_BYTES;
                int rawStart = data.getInt(at);
                int rawEnd = data.getInt(at + 4);
                int rgb = data.getInt(at + 8);
                int flags = data.getInt(at + 12);
                int sByte = rawStart < 0 ? valueLen : Math.min(rawStart, valueLen);
                int eByte = rawEnd < 0 ? valueLen : Math.min(rawEnd, valueLen);
                if (sByte >= eByte) continue;
                int s = utf8ToUtf16(bytes, valueStart, valueLen, sByte, maxChars);
                int e = utf8ToUtf16(bytes, valueStart, valueLen, eByte, maxChars);
                if (s >= e) continue;
                Object fg = new ForegroundColorSpan(rgb | 0xff000000);
                editable.setSpan(fg, s, e, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                ownedSpans.add(fg);
                if ((flags & SPAN_MEDIUM) != 0) {
                    if (medium == null) {
                        if (mediumFont != null && face != 4 && face != 6) {
                            medium = mediumFont;
                        } else {
                            Typeface base = getTypeface();
                            medium = Typeface.create(base != null ? base : Typeface.SANS_SERIF, 500, false);
                        }
                    }
                    Object tf = new TypefaceSpan(medium);
                    editable.setSpan(tf, s, e, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                    ownedSpans.add(tf);
                }
            }
            int spanBytes = spanCount * SPAN_BYTES;
            lastSpans = spanBytes == 0 ? EMPTY_SPANS : Arrays.copyOfRange(bytes, spansStart, spansStart + spanBytes);
            lastSpanText = value;
            lastMediumFont = mediumFont;
        } finally {
            updating = prevUpdating;
        }
    }

    private static int utf8ToUtf16(byte[] bytes, int base, int len, int offset, int maxChars) {
        if (offset <= 0) return 0;
        int limit = Math.min(offset, len);
        while (limit > 0 && limit < len && (bytes[base + limit] & 0xc0) == 0x80) {
            limit--;
        }
        int chars = 0;
        int i = 0;
        while (i < limit && chars < maxChars) {
            int b = bytes[base + i] & 0xff;
            if (b < 0x80) {
                i += 1;
                chars += 1;
            } else if ((b & 0xe0) == 0xc0) {
                i += 2;
                chars += 1;
            } else if ((b & 0xf0) == 0xe0) {
                i += 3;
                chars += 1;
            } else if ((b & 0xf8) == 0xf0) {
                i += 4;
                chars += 2;
            } else {
                i += 1;
                chars += 1;
            }
        }
        return Math.min(chars, maxChars);
    }

    private static Drawable tintDrawable(Drawable drawable, int color) {
        if (drawable == null) return null;
        Drawable copy = drawable.mutate();
        if (color == 0) copy.setTintList(null);
        else copy.setTint(color);
        return copy;
    }

    private static int utf16ToUtf8(CharSequence text, int offset) {
        if (text == null || offset <= 0) return 0;
        int len = text.length();
        int limit = Math.min(offset, len);
        if (limit > 0 && limit < len
                && Character.isHighSurrogate(text.charAt(limit - 1))
                && Character.isLowSurrogate(text.charAt(limit))) {
            limit--;
        }
        long bytes = 0L;
        int i = 0;
        while (i < limit) {
            char c = text.charAt(i);
            if (c < 0x80) {
                bytes += 1L;
                i += 1;
            } else if (c < 0x800) {
                bytes += 2L;
                i += 1;
            } else if (Character.isHighSurrogate(c) && i + 1 < limit
                    && Character.isLowSurrogate(text.charAt(i + 1))) {
                bytes += 4L;
                i += 2;
            } else if (Character.isSurrogate(c)) {
                // Matches String.getBytes(StandardCharsets.UTF_8) replacing an unpaired surrogate with '?'.
                bytes += 1L;
                i += 1;
            } else {
                bytes += 3L;
                i += 1;
            }
            if (bytes >= Integer.MAX_VALUE) return Integer.MAX_VALUE;
        }
        return (int) bytes;
    }

    private int px(ByteBuffer data) { return Math.round(data.getFloat() * density); }
}
