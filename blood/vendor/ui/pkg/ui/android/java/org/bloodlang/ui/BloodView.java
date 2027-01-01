package org.bloodlang.ui;

import android.content.Context;
import android.graphics.Insets;
import android.hardware.SensorManager;
import android.hardware.display.DisplayManager;
import android.view.Display;
import android.os.Build;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Parcelable;
import android.os.PerformanceHintManager;
import android.os.SystemClock;
import android.util.TypedValue;
import android.view.Choreographer;
import android.view.DisplayCutout;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.VelocityTracker;
import android.view.ViewConfiguration;
import android.view.WindowInsets;
import android.view.WindowInsetsAnimation;
import android.view.WindowInsetsAnimationControlListener;
import android.view.WindowInsetsAnimationController;
import android.view.WindowInsetsController;
import android.view.accessibility.AccessibilityManager;
import android.view.animation.LinearInterpolator;
import android.widget.FrameLayout;

import android.view.KeyEvent;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;

/** Load the application's Blood library before constructing this view. */
public final class BloodView extends FrameLayout implements SurfaceHolder.Callback, DisplayManager.DisplayListener {
    private static native long open(Context context, byte[] state, boolean encoded, boolean translucent);
    private static native android.graphics.Typeface typeface(long token, int face);
    private static native void close(long token);
    private static native boolean window(long token, Surface surface, int w, int h, float scale);
    private static native int event(long token, int kind, int mods, int a, int b, long ns,
            byte[] text, boolean[] surface, boolean reduced, boolean a11y);
    private static native byte[] takeAnnouncements(long token);
    final BloodEditor editor;
    private static native byte[] readerState(long token);
    private static native byte[] editorState(long token);
    private static native byte[] save(long token);
    private static native long lastFrameWaitNs(long token);
    private static native long nextWakeDelayNs(long token);
    private static native long frameRateHint(long token);

    private static final int TICK = 1, RESIZE = 2, MOVE = 3, DOWN = 4, UP = 5, SCROLL = 6;
    private static final int BLUR = 12, FOCUS = 13;
    private static final int EDGES = 257, PINCH = 259, IME = 268, DISPLAY_RATE = 272;
    private static final int FRAME = 1, SNAPSHOT = 4, DRAGGING = 16, BACK = 32, CAPTURE = 64;
    private static final int PREVIEW = 128, BACK_GESTURE = 267;
    private static final int BEGAN = 2, CHANGED = 3, ENDED = 5, CANCELLED = 6;
    private static final int PRECISE = 1 << 22;
    private static final int NON_FINGER = 1 << 23;
    private final Choreographer clock = Choreographer.getInstance();
    private final ViewConfiguration config;
    // OverScroller reads AnimationUtils.currentAnimationTimeMillis(), which falls
    // back to uptimeMillis() on the render thread and jitters with scheduling.
    private final FlingAxis horizontal = new FlingAxis(), vertical = new FlingAxis();
    private static final int STOP_FLING = CAPTURE; // SCROLL reply only
    private volatile Handler worker;
    private HandlerThread thread;
    private final Handler main = Handler.createAsync(android.os.Looper.getMainLooper());
    private volatile byte[] restored;
    // One gate per Surface. Only the render thread starts GPU work.
    private static final int LIVE = 0, BUSY = 1;
    private volatile boolean[] surfaceLive;
    private volatile float density;
    private volatile boolean visible, ready;
    private volatile boolean reduced;
    private static final long IME_SYNC_WAIT_MS = 12L;
    private boolean scheduled, inFlight, pending, imeAnimating;
    private boolean inFlightImeMoving;
    private long nextFrameId, inFlightId, inFlightStartNs;
    private CountDownLatch inFlightDone;
    private int[] inFlightInsetsSeq;
    private final Object insetsLock = new Object();
    private int insetsSeq;
    private int pendingEdgesFont;
    private long pendingEdgesNs;
    private byte[] pendingEdges;
    private boolean hasPendingIme;
    private int pendingImePhase, pendingImeHeight, pendingImeLow;
    private long pendingImeNs;
    private byte[] pendingImeUpper;
    private int imeAnimations;
    private final ImeFollower imeFollower = Build.VERSION.SDK_INT >= 30 ? new ImeFollower() : null;
    // Unanimated docked IME height step smoothing (0.5 < |step| <= 80 dp):
    // hold one frame, then settle on a 0.34 s critically damped spring.
    private static final float IME_STEP_MIN_DP = 0.5f;
    private static final float IME_STEP_MAX_DP = 80f;
    private static final double IME_STEP_DURATION_S = 0.34;
    private boolean imeStepActive, imeStepWaitFrame;
    private float imeStepHoldPx, imeStepVelPx, imeStepScale = 1f;
    private int lastEmittedImeHoldPx;
    private long imeStepLastNs;
    private long deferredNs, lastFrameNs, pendingVsyncNs;
    private final Runnable flushDeferred = () -> {
        long ns = deferredNs;
        if (ns == 0) return;
        deferredNs = 0;
        if (inFlight) {
            pending = true;
        } else if (visible && ready && worker != null) {
            if (drewThisVsync(System.nanoTime())) requestFrame();
            else drawFrame(ns);
        }
    };
    private static final long WAKE_UNREPORTED = -2L;
    private static final long WAKE_NONE = -1L;
    private static final long MAX_WAKE_DELAY_MS = 86_400_000L; // 24 h; avoids uptimeMillis overflow
    private long wakeScheduledAtMs;
    private final Runnable delayedWake = () -> {
        wakeScheduledAtMs = 0L;
        requestFrame();
    };
    private Boolean darkIcons;
    private WindowInsets edges;
    private int legacyStableLeft, legacyStableTop, legacyStableRight, legacyStableBottom;
    private int animations;
    // Only accessed by the render thread, including during save and detach.
    private long token;
    private boolean configured, dragging;
    private boolean[] configuredLive;

    public enum Blending { LINEAR, SRGB }
    public enum SurfaceMode { OPAQUE, TRANSLUCENT }
    private final Blending blending;
    private final SurfaceMode surfaceMode;

    public BloodView(Context context) {
        this(context, Blending.LINEAR);
    }

    public BloodView(Context context, Blending blending) {
        this(context, blending, SurfaceMode.OPAQUE);
    }

    public BloodView(Context context, Blending blending, SurfaceMode surfaceMode) {
        super(context);
        this.blending = blending;
        this.surfaceMode = surfaceMode;
        config = ViewConfiguration.get(context);
        SurfaceView canvas = new SurfaceView(context);
        if (surfaceMode == SurfaceMode.TRANSLUCENT) {
            canvas.setZOrderMediaOverlay(true);
            canvas.getHolder().setFormat(android.graphics.PixelFormat.TRANSLUCENT);
        }
        canvas.getHolder().addCallback(this);
        addView(canvas, LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT);
        reader = new BloodAccessibility(this);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        canvas.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        editor = new BloodEditor(this);
        editor.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        addView(editor, 1, 1);
        setFocusableInTouchMode(true);
        setDefaultFocusHighlightEnabled(false);
        if (Build.VERSION.SDK_INT >= 30) observeAnimations();
    }

    private void observeAnimations() {
        setWindowInsetsAnimationCallback(new WindowInsetsAnimation.Callback(
                WindowInsetsAnimation.Callback.DISPATCH_MODE_CONTINUE_ON_SUBTREE) {
            private WindowInsetsAnimation keyboard;
            private int low, high;

            private void reportKeyboard(WindowInsets current, int phase) {
                if (!ready || current == null) return;
                int nav = current.getInsets(WindowInsets.Type.navigationBars()).bottom;
                int ime = current.getInsets(WindowInsets.Type.ime()).bottom;
                int height = dp(Math.max(0, ime - nav));
                byte[] upper = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN)
                        .putInt(dp(Math.max(0, high - nav))).array();
                queueIme(phase, height, dp(Math.max(0, low - nav)), System.nanoTime(), upper);
            }

            private boolean isInstantImeAnimation(WindowInsetsAnimation animation) {
                long duration = animation.getDurationMillis();
                // Negative duration is a caller-controlled interactive animation.
                if (duration < 0L) return false;
                if (duration == 0L) return true;
                float scale = animatorDurationScale();
                return !android.animation.ValueAnimator.areAnimatorsEnabled()
                        || !Float.isFinite(scale) || scale <= 0f;
            }

            @Override public void onPrepare(WindowInsetsAnimation animation) {
                animations++;
                if ((animation.getTypeMask() & WindowInsets.Type.ime()) != 0) {
                    imeAnimations++;
                    cancelImeStep();
                    // Zero-duration and reduced-motion IME transitions snap instead
                    // of gliding; suspending BloodEditor drops the caret and resets
                    // its blink timer.
                    if (!isInstantImeAnimation(animation) && editor.beginImeMove()) {
                        // Schedule the handoff tick on the next vsync (or let a
                        // same-vsync onProgress drive it) so onPrepare never stacks
                        // a second buffer into the FIFO swapchain after doFrame.
                        requestFrame();
                    }
                }
            }
            @Override public WindowInsetsAnimation.Bounds onStart(WindowInsetsAnimation animation,
                    WindowInsetsAnimation.Bounds bounds) {
                if ((animation.getTypeMask() & WindowInsets.Type.ime()) != 0) {
                    keyboard = animation;
                    imeAnimating = true;
                    low = bounds.getLowerBound().bottom;
                    high = bounds.getUpperBound().bottom;
                    updateRate();
                }
                return bounds;
            }
            @Override public WindowInsets onProgress(WindowInsets current, List<WindowInsetsAnimation> running) {
                updateEdges(current);
                if (keyboard != null && running.contains(keyboard)) {
                    updateRate();
                    reportKeyboard(current, 1);
                    drawInsetsFrame(true);
                }
                return current;
            }
            @Override public void onEnd(WindowInsetsAnimation animation) {
                boolean isIme = (animation.getTypeMask() & WindowInsets.Type.ime()) != 0;
                boolean controlled = isIme && animation.getDurationMillis() < 0L;
                if (isIme && imeAnimations > 0) imeAnimations--;
                boolean wasKeyboard = keyboard == animation;
                if (wasKeyboard) {
                    keyboard = null;
                    imeAnimating = false;
                    updateRate();
                    reportKeyboard(getRootWindowInsets(), 0);
                }
                if (--animations == 0) updateEdges(getRootWindowInsets());
                if (controlled) resyncImeInsets();
                if (wasKeyboard || (isIme && imeAnimations == 0)) drawInsetsFrame(false);
            }
        });
    }
    private boolean isTouchExplorationEnabled() {
        AccessibilityManager am = getContext().getSystemService(AccessibilityManager.class);
        return am != null && am.isTouchExplorationEnabled();
    }

    private boolean isImeFollowing() {
        return Build.VERSION.SDK_INT >= 30 && imeFollower != null && imeFollower.isActive();
    }

    void followIme(float shownFraction) {
        if (Build.VERSION.SDK_INT < 30 || imeFollower == null) return;
        imeFollower.follow(shownFraction);
    }

    void releaseImeFollow(boolean shown) {
        if (Build.VERSION.SDK_INT < 30 || imeFollower == null) return;
        imeFollower.release(shown);
    }

    void cancelImeFollow() {
        if (Build.VERSION.SDK_INT < 30 || imeFollower == null) return;
        imeFollower.cancel();
    }

    boolean hideIme() {
        return Build.VERSION.SDK_INT >= 30 && ImeApi30.hide(this);
    }

    private static final class ImeApi30 {
        static boolean hide(android.view.View view) {
            WindowInsetsController controller = view.getWindowInsetsController();
            if (controller == null) return false;
            try {
                controller.hide(WindowInsets.Type.ime());
                return true;
            } catch (RuntimeException ignored) {
                return false;
            }
        }
    }

    private void resyncImeInsets() {
        if (!isAttachedToWindow() || worker == null) return;
        if (animations == 0 && !imeStepActive) updateEdges(getRootWindowInsets());
        requestApplyInsets();
        postOnAnimation(() -> {
            if (!isAttachedToWindow() || worker == null) return;
            if (animations == 0 && !imeStepActive) updateEdges(getRootWindowInsets());
            requestApplyInsets();
        });
    }

    /**
     * Drives one controlled IME insets animation at a time (API 30+).
     * Any pending or stale controller is finished immediately so the IME
     * cannot be locked out of subsequent show requests.
     */
    private final class ImeFollower {
        private WindowInsetsAnimationController controller;
        private CancellationSignal cancellation;
        private boolean requested;
        private boolean refused;
        private boolean orphanShown = true;
        private float fraction = 1f;
        private int generation;

        boolean isActive() {
            return requested || controller != null;
        }

        void follow(float rawFraction) {
            if (Build.VERSION.SDK_INT < 30 || !isAttachedToWindow() || !hasWindowFocus()
                    || isTouchExplorationEnabled()) {
                cancel();
                return;
            }
            fraction = clampFraction(rawFraction);
            if (controller != null) {
                apply(controller);
                return;
            }
            if (requested || refused) return;
            WindowInsetsController insetsController = getWindowInsetsController();
            if (insetsController == null) return;
            cancelImeStep();
            final int gen = ++generation;
            final CancellationSignal signal = new CancellationSignal();
            requested = true;
            cancellation = signal;
            WindowInsetsAnimationControlListener listener = new WindowInsetsAnimationControlListener() {
                @Override public void onReady(WindowInsetsAnimationController c, int types) {
                    if (c == null) return;
                    if (!requested || gen != generation || signal.isCanceled()
                            || !isAttachedToWindow() || !hasWindowFocus()
                            || isTouchExplorationEnabled()) {
                        boolean shown = (requested && gen == generation)
                                ? clampFraction(fraction) >= 0.5f : orphanShown;
                        if (gen == generation) reset();
                        finishSafely(c, shown);
                        resyncImeInsets();
                        return;
                    }
                    controller = c;
                    apply(c);
                }

                @Override public void onFinished(WindowInsetsAnimationController c) {
                    if (gen == generation && (controller == null || controller == c)) {
                        reset();
                    }
                    resyncImeInsets();
                }

                @Override public void onCancelled(WindowInsetsAnimationController c) {
                    if (gen == generation && (c == null || controller == null || controller == c)) {
                        boolean wasRequested = requested;
                        reset();
                        if (wasRequested && !signal.isCanceled()) refused = true;
                    }
                    resyncImeInsets();
                }
            };
            try {
                insetsController.controlWindowInsetsAnimation(
                        WindowInsets.Type.ime(), -1L, new LinearInterpolator(), signal, listener);
            } catch (RuntimeException ignored) {
                if (gen == generation) {
                    reset();
                    refused = true;
                }
            }
        }

        void release(boolean shown) {
            refused = false;
            WindowInsetsAnimationController current = controller;
            CancellationSignal pending = cancellation;
            if (current == null && !requested && pending == null) return;
            orphanShown = shown;
            generation++;
            reset();
            if (current != null) {
                end(current, shown);
            } else if (pending != null) {
                try {
                    pending.cancel();
                } catch (RuntimeException ignored) {
                }
            }
        }

        void cancel() {
            release(clampFraction(fraction) >= 0.5f);
        }

        private float clampFraction(float f) {
            if (Float.isNaN(f) || f <= 0f) return 0f;
            if (f >= 1f) return 1f;
            return f;
        }

        private void apply(WindowInsetsAnimationController c) {
            try {
                if (!c.isReady() || c.isFinished() || c.isCancelled()) return;
                float clamped = clampFraction(fraction);
                int hidden = c.getHiddenStateInsets().bottom;
                int shown = c.getShownStateInsets().bottom;
                int bottom = Math.max(0, hidden + Math.round((shown - hidden) * clamped));
                c.setInsetsAndAlpha(Insets.of(0, 0, 0, bottom), 1f, clamped);
            } catch (RuntimeException ignored) {
            }
        }

        private void end(WindowInsetsAnimationController c, boolean shown) {
            try {
                if (c.isReady() && !c.isFinished() && !c.isCancelled()) {
                    fraction = shown ? 1f : 0f;
                    apply(c);
                    c.finish(shown);
                }
            } catch (RuntimeException ignored) {
            }
            resyncImeInsets();
        }

        private void finishSafely(WindowInsetsAnimationController c, boolean shown) {
            try {
                if (c.isReady() && !c.isFinished() && !c.isCancelled()) {
                    c.finish(shown);
                }
            } catch (RuntimeException ignored) {
            }
        }

        private void reset() {
            controller = null;
            cancellation = null;
            requested = false;
        }
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        DisplayManager displays = getContext().getSystemService(DisplayManager.class);
        if (displays != null) {
            if (Build.VERSION.SDK_INT < 36 || !DisplayApi36.registerListener(displays, main, this)) {
                displays.registerDisplayListener(this, main);
            }
        }
        if (thread == null) {
            thread = new HandlerThread("BloodView");
            thread.start();
        }
        refreshRate();
        Context appContext = getContext().getApplicationContext();
        final int uiTid = android.os.Process.myTid();
        Handler owner = new Handler(thread.getLooper());
        owner.post(() -> {
            // Keep default priority during open() so native worker threads
            // spawned there do not inherit URGENT_DISPLAY and contend with
            // the render thread (including on quick reattach).
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_DEFAULT);
            try {
                token = open(getContext(), restored,
                        blending == Blending.SRGB, surfaceMode == SurfaceMode.TRANSLUCENT);
            } finally {
                android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY);
            }
            openHintSession(appContext, uiTid);
        });
        worker = owner;
        reduced = !android.animation.ValueAnimator.areAnimatorsEnabled();
        lastReportedCurrentMilliHz = 0;
        lastReportedPeakMilliHz = 0;
        reportDisplayRate(displayGrantedHz, displayPeakHz);
        lastFontScale = 0;
        reportTextScale();
        reader.attach();
        if (getRootView().findFocus() == null) requestFocus();
        applyIcons();
        requestApplyInsets();
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        surfaceLive = new boolean[] { true, false };
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
        density = getResources().getDisplayMetrics().density;
        float d = density;
        Surface surface = holder.getSurface();
        boolean[] live = surfaceLive;
        Handler owner = worker;
        ready = true;
        if (target != surface) {
            target = surface;
            voted = 0;
            votedCompatibility = Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
            lastReportedCurrentMilliHz = 0;
            lastReportedPeakMilliHz = 0;
            if (Build.VERSION.SDK_INT >= 37 && surface != null && surface.isValid()) {
                SurfaceApi37.disableProducerThrottling(surface);
            }
        }
        refreshRate();
        updateRate();
        owner.post(() -> {
            cancelTouch(System.nanoTime());
            synchronized (live) {
                if (!live[LIVE]) return;
                live[BUSY] = true;
            }
            try {
                configured = window(token, surface, w, h, d);
            } finally {
                finishGpuWork(live);
            }
            configuredLive = configured ? live : null;
            if (!configured) {
                post(() -> { if (worker == owner) ready = false; });
                return;
            }
            callEvent(owner, RESIZE, 0, Math.round(16 * w / d), Math.round(16 * h / d),
                    System.nanoTime(), null, null);
        });
        accessChanged();
        cancelImeStep();
        resetEdges();
        updateEdges(getRootWindowInsets());
        requestFrame();
    }

    private static void finishGpuWork(boolean[] live) {
        synchronized (live) {
            live[BUSY] = false;
            live.notifyAll();
        }
    }

    // Prevent new work, then give an in-flight call a bounded time to finish.
    // The worker retains its ANativeWindow and renderer until that call returns.
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        ready = false;
        stopFrames();
        target = null;
        voted = 0;
        votedCompatibility = Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
        synchronized (surfaceLive) {
            surfaceLive[LIVE] = false;
            long end = android.os.SystemClock.uptimeMillis() + 400;
            while (surfaceLive[BUSY]) {
                long remaining = end - android.os.SystemClock.uptimeMillis();
                if (remaining <= 0) break;
                try {
                    surfaceLive.wait(remaining);
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
        }
        Handler owner = worker;
        if (owner == null) return;
        owner.post(() -> {
            cancelReaderFlush(owner);
            window(token, null, 0, 0, 0);
            configured = false;
            configuredLive = null;
        });
    }

    private void snapshot() {
        if (token != 0) restored = save(token);
    }

    @Override protected Parcelable onSaveInstanceState() {
        if (worker != null) {
            CountDownLatch saved = new CountDownLatch(1);
            worker.post(() -> {
                snapshot();
                saved.countDown();
            });
            // Give an idle app one frame to save; otherwise use the last snapshot.
            try {
                saved.await(16, TimeUnit.MILLISECONDS);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            }
        }
        Bundle state = new Bundle();
        state.putParcelable("view", super.onSaveInstanceState());
        state.putByteArray("snapshot", restored);
        return state;
    }

    @Override protected void onRestoreInstanceState(Parcelable parcel) {
        Bundle state = (Bundle)parcel;
        restored = state.getByteArray("snapshot");
        super.onRestoreInstanceState(state.getParcelable("view"));
    }

    @Override protected void onDetachedFromWindow() {
        backMode = 0;
        backDown = false;
        updateBack();
        stopFrames();
        Handler owner = worker;
        worker = null;
        releaseImeFollow(false);
        owner.post(() -> {
            cancelReaderFlush(owner);
            lastReaderSyncMs = 0;
            readerUrgent = false;
            readerSyncDeferred = false;
            closeHintSession();
            snapshot();
            if (token != 0) close(token);
            token = 0;
            configured = false;
            configuredLive = null;
            requestedBack = 0;
            main.post(() -> {
                // A quick reattach queues open behind close on this same thread.
                if (worker == null && thread == owner.getLooper().getThread()) {
                    thread.quitSafely();
                    thread = null;
                }
            });
        });
        reader.detach();
        pendingKeys.clear();
        changingFocus = false;
        ready = visible = inFlight = imeAnimating = inFlightImeMoving = false;
        inFlightId = 0;
        inFlightDone = null;
        inFlightInsetsSeq = null;
        synchronized (insetsLock) {
            pendingEdges = null;
            hasPendingIme = false;
            pendingImeUpper = null;
        }
        imeAnimations = 0;
        cancelImeStep();
        resetEdges();
        editor.commitImeMove(false);
        animations = 0;
        rateHintKind = RATE_AUTO;
        rateHintFixedHz = 0f;
        readerImeActive = false;
        readerPeakActive = false;
        lastReportedCurrentMilliHz = 0;
        lastReportedPeakMilliHz = 0;
        DisplayManager displays = getContext().getSystemService(DisplayManager.class);
        if (displays != null) displays.unregisterDisplayListener(this);
        super.onDetachedFromWindow();
    }

    @Override public void onVisibilityAggregated(boolean shown) {
        super.onVisibilityAggregated(shown);
        visible = shown;
        updateBack();
        if (shown) requestFrame();
        else {
            releaseImeFollow(false);
            stopFrames();
        }
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) {
            reduced = !android.animation.ValueAnimator.areAnimatorsEnabled();
            applyIcons();
        } else {
            cancelImeFollow();
            stopTouch();
        }
        send(focused ? FOCUS : BLUR, 0, 0, 0, System.nanoTime(), null);
    }

    /** Read on the UI thread before handling an Activity shortcut. */
    public boolean isComposingText() {
        return editor.hasFocus() &&
                android.view.inputmethod.BaseInputConnection.getComposingSpanStart(editor.getText()) >= 0;
    }

    /** Set the status bar foreground without changing the navigation bar or Activity callbacks. */
    public void setDarkStatusBarIcons(boolean dark) {
        darkIcons = dark;
        applyIcons();
    }

    private void applyIcons() {
        if (darkIcons == null) return;
        if (Build.VERSION.SDK_INT < 30) {
            int appearance = getSystemUiVisibility();
            setSystemUiVisibility(darkIcons ? appearance | SYSTEM_UI_FLAG_LIGHT_STATUS_BAR
                    : appearance & ~SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
            return;
        }
        WindowInsetsController controller = getWindowInsetsController();
        if (controller == null) return;
        int mask = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS;
        controller.setSystemBarsAppearance(darkIcons ? mask : 0, mask);
    }

    @Override public WindowInsets onApplyWindowInsets(WindowInsets current) {
        if (animations == 0) updateEdges(current, imeAnimations == 0 && !isImeFollowing());
        return current;
    }

    private static final int TEXT_SCALE = 266;
    private int lastFontScale;

    private void reportTextScale() {
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        int scale = Math.round(getResources().getConfiguration().fontScale * 1000);
        if (scale == lastFontScale) return;
        lastFontScale = scale;
        ByteBuffer table = ByteBuffer.allocate(101 * 4).order(ByteOrder.LITTLE_ENDIAN);
        for (int sp = 0; sp <= 100; sp++) {
            float pixels = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, sp, metrics);
            table.putFloat(pixels / metrics.density);
        }
        send(TEXT_SCALE, 0, scale, 0, System.nanoTime(), table.array());
    }

    @Override protected void onConfigurationChanged(android.content.res.Configuration config) {
        super.onConfigurationChanged(config);
        if (worker != null) reportTextScale();
        refreshRate();
    }

    private static float animatorDurationScale() {
        if (Build.VERSION.SDK_INT >= 33) {
            return android.animation.ValueAnimator.getDurationScale();
        }
        return android.animation.ValueAnimator.areAnimatorsEnabled() ? 1f : 0f;
    }

    private void cancelImeStep() {
        boolean wasActive = imeStepActive;
        imeStepActive = false;
        imeStepWaitFrame = false;
        imeStepHoldPx = 0f;
        imeStepVelPx = 0f;
        imeStepLastNs = 0L;
        lastEmittedImeHoldPx = 0;
        if (wasActive) {
            if (imeAnimations == 0) editor.commitImeMove(false);
            syncReaderMotion();
        }
    }

    private void advanceImeStep(long ns) {
        if (!imeStepActive) return;
        if (edges == null || Build.VERSION.SDK_INT < 30 || reduced || !editor.smoothsImeStep()) {
            cancelImeStep();
            if (edges != null) emitEdges(edges, 0);
            return;
        }
        if (imeStepWaitFrame) {
            imeStepWaitFrame = false;
            imeStepLastNs = ns;
            return;
        }
        double dt = Math.max(0.0, (ns - imeStepLastNs) / 1_000_000_000.0);
        imeStepLastNs = ns;
        double omega = (2.0 * Math.PI / IME_STEP_DURATION_S) / imeStepScale;
        double x0 = imeStepHoldPx;
        double v0 = imeStepVelPx;
        double c2 = v0 + omega * x0;
        double exp = Math.exp(-omega * dt);
        double x1 = (x0 + c2 * dt) * exp;
        double v1 = (v0 - omega * c2 * dt) * exp;
        boolean settled = Math.abs(x1) < 0.25 && Math.abs(v1) < 2.0;
        if (settled) {
            imeStepActive = false;
            imeStepHoldPx = 0f;
            imeStepVelPx = 0f;
            imeStepLastNs = 0L;
            syncReaderMotion();
        } else {
            imeStepHoldPx = (float) x1;
            imeStepVelPx = (float) v1;
        }
        int holdPx = Math.round(imeStepHoldPx);
        if (holdPx != lastEmittedImeHoldPx || settled) {
            emitEdges(edges, holdPx);
        }
    }

    private void resetEdges() {
        edges = null;
        legacyStableLeft = legacyStableTop = legacyStableRight = legacyStableBottom = 0;
    }

    // On API 28-29, DecorView and parents may consume stable insets before
    // onApplyWindowInsets; drop any system-window inset already consumed above.
    private static int legacyStableEdge(int rootStable, int rootSys, int currentSys) {
        long consumed = Math.max(0L, (long) rootSys - currentSys);
        return (int) Math.max(0L, (long) rootStable - consumed);
    }

    private void updateEdges(WindowInsets current) {
        updateEdges(current, false);
    }

    private void updateEdges(WindowInsets current, boolean allowStep) {
        if (!ready || current == null) return;
        if (Build.VERSION.SDK_INT < 30) {
            int left = 0, top = 0, right = 0, bottom = 0;
            if (current.hasStableInsets()) {
                left = current.getStableInsetLeft();
                top = current.getStableInsetTop();
                right = current.getStableInsetRight();
                bottom = current.getStableInsetBottom();
            } else {
                WindowInsets root = getRootWindowInsets();
                if (root != null) {
                    left = legacyStableEdge(root.getStableInsetLeft(),
                            root.getSystemWindowInsetLeft(), current.getSystemWindowInsetLeft());
                    top = legacyStableEdge(root.getStableInsetTop(),
                            root.getSystemWindowInsetTop(), current.getSystemWindowInsetTop());
                    right = legacyStableEdge(root.getStableInsetRight(),
                            root.getSystemWindowInsetRight(), current.getSystemWindowInsetRight());
                    bottom = legacyStableEdge(root.getStableInsetBottom(),
                            root.getSystemWindowInsetBottom(),
                            current.getSystemWindowInsetBottom());
                }
            }
            if (current.equals(edges)
                    && left == legacyStableLeft && top == legacyStableTop
                    && right == legacyStableRight && bottom == legacyStableBottom) {
                return;
            }
            legacyStableLeft = left;
            legacyStableTop = top;
            legacyStableRight = right;
            legacyStableBottom = bottom;
        } else if (current.equals(edges)) {
            return;
        }
        WindowInsets previous = edges;
        edges = current;
        boolean startedStep = false;
        if (Build.VERSION.SDK_INT >= 30 && allowStep && previous != null && density > 0f) {
            int prevIme = previous.getInsets(WindowInsets.Type.ime()).bottom;
            int nextIme = current.getInsets(WindowInsets.Type.ime()).bottom;
            if (nextIme != prevIme) {
                float scale = animatorDurationScale();
                float stepDp = (prevIme - nextIme) / density;
                float absStep = Math.abs(stepDp);
                if (!reduced && Float.isFinite(scale) && scale > 0f && editor.smoothsImeStep()
                        && prevIme > 0 && nextIme > 0
                        && absStep > IME_STEP_MIN_DP && absStep <= IME_STEP_MAX_DP) {
                    float vel = imeStepActive ? imeStepVelPx : 0f;
                    imeStepHoldPx += (prevIme - nextIme);
                    imeStepVelPx = vel;
                    imeStepScale = scale;
                    imeStepActive = true;
                    imeStepWaitFrame = true;
                    imeStepLastNs = 0L;
                    syncReaderMotion();
                    editor.beginImeMove();
                    startedStep = true;
                } else {
                    cancelImeStep();
                }
            }
        } else if (!allowStep && imeStepActive) {
            cancelImeStep();
        }
        int holdPx = imeStepActive ? Math.round(imeStepHoldPx) : 0;
        emitEdges(current, holdPx);
        if (startedStep) requestFrame();
    }

    private void emitEdges(WindowInsets current, int imeHoldPx) {
        lastEmittedImeHoldPx = imeHoldPx;
        ByteBuffer data = ByteBuffer.allocate(64).order(ByteOrder.LITTLE_ENDIAN);
        if (Build.VERSION.SDK_INT >= 30) putEdges(data, current, imeHoldPx);
        else putLegacyEdges(data, current);
        int fontScale = Math.round(getResources().getConfiguration().fontScale * 1000);
        queueEdges(fontScale, System.nanoTime(), data.array());
    }

    private void queueEdges(int fontScale, long ns, byte[] data) {
        Handler owner = worker;
        if (owner == null) return;
        synchronized (insetsLock) {
            pendingEdgesFont = fontScale;
            pendingEdgesNs = ns;
            pendingEdges = data;
            insetsSeq++;
        }
        owner.post(() -> drainInsets(owner, true));
    }

    private void queueIme(int phase, int height, int low, long ns, byte[] upper) {
        Handler owner = worker;
        if (owner == null) return;
        synchronized (insetsLock) {
            hasPendingIme = true;
            pendingImePhase = phase;
            pendingImeHeight = height;
            pendingImeLow = low;
            pendingImeNs = ns;
            pendingImeUpper = upper;
            insetsSeq++;
        }
        owner.post(() -> drainInsets(owner, true));
    }

    private int drainInsets(Handler owner, boolean request) {
        byte[] edgeBytes;
        int edgeFont;
        long edgeNs;
        boolean ime;
        int imePhase, imeHeight, imeLow;
        long imeNs;
        byte[] imeUpper;
        int seq;
        synchronized (insetsLock) {
            edgeBytes = pendingEdges;
            edgeFont = pendingEdgesFont;
            edgeNs = pendingEdgesNs;
            pendingEdges = null;
            ime = hasPendingIme;
            imePhase = pendingImePhase;
            imeHeight = pendingImeHeight;
            imeLow = pendingImeLow;
            imeNs = pendingImeNs;
            imeUpper = pendingImeUpper;
            hasPendingIme = false;
            pendingImeUpper = null;
            seq = insetsSeq;
        }
        if (worker != owner || token == 0) return seq;
        if (edgeBytes != null) dispatch(owner, EDGES, 0, edgeFont, 0, edgeNs, edgeBytes, request);
        if (ime) dispatch(owner, IME, imePhase, imeHeight, imeLow, imeNs, imeUpper, request);
        return seq;
    }

    private void putLegacyEdges(ByteBuffer data, WindowInsets current) {
        data.position(4);
        data.putInt(dp(legacyStableTop));
        data.position(16);
        data.putInt(dp(legacyStableLeft)).putInt(0)
                .putInt(dp(legacyStableRight)).putInt(dp(legacyStableBottom));
        DisplayCutout cutout = current.getDisplayCutout();
        if (cutout != null) {
            data.putInt(dp(cutout.getSafeInsetLeft())).putInt(dp(cutout.getSafeInsetTop()))
                    .putInt(dp(cutout.getSafeInsetRight())).putInt(dp(cutout.getSafeInsetBottom()));
        }
        int bottom = current.getSystemWindowInsetBottom();
        if (bottom > legacyStableBottom) data.putInt(60, dp(bottom));
    }

    private void putEdges(ByteBuffer data, WindowInsets current, int imeHoldPx) {
        put(data, current.getInsets(WindowInsets.Type.statusBars()));
        put(data, current.getInsets(WindowInsets.Type.navigationBars()));
        put(data, current.getInsets(WindowInsets.Type.displayCutout()));
        Insets ime = current.getInsets(WindowInsets.Type.ime());
        int bottom = Math.max(0, ime.bottom + imeHoldPx);
        data.putInt(dp(ime.left)).putInt(dp(ime.top)).putInt(dp(ime.right)).putInt(dp(bottom));
    }

    private void put(ByteBuffer data, Insets insets) {
        data.putInt(dp(insets.left)).putInt(dp(insets.top)).putInt(dp(insets.right)).putInt(dp(insets.bottom));
    }

    private final BloodAccessibility reader;
    // Match Compose's 100 ms recurring accessibility sync interval so enabled
    // services (including non-touch-exploration ones) do not serialize the full
    // semantic tree on every 60/120 Hz scroll or animation frame.
    private static final long READER_INTERVAL_MS = 100L;
    private volatile boolean readerUrgent;
    // Written on the UI thread; read on the worker thread. Peak-rate animation
    // can run without end, so its deferral is capped at READER_INTERVAL_MS.
    private volatile boolean readerImeActive, readerPeakActive;
    // Worker thread only.
    private long lastReaderSyncMs;
    private boolean readerDirty, readerFlushScheduled, readerSyncDeferred;
    private boolean[] readerLive;
    private final Runnable flushReader = this::runReaderFlush;

    private long readerRemainingMs(long nowMs) {
        if (lastReaderSyncMs == 0) return 0L;
        long elapsed = nowMs - lastReaderSyncMs;
        if (elapsed < 0 || elapsed >= READER_INTERVAL_MS) return 0L;
        return READER_INTERVAL_MS - elapsed;
    }

    // Returns 0 when the reader may sync now, or the remaining hold delay in ms.
    private long readerDeferDelayMs(long nowMs) {
        boolean draggingTouch = velocity != null && (scrolling || scrubbing);
        long delay;
        if (draggingTouch || coasting() || readerImeActive) {
            delay = READER_INTERVAL_MS;
        } else if (readerPeakActive) {
            delay = readerRemainingMs(nowMs);
        } else {
            return 0L;
        }
        return delay > 0L && !isTouchExplorationEnabled() ? delay : 0L;
    }

    private void syncReaderMotion() {
        boolean ime = imeAnimating || imeStepActive;
        boolean peak = isPeakAnimating();
        boolean wasIme = readerImeActive;
        if (wasIme == ime && readerPeakActive == peak) return;
        readerImeActive = ime;
        readerPeakActive = peak;
        if (!ime && (wasIme || !peak)) flushDeferredReader();
    }

    private void flushDeferredReader() {
        if (!reader.enabled || !visible || !ready) return;
        Handler owner = worker;
        if (owner == null) return;
        if (owner.getLooper().isCurrentThread()) {
            flushDeferredReaderNow(owner);
        } else {
            owner.post(() -> {
                if (worker == owner) flushDeferredReaderNow(owner);
            });
        }
    }

    private void flushDeferredReaderNow(Handler owner) {
        if (!readerDirty && !readerSyncDeferred) return;
        if (!readerUrgent && readerDeferDelayMs(SystemClock.uptimeMillis()) > 0L) return;
        if (readerFlushScheduled) {
            owner.removeCallbacks(flushReader);
            readerFlushScheduled = false;
        }
        if (readerDirty) {
            runReaderFlush();
        } else {
            setReaderSyncDeferred(owner, false);
        }
    }

    private void setReaderSyncDeferred(Handler owner, boolean deferred) {
        if (readerSyncDeferred == deferred) return;
        if (token == 0 || !reader.enabled) {
            readerSyncDeferred = false;
            return;
        }
        readerSyncDeferred = deferred;
        dispatch(owner, 263, 1, 1, deferred ? 1 : 0, System.nanoTime(), null, !deferred);
    }

    private void runReaderFlush() {
        readerFlushScheduled = false;
        Handler owner = worker;
        if (owner == null || !owner.getLooper().isCurrentThread()) return;
        boolean[] live = readerLive;
        if (!readerDirty || !reader.enabled || !visible || !ready || !configured || token == 0 || live == null) {
            readerDirty = false;
            readerLive = null;
            return;
        }
        long nowMs = SystemClock.uptimeMillis();
        long deferMs = readerUrgent ? 0L : readerDeferDelayMs(nowMs);
        if (deferMs > 0L) {
            readerFlushScheduled = true;
            owner.postDelayed(flushReader, deferMs);
            return;
        }
        readerDirty = false;
        readerLive = null;
        readerUrgent = false;
        lastReaderSyncMs = nowMs;
        setReaderSyncDeferred(owner, false);
        byte[] tree = readerState(token);
        if (tree == null) return;
        main.post(() -> {
            if (worker == owner && visible && ready && surfaceLive == live) {
                reader.update(tree, density);
            }
        });
    }

    private void cancelReaderFlush(Handler owner) {
        if (readerFlushScheduled) {
            owner.removeCallbacks(flushReader);
            readerFlushScheduled = false;
        }
        readerDirty = false;
        readerLive = null;
    }

    private byte[] sampleReader(Handler owner, boolean[] live, boolean busy, boolean urgent) {
        if (!reader.enabled || !visible || !ready || !configured || token == 0) {
            cancelReaderFlush(owner);
            return null;
        }
        long nowMs = SystemClock.uptimeMillis();
        boolean force = urgent || readerUrgent;
        long deferMs = force ? 0L : readerDeferDelayMs(nowMs);
        boolean hold = deferMs > 0L;
        long remainingMs = readerRemainingMs(nowMs);
        boolean due = !hold && remainingMs == 0L;
        if (due || (!busy && !hold) || force) {
            cancelReaderFlush(owner);
            readerUrgent = false;
            lastReaderSyncMs = nowMs;
            setReaderSyncDeferred(owner, false);
            return readerState(token);
        }
        readerDirty = true;
        readerLive = live;
        if (!readerFlushScheduled) {
            readerFlushScheduled = true;
            owner.postDelayed(flushReader, hold ? deferMs : remainingMs);
        }
        return null;
    }

    void accessChanged() {
        boolean on = reader.enabled;
        if (on) readerUrgent = true;
        if (!ready) return;
        Handler owner = worker;
        if (owner == null) return;
        long ns = System.nanoTime();
        Runnable run = () -> {
            readerSyncDeferred = false;
            dispatch(owner, 263, 0, on ? 1 : 0, 0, ns, null);
        };
        if (owner.getLooper().isCurrentThread()) run.run();
        else owner.post(run);
    }

    void accessAction(int action, long key, String text) {
        readerUrgent = true;
        byte[] payload = text == null ? null : text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        Handler owner = worker;
        if (owner == null) return;
        int kind = action <= 2 ? 17 : 264;
        long ns = System.nanoTime();
        Runnable run = () -> {
            setReaderSyncDeferred(owner, false);
            dispatch(owner, kind, action, (int)key, (int)(key >>> 32), ns, payload);
        };
        if (owner.getLooper().isCurrentThread()) run.run();
        else owner.post(run);
    }

    @Override public android.view.accessibility.AccessibilityNodeProvider getAccessibilityNodeProvider() {
        return reader != null && reader.enabled ? reader : null;
    }

    @Override public boolean dispatchHoverEvent(MotionEvent event) {
        if (reader.enabled && reader.explore(event)) return true;
        return super.dispatchHoverEvent(event);
    }

    void postMain(Runnable action) {
        main.post(action);
    }

    void editorEvent(int kind, int a, int b, byte[] data) {
        send(kind, 0, a, b, System.nanoTime(), data);
    }

    // Schedule the handoff tick on the next vsync instead of calling drawFrame
    // immediately; presenting twice in one vsync leaves a permanent extra frame
    // of backlog in the FIFO swapchain during continuous animations.
    void editorReady(long id) {
        send(269, 0, (int) id, (int) (id >>> 32), System.nanoTime(), null);
        if (id != 0) requestFrame();
    }

    void editorDismiss(long id) {
        if (id == 0) return;
        send(270, 0, (int) id, (int) (id >>> 32), System.nanoTime(), null);
        requestFrame();
    }

    // Tab changes Blood's focus on the render thread. Hold subsequent keys until
    // a frame that includes the Tab installs the new Editable on this thread.
    private final ArrayDeque<KeyEvent> pendingKeys = new ArrayDeque<>();
    private boolean changingFocus;
    private long lastNavigationKey;

    void tab(boolean reverse) {
        navigate(reverse ? 2 : 0, System.nanoTime());
    }

    private void navigate(int mods, long time) {
        changingFocus = true;
        send(7, mods, 9, KeyEvent.KEYCODE_TAB, time, null);
        requestFrame();
    }

    private void resumeKeys() {
        lastNavigationKey = android.os.SystemClock.uptimeMillis();
        changingFocus = false;
        while (!changingFocus && !pendingKeys.isEmpty()) dispatchKeyEvent(pendingKeys.removeFirst());
    }

    private int backMode;
    private int requestedBack;
    private boolean backDown;
    private android.window.OnBackInvokedCallback backCallback;

    // Only loaded on Android 14+, where Android supplies gesture progress.
    private final class Preview implements android.window.OnBackAnimationCallback {
        private int edge = -1;

        private void move(int phase, android.window.BackEvent event) {
            if ((backMode & PREVIEW) == 0) return;
            int side = event.getSwipeEdge();
            if (side != android.window.BackEvent.EDGE_LEFT && side != android.window.BackEvent.EDGE_RIGHT) return;
            edge = side;
            send(BACK_GESTURE, phase, Math.round(event.getProgress() * 10000), edge, System.nanoTime(), null);
        }

        @Override public void onBackStarted(android.window.BackEvent event) { move(BEGAN, event); }
        @Override public void onBackProgressed(android.window.BackEvent event) { move(CHANGED, event); }

        @Override public void onBackCancelled() {
            if (edge != -1) send(BACK_GESTURE, CANCELLED, 0, edge, System.nanoTime(), null);
            edge = -1;
        }

        @Override public void onBackInvoked() {
            back(edge);
            edge = -1;
        }
    }

    private void back(int edge) {
        if ((backMode & PREVIEW) != 0) {
            send(BACK_GESTURE, ENDED, 10000, edge, System.nanoTime(), null);
            return;
        }
        long time = System.nanoTime();
        send(7, 0, 27, KeyEvent.KEYCODE_BACK, time, null);
        send(18, 0, 27, KeyEvent.KEYCODE_BACK, time, null);
    }

    private void updateBack() {
        if (Build.VERSION.SDK_INT < 33) return;
        android.window.OnBackInvokedDispatcher dispatcher = findOnBackInvokedDispatcher();
        if (dispatcher == null) return;
        if (backMode != 0 && visible) {
            if (backCallback != null) return;
            backCallback = Build.VERSION.SDK_INT >= 34 ? new Preview() : () -> back(-1);
            dispatcher.registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        } else if (backCallback != null) {
            dispatcher.unregisterOnBackInvokedCallback(backCallback);
            backCallback = null;
        }
    }

    @Override public boolean dispatchKeyEventPreIme(KeyEvent e) {
        // restartInput is asynchronous. Keep a rapid sequence of navigation
        // keys and the following keystroke together in the new EditText.
        boolean burst = editor.hasFocus() && e.getEventTime() - lastNavigationKey < ViewConfiguration.getDoubleTapTimeout();
        if (burst && !e.isPrintingKey()) lastNavigationKey = e.getEventTime();
        if (e.getKeyCode() == KeyEvent.KEYCODE_TAB ||
                ((changingFocus || burst) && e.getKeyCode() != KeyEvent.KEYCODE_BACK)) {
            return dispatchKeyEvent(e);
        }
        return super.dispatchKeyEventPreIme(e);
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) {
                backDown = backMode != 0;
            }
            if (!backDown) return super.dispatchKeyEvent(e);
            if (e.getAction() == KeyEvent.ACTION_UP) {
                backDown = false;
                if (!e.isCanceled()) back(-1);
            }
            return true;
        }
        if (changingFocus) {
            pendingKeys.addLast(new KeyEvent(e));
            return true;
        }
        int code = e.getKeyCode();
        int key;
        switch (code) {
            case KeyEvent.KEYCODE_TAB: key = 9; break;
            case KeyEvent.KEYCODE_ESCAPE: key = 27; break;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
            case KeyEvent.KEYCODE_ENTER: key = 13; break;
            case KeyEvent.KEYCODE_SPACE: key = 32; break;
            case KeyEvent.KEYCODE_DPAD_UP: key = 63232; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: key = 63233; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: key = 63234; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: key = 63235; break;
            default: return super.dispatchKeyEvent(e);
        }
        boolean unmodified = !e.isShiftPressed() && !e.isCtrlPressed() && !e.isAltPressed() && !e.isMetaPressed();
        boolean menuEnter = code == KeyEvent.KEYCODE_ENTER || code == KeyEvent.KEYCODE_NUMPAD_ENTER;
        boolean menuKey = (key == 63232 || key == 63233 || menuEnter) && editor.forwardsArrows() && unmodified;
        if (editor.hasFocus() && key != 9 && key != 27 && !menuKey) return super.dispatchKeyEvent(e);
        int mods = (e.isMetaPressed() ? 1 : 0) | (e.isShiftPressed() ? 2 : 0)
                | (e.isAltPressed() ? 4 : 0) | (e.isCtrlPressed() ? 8 : 0)
                | (e.getRepeatCount() > 0 ? 16 : 0);
        if (key == 9 && e.getAction() == KeyEvent.ACTION_DOWN) {
            if (editor.hasFocus() && editor.forwardsArrows() && unmodified) {
                send(7, mods, key, code, e.getEventTime() * 1000000L, null);
                return true;
            }
            navigate(mods, e.getEventTime() * 1000000L);
            return true;
        }
        send(e.getAction() == KeyEvent.ACTION_UP ? 18 : 7, mods, key, code, e.getEventTime() * 1000000L, null);
        return true;
    }
    private int dp(float px) { return Math.round(16 * px / density); }

    private void send(int kind, int mods, int a, int b, long ns, byte[] bytes) {
        Handler owner = worker;
        if (owner == null) return;
        if (owner.getLooper().isCurrentThread()) dispatch(owner, kind, mods, a, b, ns, bytes);
        else owner.post(() -> dispatch(owner, kind, mods, a, b, ns, bytes));
    }

    private int callEvent(Handler owner, int kind, int mods, int a, int b, long ns,
            byte[] text, boolean[] surface) {
        final boolean[] live = surface != null ? surface : configuredLive;
        boolean a11y = reader.enabled && worker == owner && visible && ready && configured
                && live != null && surfaceLive == live;
        int flags = event(token, kind, mods, a, b, ns, text, surface, reduced, a11y);
        if (a11y) {
            byte[] packed = takeAnnouncements(token);
            if (packed != null && packed.length > 0) {
                main.post(() -> {
                    if (worker == owner && visible && ready && surfaceLive == live) {
                        reader.announceBatch(packed);
                    }
                });
            }
        }
        return flags;
    }

    private int dispatch(Handler owner, int kind, int mods, int a, int b, long ns, byte[] bytes) {
        return dispatch(owner, kind, mods, a, b, ns, bytes, true);
    }

    private int dispatch(Handler owner, int kind, int mods, int a, int b, long ns, byte[] bytes, boolean request) {
        int flags = callEvent(owner, kind, mods, a, b, ns, bytes, null);
        final long wakeNs = nextWakeDelayNs(token);
        final long wakeSampleNs = wakeNs > 0L ? System.nanoTime() : 0L;
        if ((flags & SNAPSHOT) != 0) snapshot();
        reportBack(owner, flags);
        if (kind == DOWN) {
            dragging = (flags & DRAGGING) != 0;
            scrubbing = (flags & CAPTURE) != 0;
        }
        if (request) {
            if ((flags & FRAME) != 0 || wakeNs == 0L) {
                main.post(() -> {
                    if (worker == owner) requestFrame();
                });
            } else if (wakeNs != WAKE_UNREPORTED) {
                main.post(() -> {
                    if (worker == owner && visible && ready && !pending && !inFlight) {
                        scheduleWake(wakeNs, wakeSampleNs);
                    }
                });
            }
        }
        return flags;
    }

    private void reportBack(Handler owner, int flags) {
        int enabled = flags & (BACK | PREVIEW);
        if (enabled != requestedBack) {
            requestedBack = enabled;
            main.post(() -> {
                if (worker != owner) return;
                backMode = enabled;
                updateBack();
            });
        }
    }

    /**
     * Queue a callback on the app thread, even without a Surface. Call from
     * any thread. A detached View rejects new work.
     */
    public boolean postEvent(int code, byte[] data) {
        Handler owner = worker;
        if (owner == null) return false;
        long ns = System.nanoTime();
        byte[] copy = data == null ? null : data.clone();
        return owner.post(() -> {
            if (worker == owner && token != 0) dispatch(owner, 265, 0, code, 0, ns, copy);
        });
    }

    // UI thread. Only vote on the Vulkan surface, never change the window mode.
    private static final int FRAME_RATE_COMPATIBILITY_AT_LEAST = 2; // API 36
    private static final long RATE_HINT_UNREPORTED = -1L;
    private static final int RATE_AUTO = 0, RATE_LOW = 1, RATE_NORMAL = 2, RATE_HIGH = 3, RATE_FIXED = 4;
    private static final int MAX_RATE_MILLI_HZ = 1_000_000; // 1000 Hz
    private static final long TOUCH_BOOST_HOLD_MS = 3000L;
    private static final long DRAW_IDLE_HOLD_MS = 750L;
    private static final long STATIONARY_TOUCH_TIMEOUT_MS = 3000L;
    private static final long MIN_FRAME_INTERVAL_NS = 1_000_000L;   // 1000 Hz
    private static final long MAX_FRAME_INTERVAL_NS = 16_666_667L;  // 60 Hz (guards 1-10 Hz LTPO idle)
    private Surface target;
    private float voted;
    private int votedCompatibility = Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
    private boolean touching, touchStationary, flinging, animating, sceneAnimating, rateActive, boosting, boostAnimations = true;
    private boolean displayArr;
    private float displayGrantedHz, displayPeakHz, displayNormalHz, flingSpeedDpPerSec;
    private int rateHintKind = RATE_AUTO;
    private float rateHintFixedHz;
    private int lastReportedCurrentMilliHz, lastReportedPeakMilliHz;
    private float[] velocityMap;
    private float lastTouchX, lastTouchY;
    private long lastTouchMoveMs, holdUntilMs, releaseScheduledAtMs;
    private final Runnable releaseRate = () -> {
        releaseScheduledAtMs = 0L;
        updateRate(false);
    };
    private final Runnable expireTouch = new Runnable() {
        @Override public void run() {
            if (!touching || touchStationary) return;
            long remaining = STATIONARY_TOUCH_TIMEOUT_MS - (SystemClock.uptimeMillis() - lastTouchMoveMs);
            if (remaining > 0L) {
                main.postDelayed(this, remaining);
                return;
            }
            touchStationary = true;
            updateRate(false);
        }
    };

    // ADPF session (API 31+) covering the render worker and UI thread.
    // Owned by the worker thread; desiredHintTargetNs is written on the UI thread.
    private static final long MIN_HINT_TARGET_NS = 1_000_000L;   // 1 ms (covers 240+ Hz)
    private static final long MAX_HINT_TARGET_NS = 23_333_333L;  // 0.70 * 33.33 ms (30 Hz)
    private long grantedHintTargetNs = hintTargetNs(60f);
    private volatile long desiredHintTargetNs = grantedHintTargetNs;
    private HintApi31 hint;
    private long appliedHintTargetNs;
    private long lastHintTargetUpdateNs;

    private static boolean isValidHz(float hz) {
        return Float.isFinite(hz) && hz > 0f;
    }

    private static long hintTargetNs(float hz) {
        if (!isValidHz(hz)) hz = 60f;
        // Match AOSP HWUI's 0.70 CPU-only share of the frame interval.
        long targetNs = Math.round(700_000_000.0 / hz);
        return Math.max(MIN_HINT_TARGET_NS, Math.min(MAX_HINT_TARGET_NS, targetNs));
    }

    private static final class HintApi31 {
        private final PerformanceHintManager.Session session;
        final long preferredUpdateRateNs;

        private HintApi31(PerformanceHintManager.Session session, long preferredUpdateRateNs) {
            this.session = session;
            this.preferredUpdateRateNs = preferredUpdateRateNs;
        }

        static HintApi31 open(Context context, int[] tids, long targetNs) {
            try {
                PerformanceHintManager manager = context.getSystemService(PerformanceHintManager.class);
                if (manager == null) return null;
                long rateNs = manager.getPreferredUpdateRateNanos();
                PerformanceHintManager.Session session = manager.createHintSession(tids, targetNs);
                if (session == null) return null;
                return new HintApi31(session, rateNs > 0L ? rateNs : 0L);
            } catch (RuntimeException ignored) {
                return null;
            }
        }

        boolean updateTarget(long targetNs) {
            try {
                session.updateTargetWorkDuration(targetNs);
                return true;
            } catch (RuntimeException ignored) {
                return false;
            }
        }

        void reportActual(long elapsedNs) {
            try {
                session.reportActualWorkDuration(elapsedNs);
            } catch (RuntimeException ignored) {
            }
        }

        void close() {
            try {
                session.close();
            } catch (RuntimeException ignored) {
            }
        }
    }

    private static final class DisplayApi31 {
        static float[] alternativeRefreshRates(Display.Mode mode) {
            return mode.getAlternativeRefreshRates();
        }
    }

    private static final class VsyncApi33 {
        private final Choreographer.VsyncCallback callback;

        VsyncApi33(BloodView owner) {
            this.callback = data -> {
                long frameTimeNs = data.getFrameTimeNanos();
                Choreographer.FrameTimeline timeline = data.getPreferredFrameTimeline();
                long deadlineNs = timeline != null ? timeline.getDeadlineNanos() : 0L;
                owner.onVsync(frameTimeNs, deadlineNs);
            };
        }

        void post(Choreographer clock) {
            clock.postVsyncCallback(callback);
        }

        void remove(Choreographer clock) {
            clock.removeVsyncCallback(callback);
        }
    }

    private static final class DisplayApi36 {
        private static final long EVENT_TYPE_DISPLAY_ADDED = 1L;
        private static final long EVENT_TYPE_DISPLAY_REMOVED = 2L;
        private static final long EVENT_TYPE_DISPLAY_CHANGED = 4L;
        private static final long EVENT_TYPE_DISPLAY_REFRESH_RATE = 8L;
        private static final long DISPLAY_EVENT_MASK = EVENT_TYPE_DISPLAY_ADDED
                | EVENT_TYPE_DISPLAY_REMOVED
                | EVENT_TYPE_DISPLAY_CHANGED
                | EVENT_TYPE_DISPLAY_REFRESH_RATE;
        private static final int FRAME_RATE_CATEGORY_NORMAL = 0; // Display.FRAME_RATE_CATEGORY_NORMAL
        private static final java.lang.reflect.Method HAS_ARR_SUPPORT = findHasArrSupport();
        private static final java.lang.reflect.Method GET_SUGGESTED_FRAME_RATE = findSuggestedFrameRate();
        private static final java.lang.reflect.Method REGISTER_LISTENER = findRegisterListener();

        private static java.lang.reflect.Method findHasArrSupport() {
            try {
                return Display.class.getMethod("hasArrSupport");
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }

        private static java.lang.reflect.Method findSuggestedFrameRate() {
            try {
                return Display.class.getMethod("getSuggestedFrameRate", int.class);
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }

        private static java.lang.reflect.Method findRegisterListener() {
            try {
                return DisplayManager.class.getMethod(
                        "registerDisplayListener",
                        Executor.class,
                        long.class,
                        DisplayManager.DisplayListener.class);
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }

        static boolean hasArrSupport(Display display) {
            if (display == null || HAS_ARR_SUPPORT == null) return false;
            try {
                return Boolean.TRUE.equals(HAS_ARR_SUPPORT.invoke(display));
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return false;
            }
        }

        static float suggestedNormalFrameRate(Display display) {
            if (display == null || GET_SUGGESTED_FRAME_RATE == null) return 0f;
            try {
                Object raw = GET_SUGGESTED_FRAME_RATE.invoke(display, FRAME_RATE_CATEGORY_NORMAL);
                if (!(raw instanceof Float)) return 0f;
                float hz = (Float) raw;
                return isValidHz(hz) ? hz : 0f;
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return 0f;
            }
        }

        static boolean registerListener(DisplayManager displays, Handler handler,
                DisplayManager.DisplayListener listener) {
            if (displays == null || REGISTER_LISTENER == null) return false;
            try {
                Executor executor = handler::post;
                REGISTER_LISTENER.invoke(displays, executor, DISPLAY_EVENT_MASK, listener);
                return true;
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return false;
            }
        }
    }

    private static final class DisplayApi37 {
        private static final java.lang.reflect.Method GET_VELOCITY_MAPPING = findVelocityMapping();
        private static final java.lang.reflect.Method GET_DP_PER_SECOND;
        private static final java.lang.reflect.Method GET_FRAME_PER_SECOND;

        static {
            java.lang.reflect.Method dp = null;
            java.lang.reflect.Method fps = null;
            try {
                Class<?> point = Class.forName("android.view.FrameRateVelocityPoint");
                dp = point.getMethod("getDpPerSecond");
                fps = point.getMethod("getFramePerSecond");
            } catch (ReflectiveOperationException | RuntimeException ignored) {
            }
            GET_DP_PER_SECOND = dp;
            GET_FRAME_PER_SECOND = fps;
        }

        private static java.lang.reflect.Method findVelocityMapping() {
            try {
                return Display.class.getMethod("getFrameRateVelocityMapping");
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }

        // Returns flat [dpPerSecond, framePerSecond, ...] pairs, or null if unavailable.
        static float[] velocityMapping(Display display) {
            if (display == null || GET_VELOCITY_MAPPING == null
                    || GET_DP_PER_SECOND == null || GET_FRAME_PER_SECOND == null) {
                return null;
            }
            try {
                Object raw = GET_VELOCITY_MAPPING.invoke(display);
                if (!(raw instanceof List<?>)) return null;
                List<?> list = (List<?>) raw;
                int n = list.size();
                if (n == 0 || n > 64) return null;
                float[] out = new float[n * 2];
                int count = 0;
                for (int i = 0; i < n; i++) {
                    Object item = list.get(i);
                    if (item == null) continue;
                    Object dpObj = GET_DP_PER_SECOND.invoke(item);
                    Object fpsObj = GET_FRAME_PER_SECOND.invoke(item);
                    if (!(dpObj instanceof Float) || !(fpsObj instanceof Float)) continue;
                    float dp = (Float) dpObj;
                    float fps = (Float) fpsObj;
                    if (!Float.isFinite(dp) || dp < 0f || !isValidHz(fps)) continue;
                    out[count * 2] = dp;
                    out[count * 2 + 1] = fps;
                    count++;
                }
                if (count == 0) return null;
                if (count * 2 == out.length) return out;
                float[] trimmed = new float[count * 2];
                System.arraycopy(out, 0, trimmed, 0, count * 2);
                return trimmed;
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }
    }

    private static final class SurfaceApi37 {
        private static final java.lang.reflect.Method SET_PRODUCER_THROTTLING = findSetProducerThrottling();

        private static java.lang.reflect.Method findSetProducerThrottling() {
            try {
                return Surface.class.getMethod("setProducerThrottlingEnabled", boolean.class);
            } catch (ReflectiveOperationException | RuntimeException ignored) {
                return null;
            }
        }

        static void disableProducerThrottling(Surface surface) {
            if (surface == null || SET_PRODUCER_THROTTLING == null) return;
            try {
                SET_PRODUCER_THROTTLING.invoke(surface, Boolean.FALSE);
            } catch (ReflectiveOperationException | RuntimeException ignored) {
            }
        }
    }

    private void openHintSession(Context context, int uiTid) {
        if (Build.VERSION.SDK_INT < 31 || context == null) return;
        int workerTid = android.os.Process.myTid();
        if (workerTid <= 0) return;
        int[] tids = (uiTid > 0 && uiTid != workerTid)
                ? new int[] { workerTid, uiTid }
                : new int[] { workerTid };
        long targetNs = desiredHintTargetNs;
        hint = HintApi31.open(context, tids, targetNs);
        appliedHintTargetNs = hint != null ? targetNs : 0L;
        lastHintTargetUpdateNs = 0L;
    }

    private void syncHintTarget(long nowNs) {
        if (Build.VERSION.SDK_INT < 31 || hint == null) return;
        long targetNs = desiredHintTargetNs;
        if (targetNs == appliedHintTargetNs) return;
        long minGapNs = hint.preferredUpdateRateNs;
        if (minGapNs > 0L && lastHintTargetUpdateNs != 0L && nowNs - lastHintTargetUpdateNs < minGapNs) {
            return;
        }
        lastHintTargetUpdateNs = nowNs;
        if (hint.updateTarget(targetNs)) {
            appliedHintTargetNs = targetNs;
        }
    }

    private void reportHintWork(long elapsedNs, long nowNs) {
        if (Build.VERSION.SDK_INT < 31 || hint == null || elapsedNs <= 0L) return;
        syncHintTarget(nowNs);
        hint.reportActual(elapsedNs);
    }

    private void closeHintSession() {
        if (Build.VERSION.SDK_INT < 31 || hint == null) return;
        HintApi31 current = hint;
        hint = null;
        appliedHintTargetNs = 0L;
        lastHintTargetUpdateNs = 0L;
        current.close();
    }

    /**
     * Disable high-refresh boosting while only decorative animation needs ticks
     * and the scene's {@code ui.FrameRate} hint is {@code Auto}. Safe to call
     * from any thread; off-main calls are queued on this view's async main
     * handler to stay ordered with frame completions.
     */
    public void setBoostAnimations(boolean enabled) {
        if (android.os.Looper.myLooper() != main.getLooper()) {
            main.post(() -> setBoostAnimations(enabled));
            return;
        }
        if (boostAnimations == enabled) return;
        boostAnimations = enabled;
        updateRate();
    }

    void noteInputBoost() {
        if (!visible || !ready || target == null || Build.VERSION.SDK_INT < 30) return;
        extendHold(TOUCH_BOOST_HOLD_MS);
        if (boosting && displayArr && !flinging && isValidHz(displayPeakHz)) vote(displayPeakHz, true);
        updateRate();
    }

    private static int toMilliHz(float hz) {
        if (!isValidHz(hz)) return 0;
        double scaled = (double) hz * 1000.0;
        if (scaled >= MAX_RATE_MILLI_HZ) return MAX_RATE_MILLI_HZ;
        long rounded = Math.round(scaled);
        if (rounded <= 0L) return 1;
        return rounded > MAX_RATE_MILLI_HZ ? MAX_RATE_MILLI_HZ : (int) rounded;
    }

    private void reportDisplayRate(float currentHz, float peakHz) {
        Handler owner = worker;
        if (owner == null) return;
        int curMilli = toMilliHz(currentHz);
        int peakMilli = toMilliHz(peakHz);
        if (curMilli <= 0 || peakMilli <= 0) return;
        if (peakMilli < curMilli) peakMilli = curMilli;
        if (curMilli == lastReportedCurrentMilliHz && peakMilli == lastReportedPeakMilliHz) return;
        lastReportedCurrentMilliHz = curMilli;
        lastReportedPeakMilliHz = peakMilli;
        final int a = curMilli;
        final int b = peakMilli;
        final long ns = System.nanoTime();
        owner.post(() -> {
            if (worker == owner && token != 0) {
                dispatch(owner, DISPLAY_RATE, 0, a, b, ns, null, false);
            }
        });
    }

    private void applyRateHint(long packed) {
        if (packed == RATE_HINT_UNREPORTED) return;
        if (packed < 0L) {
            rateHintKind = RATE_AUTO;
            rateHintFixedHz = 0f;
            return;
        }
        int kind = (int) (packed & 0xFFFF_FFFFL);
        long milli = packed >>> 32;
        if (kind == RATE_LOW || kind == RATE_NORMAL || kind == RATE_HIGH) {
            rateHintKind = kind;
            rateHintFixedHz = 0f;
        } else if (kind == RATE_FIXED && milli > 0L) {
            if (milli > MAX_RATE_MILLI_HZ) milli = MAX_RATE_MILLI_HZ;
            float hz = (float) (milli / 1000.0);
            if (isValidHz(hz)) {
                rateHintKind = RATE_FIXED;
                rateHintFixedHz = hz;
            } else {
                rateHintKind = RATE_AUTO;
                rateHintFixedHz = 0f;
            }
        } else {
            rateHintKind = RATE_AUTO;
            rateHintFixedHz = 0f;
        }
    }

    private void extendHold(long durationMs) {
        long deadline = SystemClock.uptimeMillis() + durationMs;
        if (deadline > holdUntilMs) holdUntilMs = deadline;
    }

    private void scheduleRelease(long delayMs) {
        if (releaseScheduledAtMs != 0L && releaseScheduledAtMs <= holdUntilMs) return;
        main.removeCallbacks(releaseRate);
        releaseScheduledAtMs = holdUntilMs;
        main.postDelayed(releaseRate, Math.max(1L, delayMs));
    }

    private void armStationaryTouch() {
        main.removeCallbacks(expireTouch);
        main.postDelayed(expireTouch, STATIONARY_TOUCH_TIMEOUT_MS);
    }

    private void noteTouch(MotionEvent e) {
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            boolean wasActive = touching && !touchStationary;
            touching = false;
            touchStationary = false;
            main.removeCallbacks(expireTouch);
            if (wasActive) extendHold(TOUCH_BOOST_HOLD_MS);
            updateRate();
            return;
        }
        float ex = e.getX(), ey = e.getY();
        boolean finite = Float.isFinite(ex) && Float.isFinite(ey);
        if (!touching || action == MotionEvent.ACTION_DOWN
                || action == MotionEvent.ACTION_POINTER_DOWN
                || action == MotionEvent.ACTION_POINTER_UP) {
            touching = true;
            touchStationary = false;
            lastTouchX = finite ? ex : 0f;
            lastTouchY = finite ? ey : 0f;
            lastTouchMoveMs = SystemClock.uptimeMillis();
            armStationaryTouch();
            updateRate();
            return;
        }
        if (action == MotionEvent.ACTION_MOVE) {
            float threshold = Math.max(1f, density);
            boolean moved = e.getPointerCount() > 1
                    || (finite && Math.hypot(ex - lastTouchX, ey - lastTouchY) >= threshold);
            if (moved) {
                if (finite) {
                    lastTouchX = ex;
                    lastTouchY = ey;
                }
                lastTouchMoveMs = SystemClock.uptimeMillis();
                if (touchStationary) {
                    touchStationary = false;
                    armStationaryTouch();
                    updateRate();
                }
            }
        }
    }

    private boolean isHighAnimHint() {
        return rateHintKind == RATE_HIGH || (rateHintKind == RATE_AUTO && boostAnimations);
    }

    private boolean isPeakAnimating() {
        if (rateHintKind == RATE_AUTO) return animating && boostAnimations;
        return sceneAnimating && rateHintKind == RATE_HIGH;
    }

    private float nonPeakHintHz() {
        if (!isValidHz(displayPeakHz)) return 0f;
        float normal = isValidHz(displayNormalHz) ? displayNormalHz : Math.min(60f, displayPeakHz);
        if (rateHintKind == RATE_NORMAL) return normal;
        if (rateHintKind == RATE_LOW) return Math.min(30f, normal);
        if (rateHintKind == RATE_FIXED) return isValidHz(rateHintFixedHz) ? rateHintFixedHz : 0f;
        return 0f;
    }

    private int nonPeakHintCompatibility(float hz) {
        if (hz > 0f && rateHintKind == RATE_FIXED) {
            return Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE;
        }
        return Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
    }

    private void applyNonPeakVote() {
        if (sceneAnimating) {
            float hz = nonPeakHintHz();
            if (hz > 0f) {
                voteWithCompatibility(hz, nonPeakHintCompatibility(hz));
                return;
            }
        }
        if (voted != 0f || votedCompatibility != Surface.FRAME_RATE_COMPATIBILITY_DEFAULT) {
            vote(0f, false);
        }
    }

    private boolean isRateActive() {
        return (touching && !touchStationary)
                || flinging
                || imeAnimating
                || imeStepActive
                || isPeakAnimating();
    }

    private void updateRate() {
        updateRate(true);
    }

    private void updateRate(boolean holdOnStop) {
        syncReaderMotion();
        if (!visible || !ready || target == null || Build.VERSION.SDK_INT < 30) return;
        if (isRateActive()) {
            rateActive = true;
            if (releaseScheduledAtMs != 0L) {
                main.removeCallbacks(releaseRate);
                releaseScheduledAtMs = 0L;
            }
            if (!boosting) {
                boosting = true;
                refreshRate();
            } else if (displayArr) {
                vote(desiredVoteHz(), true);
            }
            return;
        }
        if (rateActive) {
            rateActive = false;
            if (holdOnStop) extendHold(DRAW_IDLE_HOLD_MS);
        }
        long now = SystemClock.uptimeMillis();
        if (holdUntilMs > now) {
            if (!boosting) {
                boosting = true;
                refreshRate();
            }
            scheduleRelease(holdUntilMs - now);
            return;
        }
        if (releaseScheduledAtMs != 0L) {
            main.removeCallbacks(releaseRate);
            releaseScheduledAtMs = 0L;
        }
        boolean wasBoosting = boosting;
        boosting = false;
        if (wasBoosting) {
            refreshRate();
        }
        applyNonPeakVote();
    }

    private static float peakRefreshRate(Display display) {
        Display.Mode current = display.getMode();
        float fallback = display.getRefreshRate();
        if (!isValidHz(fallback)) fallback = 60f;
        if (current == null) return fallback;
        float peak = isValidHz(current.getRefreshRate()) ? current.getRefreshRate() : 0f;
        boolean hasAlternatives = false;
        if (Build.VERSION.SDK_INT >= 31) {
            float[] alts = DisplayApi31.alternativeRefreshRates(current);
            if (alts != null) {
                for (float rate : alts) {
                    if (isValidHz(rate)) {
                        hasAlternatives = true;
                        if (rate > peak) peak = rate;
                    }
                }
            }
        }
        if (!hasAlternatives) {
            // Fall back to same-resolution modes on API < 31 or when a device
            // leaves alternativeRefreshRates empty; 2-arg setFrameRate still
            // enforces ONLY_IF_SEAMLESS in SurfaceFlinger.
            Display.Mode[] modes = display.getSupportedModes();
            if (modes != null) {
                int w = current.getPhysicalWidth();
                int h = current.getPhysicalHeight();
                for (Display.Mode mode : modes) {
                    if (mode == null) continue;
                    if (mode.getPhysicalWidth() == w && mode.getPhysicalHeight() == h) {
                        float rate = mode.getRefreshRate();
                        if (isValidHz(rate) && rate > peak) peak = rate;
                    }
                }
            }
        }
        return peak > 0f ? peak : fallback;
    }

    private float arrFlingFrameRate(float dpPerSec, float peak) {
        if (!Float.isFinite(dpPerSec) || dpPerSec < 0f) dpPerSec = 0f;
        float[] map = velocityMap;
        if (map != null && map.length >= 2) {
            float bestDp = -1f;
            float bestFps = 0f;
            float minDp = Float.POSITIVE_INFINITY;
            float minDpFps = 0f;
            for (int i = 0; i + 1 < map.length; i += 2) {
                float dp = map[i];
                float fps = map[i + 1];
                if (dp < minDp) {
                    minDp = dp;
                    minDpFps = fps;
                }
                if ((dpPerSec > dp || dp == 0f)
                        && (dp > bestDp || (dp == bestDp && fps > bestFps))) {
                    bestDp = dp;
                    bestFps = fps;
                }
            }
            float chosen = bestDp >= 0f ? bestFps : minDpFps;
            if (isValidHz(chosen)) return Math.min(chosen, peak);
        }
        // AOSP View.convertVelocityToFrameRate fallback (dp/s).
        if (dpPerSec > 300f) return peak;
        if (dpPerSec > 125f) return Math.min(80f, peak);
        return Math.min(60f, peak);
    }

    private float desiredVoteHz() {
        if (!isValidHz(displayPeakHz)) return 0f;
        boolean directPeak = (touching && !touchStationary) || imeAnimating || imeStepActive;
        if (displayArr && flinging && !directPeak && !(sceneAnimating && isHighAnimHint())) {
            float flingHz = arrFlingFrameRate(flingSpeedDpPerSec, displayPeakHz);
            if (sceneAnimating) {
                float hintHz = Math.min(nonPeakHintHz(), displayPeakHz);
                if (hintHz > flingHz) return hintHz;
            }
            return flingHz;
        }
        return displayPeakHz;
    }

    private void applyVsyncDeadline(long frameTimeNs, long deadlineNs) {
        if (deadlineNs <= frameTimeNs) return;
        long budgetNs = deadlineNs - frameTimeNs;
        long deadlineTargetNs = Math.round(budgetNs * 0.70);
        long capNs = Math.min(MAX_HINT_TARGET_NS, grantedHintTargetNs);
        desiredHintTargetNs = Math.max(MIN_HINT_TARGET_NS, Math.min(capNs, deadlineTargetNs));
    }

    private void refreshRate() {
        Display display = getDisplay();
        if (display == null) return;
        float peak = peakRefreshRate(display);
        boolean arr = Build.VERSION.SDK_INT >= 36 && DisplayApi36.hasArrSupport(display);
        displayPeakHz = peak;
        displayArr = arr;
        float suggestedNormal = arr ? DisplayApi36.suggestedNormalFrameRate(display) : 0f;
        displayNormalHz = isValidHz(suggestedNormal) ? Math.min(suggestedNormal, peak) : Math.min(60f, peak);
        velocityMap = (arr && Build.VERSION.SDK_INT >= 37) ? DisplayApi37.velocityMapping(display) : null;
        float granted = display.getRefreshRate();
        if (!isValidHz(granted)) granted = Math.min(60f, peak);
        displayGrantedHz = granted;
        reportDisplayRate(granted, peak);
        // Target the granted rate so Battery Saver and user 60 Hz caps are not
        // over-driven, while flooring at min(60, peak) when boosting (and
        // min(30, peak) when idle) so 1-24 Hz LTPO idle states stay bounded.
        float floor = Math.min(boosting ? 60f : 30f, peak);
        float targetHz = Math.max(floor, Math.min(granted, peak));
        long nextTargetNs = hintTargetNs(targetHz);
        if (nextTargetNs != grantedHintTargetNs) {
            grantedHintTargetNs = nextTargetNs;
            desiredHintTargetNs = nextTargetNs;
            Handler owner = worker;
            if (Build.VERSION.SDK_INT >= 31 && owner != null) {
                owner.post(() -> syncHintTarget(System.nanoTime()));
            }
        }
        if (boosting) {
            // Keep a stepped-down ARR vote during the post-fling hold instead of
            // snapping back to peak on an unrelated display-changed event.
            // Require AT_LEAST so a prior Low/Normal/Fixed vote does not cap a new boost.
            float hz = (arr && !isRateActive()
                    && votedCompatibility == FRAME_RATE_COMPATIBILITY_AT_LEAST
                    && voted > 0f && voted < peak)
                    ? voted
                    : desiredVoteHz();
            vote(hz, arr);
        } else if (visible && ready && target != null) {
            applyNonPeakVote();
        }
    }

    private void vote(float hz, boolean arr) {
        // Two arguments request seamless changes only. Use AT_LEAST (API 36) only
        // on ARR displays; MRR displays keep DEFAULT so focused apps can reach
        // appRequestRanges above primaryRanges.
        int compatibility = (Build.VERSION.SDK_INT >= 36 && arr && isValidHz(hz))
                ? FRAME_RATE_COMPATIBILITY_AT_LEAST
                : Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
        voteWithCompatibility(hz, compatibility);
    }

    @android.annotation.SuppressLint("WrongConstant")
    private void voteWithCompatibility(float hz, int compatibility) {
        if (Build.VERSION.SDK_INT < 30 || target == null || !target.isValid()) return;
        if (!isValidHz(hz)) {
            hz = 0f;
            compatibility = Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
        }
        if (hz == voted && compatibility == votedCompatibility) return;
        try {
            target.setFrameRate(hz, compatibility);
            voted = hz;
            votedCompatibility = compatibility;
        } catch (IllegalArgumentException | IllegalStateException ignored) {
        }
    }

    @Override public void onDisplayAdded(int id) {}
    @Override public void onDisplayRemoved(int id) {}
    @Override public void onDisplayChanged(int id) {
        Display display = getDisplay();
        if (display != null && display.getDisplayId() == id) refreshRate();
    }

    private void postVsync() {
        if (Build.VERSION.SDK_INT >= 33 && vsync != null) vsync.post(clock);
        else clock.postFrameCallback(frame);
    }

    private void removeVsync() {
        if (Build.VERSION.SDK_INT >= 33 && vsync != null) vsync.remove(clock);
        else clock.removeFrameCallback(frame);
    }

    private void armVsync() {
        if (!visible || !ready || scheduled || deferredNs != 0) return;
        scheduled = true;
        postVsync();
    }

    private void cancelWake() {
        if (wakeScheduledAtMs != 0L) {
            main.removeCallbacks(delayedWake);
            wakeScheduledAtMs = 0L;
        }
    }

    private void scheduleWake(long wakeNs, long sampledAtNs) {
        if (wakeNs == WAKE_UNREPORTED) return;
        if (wakeNs == WAKE_NONE) {
            cancelWake();
            return;
        }
        if (!visible || !ready || worker == null) return;
        if (wakeNs <= 0L) {
            requestFrame();
            return;
        }
        long elapsedNs = System.nanoTime() - sampledAtNs;
        if (elapsedNs < 0L) elapsedNs = 0L;
        if (elapsedNs >= wakeNs) {
            requestFrame();
            return;
        }
        long remNs = wakeNs - elapsedNs;
        long delayMs = (remNs - 1L) / 1_000_000L + 1L;
        if (delayMs > MAX_WAKE_DELAY_MS) delayMs = MAX_WAKE_DELAY_MS;
        long nowMs = SystemClock.uptimeMillis();
        long targetMs = nowMs > Long.MAX_VALUE - delayMs ? Long.MAX_VALUE : nowMs + delayMs;
        if (targetMs == wakeScheduledAtMs) return;
        main.removeCallbacks(delayedWake);
        wakeScheduledAtMs = targetMs;
        main.postAtTime(delayedWake, targetMs);
    }

    /** Request a single display tick on the UI thread. */
    public void requestFrame() {
        pending = true;
        armVsync();
        if (scheduled || deferredNs != 0) cancelWake();
    }

    private long frameIntervalNs() {
        Display display = getDisplay();
        float hz = display == null ? 60f : display.getRefreshRate();
        if (!isValidHz(hz)) hz = 60f;
        long interval = Math.round(1_000_000_000.0 / hz);
        return Math.max(MIN_FRAME_INTERVAL_NS, Math.min(MAX_FRAME_INTERVAL_NS, interval));
    }

    private boolean drewThisVsync(long nowNs) {
        return inFlightStartNs != 0 && nowNs - inFlightStartNs < frameIntervalNs() / 2;
    }

    private static boolean awaitUntil(CountDownLatch latch, long deadlineNs) {
        if (latch == null) return true;
        long remaining = deadlineNs - System.nanoTime();
        if (remaining <= 0) return latch.getCount() == 0;
        try {
            return latch.await(remaining, TimeUnit.NANOSECONDS);
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            return latch.getCount() == 0;
        }
    }

    private void deferFrame(long ns) {
        if (!visible || !ready || worker == null) return;
        if (deferredNs == 0) {
            deferredNs = ns;
            main.post(flushDeferred);
        }
    }

    // Queue a tick directly behind the EDGES/IME events on the same vsync
    // instead of waiting for a worker -> main -> next-vsync round trip.
    // During onProgress, wait briefly for the worker to present before
    // ViewRootImpl's traversal submits the IME leash transaction, so both
    // surfaces target the same vsync without queuing extra FIFO buffers.
    private void drawInsetsFrame(boolean sync) {
        if (!visible || !ready || worker == null) return;
        long intervalNs = frameIntervalNs();
        long budgetMs = Math.min(IME_SYNC_WAIT_MS, Math.max(1L, intervalNs / 1_000_000L - 3L));
        long entryNs = System.nanoTime();
        long deadlineNs = entryNs + budgetMs * 1_000_000L;
        int targetSeq;
        synchronized (insetsLock) {
            targetSeq = insetsSeq;
        }
        boolean sameVsync = inFlightStartNs != 0 && entryNs - inFlightStartNs < intervalNs / 2;
        if (inFlight) {
            if (!sync) {
                pending = true;
                return;
            }
            boolean done = awaitUntil(inFlightDone, deadlineNs);
            if (!done) {
                // Worker is still presenting an earlier frame; let it finish
                // without stacking a second buffer into the FIFO swapchain.
                pending = true;
                return;
            }
            if (inFlightInsetsSeq != null && inFlightInsetsSeq[0] >= targetSeq) {
                if (inFlightImeMoving) editor.commitImeMove(true);
                else if (imeAnimations > 0) pending = true;
                deferredNs = 0;
                main.removeCallbacks(flushDeferred);
                return;
            }
            if (sameVsync) {
                // A frame was already presented on this vsync; wait for the
                // next vsync instead of adding a frame of FIFO backlog.
                pending = true;
                return;
            }
        } else if (sameVsync) {
            // An earlier frame already started and finished on this vsync;
            // defer to the next vsync to keep FIFO swapchain depth at zero.
            deferredNs = 0;
            main.removeCallbacks(flushDeferred);
            requestFrame();
            return;
        }
        long ns = deferredNs != 0 ? deferredNs : System.nanoTime();
        deferredNs = 0;
        main.removeCallbacks(flushDeferred);
        if (scheduled) {
            removeVsync();
            scheduled = false;
        }
        // Do not shift BloodEditor synchronously here: its ViewRootImpl draw
        // would lead the asynchronous SurfaceView frame by a vsync. While the
        // IME moves, BloodEditor hands painting back to the SurfaceView so the
        // field text and its card always move in the same frame.
        drawFrame(ns);
        if (sync && awaitUntil(inFlightDone, deadlineNs) && inFlightImeMoving) {
            editor.commitImeMove(true);
        }
    }

    private void stopFrames() {
        main.removeCallbacks(releaseRate);
        main.removeCallbacks(expireTouch);
        main.removeCallbacks(flushDeferred);
        cancelWake();
        releaseScheduledAtMs = 0L;
        holdUntilMs = 0L;
        lastTouchMoveMs = 0L;
        deferredNs = 0;
        pendingVsyncNs = 0L;
        inFlightStartNs = 0;
        touching = touchStationary = flinging = animating = sceneAnimating = rateActive = boosting = false;
        flingSpeedDpPerSec = 0f;
        syncReaderMotion();
        vote(0f, false);
        removeVsync();
        scheduled = false;
        stopTouch(false);
    }

    private final VsyncApi33 vsync = Build.VERSION.SDK_INT >= 33 ? new VsyncApi33(this) : null;
    private final Choreographer.FrameCallback frame = ns -> onVsync(ns, 0L);

    private void onVsync(long ns, long deadlineNs) {
        scheduled = false;
        applyVsyncDeadline(ns, deadlineNs);
        if (!visible || !ready || worker == null) return;
        if (inFlight) {
            // Keep at most one pending vsync timestamp so a frame finishing
            // just after the vsync callback can start right away instead of
            // waiting a full extra refresh.
            pendingVsyncNs = ns;
            if (pending || flinging || animating || imeStepActive) armVsync();
            return;
        }
        if (!pending) return;
        if (imeAnimating || imeAnimations > 0) {
            // CALLBACK_ANIMATION runs before CALLBACK_INSETS_ANIMATION inside
            // the same Choreographer.doFrame. Let onProgress trigger the draw
            // with this vsync's inset; flushDeferred runs right after doFrame
            // if an interactive drag is stationary and emits no onProgress.
            deferFrame(ns);
            return;
        }
        boolean keepArmed = flinging || animating || imeStepActive;
        drawFrame(ns);
        if (keepArmed) armVsync();
    }

    private int tick(Handler owner, long ns, boolean[] live) {
        try {
            return callEvent(owner, TICK, 0, 0, 0, ns, null, live);
        } finally {
            finishGpuWork(live);
        }
    }

    private void drawFrame(long rawNs) {
        final long ns = Math.max(lastFrameNs, rawNs);
        lastFrameNs = ns;
        flushMove();
        pending = false;
        pendingVsyncNs = 0L;
        inFlight = true;
        final long frameId = ++nextFrameId;
        inFlightId = frameId;
        inFlightStartNs = System.nanoTime();
        final CountDownLatch presented = new CountDownLatch(1);
        final int[] seenSeq = new int[] { -1 };
        inFlightDone = presented;
        inFlightInsetsSeq = seenSeq;
        advanceImeStep(ns);
        boolean afterTab = changingFocus;
        final boolean frameImeMoving = imeAnimations > 0 || imeStepActive;
        inFlightImeMoving = frameImeMoving;
        final long intervalNs = frameIntervalNs();
        boolean[] live = surfaceLive;
        Handler owner = worker;
        owner.post(() -> {
            final long workStartNs = System.nanoTime();
            syncHintTarget(workStartNs);
            final boolean moving;
            final float flingDpPerSec;
            final boolean rendered;
            final int flags;
            final long wakeNs;
            final long wakeSampleNs;
            final long rateHint;
            try {
                seenSeq[0] = drainInsets(owner, false);
                boolean hadDragMove = scrolledSinceTick;
                scrolledSinceTick = false;
                if (visible && ready) advanceFling(owner, ns, intervalNs, hadDragMove);
                moving = coasting();
                if (moving) {
                    float d = density;
                    float speedPx = (float) Math.hypot(horizontal.viewportSpeed(), vertical.viewportSpeed());
                    flingDpPerSec = (d > 0f && Float.isFinite(d) && Float.isFinite(speedPx)) ? speedPx / d : 0f;
                } else {
                    flingDpPerSec = 0f;
                }
                rendered = visible && ready && configured;
                if (rendered && reader.enabled && !afterTab && !readerUrgent
                        && readerDeferDelayMs(SystemClock.uptimeMillis()) > 0L) {
                    setReaderSyncDeferred(owner, true);
                }
                flags = rendered ? tick(owner, ns, live) : 0;
                wakeNs = rendered ? nextWakeDelayNs(token) : WAKE_UNREPORTED;
                wakeSampleNs = wakeNs > 0L ? System.nanoTime() : 0L;
                rateHint = rendered ? frameRateHint(token) : RATE_HINT_UNREPORTED;
            } finally {
                presented.countDown();
            }
            if ((flags & SNAPSHOT) != 0) snapshot();
            if (visible && ready) reportBack(owner, flags);
            // A long press asks for the finger after it came down. It gets every move unless a scroll has begun.
            if (velocity != null && !scrolling && (flags & CAPTURE) != 0) scrubbing = true;
            boolean readerBusy = velocity != null || moving || frameImeMoving || (flags & FRAME) != 0;
            byte[] tree = sampleReader(owner, live, readerBusy, afterTab);
            byte[] state = (flags & 2) != 0 ? editorState(token) : null;
            android.graphics.Typeface font = state == null ? null : typeface(token, state[68] & 255);
            boolean hasSpans = state != null && state.length >= 96
                    && (state[92] | state[93] | state[94] | state[95]) != 0;
            android.graphics.Typeface mediumFont = hasSpans ? typeface(token, 1) : null;
            if (rendered && Build.VERSION.SDK_INT >= 31 && hint != null) {
                long waitNs = lastFrameWaitNs(token);
                if (waitNs >= 0L) {
                    long nowNs = System.nanoTime();
                    long workNs = (nowNs - workStartNs) - waitNs;
                    if (workNs > 0L) reportHintWork(workNs, nowNs);
                }
            }
            main.post(() -> {
                if (worker != owner) return;
                boolean currentSurface = visible && ready && surfaceLive == live;
                if (currentSurface) {
                    applyRateHint(rateHint);
                    flinging = moving;
                    flingSpeedDpPerSec = flingDpPerSec;
                    sceneAnimating = (flags & FRAME) != 0;
                    animating = pending || sceneAnimating;
                    updateRate();
                    editor.sync(state, density, font, mediumFont);
                    if (frameImeMoving) editor.commitImeMove(true);
                    else if (imeAnimations == 0 && !imeStepActive) editor.commitImeMove(false);
                    if (afterTab) resumeKeys();
                }
                if (inFlightId == frameId) {
                    inFlight = false;
                    inFlightDone = null;
                    inFlightInsetsSeq = null;
                    inFlightImeMoving = false;
                    long missedNs = pendingVsyncNs;
                    pendingVsyncNs = 0L;
                    boolean wantsMore = pending || (flags & FRAME) != 0 || moving || imeStepActive || wakeNs == 0L;
                    if (wantsMore) {
                        if (currentSurface && missedNs != 0L && !imeAnimating && imeAnimations == 0 && deferredNs == 0) {
                            cancelWake();
                            boolean keepArmed = flinging || animating || imeStepActive;
                            drawFrame(missedNs);
                            if (keepArmed) armVsync();
                        } else {
                            requestFrame();
                        }
                    } else {
                        if (scheduled) {
                            removeVsync();
                            scheduled = false;
                        }
                        if (currentSurface) {
                            scheduleWake(wakeNs, wakeSampleNs);
                        }
                    }
                }
                if (currentSurface && tree != null) reader.update(tree, density);
            });
        });
    }

    private VelocityTracker velocity;

    private float x, y;
    private boolean scrolling, scrubbing, scrolledSinceTick;
    private int flingX, flingY;

    private void stopTouch() {
        stopTouch(true);
    }

    private void stopTouch(boolean refresh) {
        clearIntercept();
        main.removeCallbacks(expireTouch);
        touching = touchStationary = flinging = false;
        flingSpeedDpPerSec = 0f;
        if (refresh) updateRate();
        if (latestMove != null) {
            latestMove.recycle();
            latestMove = null;
        }
        long ns = System.nanoTime();
        if (worker != null) worker.post(() -> cancelTouch(ns));
    }

    private void cancelTouch(long ns) {
        boolean wasDeferred = (velocity != null && (scrolling || scrubbing)) || coasting();
        if (coasting()) {
            horizontal.finish();
            vertical.finish();
            send(SCROLL, PRECISE | CANCELLED << 19, 0, 0, ns, null);
        }
        if (velocity != null) {
            if (scrolling) send(SCROLL, PRECISE | CANCELLED << 16, 0, 0, ns, null);
            else send(BLUR, 0, 0, 0, ns, null);
            velocity.recycle();
            velocity = null;
        }
        span = 0;
        dragging = scrolling = scrubbing = scrolledSinceTick = false;
        if (wasDeferred) flushDeferredReader();
    }

    // Matches android.widget.OverScroller.SplineOverScroller (and Compose's
    // AndroidFlingSpline), stepped with Choreographer's nanosecond frame time
    // so 60/90/120 Hz flings neither jitter on the render thread nor round to 1 ms.
    private static final class FlingAxis {
        private static final float INFLEXION = 0.35f;
        private static final float START_TENSION = 0.5f;
        private static final float END_TENSION = 1.0f;
        private static final float P1 = START_TENSION * INFLEXION;
        private static final float P2 = 1.0f - END_TENSION * (1.0f - INFLEXION);
        private static final float DECELERATION_RATE = (float)(Math.log(0.78) / Math.log(0.9));
        private static final int SAMPLES = 100;
        private static final float[] SPLINE = new float[SAMPLES + 1];

        static {
            float xMin = 0.0f;
            for (int i = 0; i < SAMPLES; i++) {
                float alpha = (float)i / SAMPLES;
                float xMax = 1.0f;
                float x, coef;
                while (true) {
                    x = xMin + (xMax - xMin) / 2.0f;
                    coef = 3.0f * x * (1.0f - x);
                    float tx = coef * ((1.0f - x) * P1 + x * P2) + x * x * x;
                    if (Math.abs(tx - alpha) < 1e-5f) break;
                    if (tx > alpha) xMax = x;
                    else xMin = x;
                }
                SPLINE[i] = coef * ((1.0f - x) * START_TENSION + x) + x * x * x;
            }
            SPLINE[SAMPLES] = 1.0f;
        }

        boolean finished = true;
        int position;
        private boolean started;
        private long startNs;
        private double durationNs;
        private double distance;
        private float velocity;

        void fling(int initialVelocity, float density) {
            finish();
            if (initialVelocity == 0 || !(density > 0)) return;
            float friction = ViewConfiguration.getScrollFriction();
            float physicalCoeff = SensorManager.GRAVITY_EARTH * 39.37f * (density * 160.0f) * 0.84f;
            double l = Math.log(INFLEXION * Math.abs((double)initialVelocity) / (friction * physicalCoeff));
            double decelMinusOne = DECELERATION_RATE - 1.0;
            durationNs = 1_000_000_000.0 * Math.exp(l / decelMinusOne);
            double total = friction * physicalCoeff * Math.exp(DECELERATION_RATE / decelMinusOne * l);
            distance = initialVelocity < 0 ? -total : total;
            if (!(durationNs > 0) || Math.round(distance) == 0) {
                finish();
                return;
            }
            velocity = initialVelocity;
            finished = false;
        }

        void update(long frameNs, long intervalNs, boolean hadDragMove) {
            if (finished) return;
            if (!started) {
                started = true;
                if (hadDragMove) {
                    startNs = frameNs;
                    return;
                }
                // ACTION_UP arrived without a drag delta on this vsync; step one
                // frame interval right away instead of dropping a vsync at lift.
                startNs = frameNs - intervalNs;
            }
            long elapsedNs = frameNs - startNs;
            if (elapsedNs <= 0) return;
            if (elapsedNs >= durationNs) {
                position = (int)Math.round(distance);
                velocity = 0;
                finished = true;
                return;
            }
            double t = elapsedNs / durationNs;
            int index = (int)(SAMPLES * t);
            double distanceCoef = 1.0;
            double velocityCoef = 0.0;
            if (index < SAMPLES) {
                double tInf = (double)index / SAMPLES;
                double tSup = (double)(index + 1) / SAMPLES;
                double dInf = SPLINE[index];
                double dSup = SPLINE[index + 1];
                velocityCoef = (dSup - dInf) / (tSup - tInf);
                distanceCoef = dInf + (t - tInf) * velocityCoef;
            }
            position = (int)Math.round(distanceCoef * distance);
            velocity = (float)(velocityCoef * distance * 1_000_000_000.0 / durationNs);
        }

        float viewportSpeed() {
            return finished ? 0 : -velocity;
        }

        void finish() {
            finished = true;
            started = false;
            startNs = 0;
            durationNs = 0;
            distance = 0;
            position = 0;
            velocity = 0;
        }
    }

    private boolean coasting() {
        return !horizontal.finished || !vertical.finished;
    }

    private static byte[] speeds(float vx, float vy) {
        return ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                .putFloat(vx).putFloat(vy).array();
    }

    private void finishFling(long ns) {
        horizontal.finish();
        vertical.finish();
        send(SCROLL, PRECISE | ENDED << 19, 0, 0, ns, null);
    }

    private void advanceFling(Handler owner, long ns, long intervalNs, boolean hadDragMove) {
        if (!coasting()) return;
        horizontal.update(ns, intervalNs, hadDragMove);
        vertical.update(ns, intervalNs, hadDragMove);
        int nextX = horizontal.position, nextY = vertical.position;
        if (coasting() && nextX == flingX && nextY == flingY) return;
        int phase = coasting() ? CHANGED : ENDED;
        byte[] speed = phase == ENDED ? null : speeds(horizontal.viewportSpeed(), vertical.viewportSpeed());
        int flags = dispatch(owner, SCROLL, PRECISE | phase << 19,
                dp(nextX) - dp(flingX), dp(nextY) - dp(flingY), ns, speed, !configured);
        if (phase == CHANGED && ((flags & STOP_FLING) != 0 || (flags & FRAME) == 0)) {
            finishFling(ns);
        }
        flingX = nextX;
        flingY = nextY;
    }

    // Keep the samples for VelocityTracker, but deliver a single displacement
    // to Blood per refresh. A terminal event must never pass a pending move.
    private MotionEvent latestMove;

    private void flushMove() {
        if (latestMove == null) return;
        MotionEvent move = latestMove;
        latestMove = null;
        postTouch(move, false);
    }

    private static final float SELECTION_HANDLE_REACH_DP = 24f;
    private MotionEvent interceptDown;
    private int interceptPointerId;
    private boolean interceptHadSelection;
    private int interceptSelStart, interceptSelEnd;

    private void clearIntercept() {
        if (interceptDown != null) {
            interceptDown.recycle();
            interceptDown = null;
        }
    }

    private boolean pointInEditor(float px, float py) {
        float lx = px - editor.getX();
        float ly = py - editor.getY();
        if (lx < 0 || ly < 0 || lx >= editor.getWidth() || ly >= editor.getHeight()) return false;
        android.graphics.Rect clip = editor.getClipBounds();
        return clip == null || (lx >= clip.left && lx < clip.right && ly >= clip.top && ly < clip.bottom);
    }

    private boolean nearEditorSelection(float px, float py) {
        if (!editor.hasSelection()) return false;
        android.text.Layout layout = editor.getLayout();
        if (layout == null) return true;
        float reach = SELECTION_HANDLE_REACH_DP * density;
        float lx = px - editor.getX() - editor.getTotalPaddingLeft() + editor.getScrollX();
        float ly = py - editor.getY() - editor.getTotalPaddingTop() + editor.getScrollY();
        return nearOffset(layout, editor.getSelectionStart(), lx, ly, reach)
                || nearOffset(layout, editor.getSelectionEnd(), lx, ly, reach);
    }

    private static boolean nearOffset(android.text.Layout layout, int offset, float lx, float ly, float reach) {
        if (offset < 0 || offset > layout.getText().length()) return false;
        int line = layout.getLineForOffset(offset);
        float cx = layout.getPrimaryHorizontal(offset);
        float top = layout.getLineTop(line);
        float bottom = layout.getLineBottom(line);
        return lx >= cx - reach && lx <= cx + reach && ly >= top - reach && ly <= bottom + reach;
    }

    @Override public void requestDisallowInterceptTouchEvent(boolean disallowIntercept) {
        if (disallowIntercept) clearIntercept();
        super.requestDisallowInterceptTouchEvent(disallowIntercept);
    }

    @Override public boolean onInterceptTouchEvent(MotionEvent e) {
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            clearIntercept();
            if (!ready || editor.getVisibility() != VISIBLE || !editor.hasFocus()) return false;
            if (e.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE) return false;
            if (!pointInEditor(e.getX(), e.getY())) return false;
            if (nearEditorSelection(e.getX(), e.getY())) return false;
            interceptDown = MotionEvent.obtain(e);
            interceptPointerId = e.getPointerId(0);
            interceptHadSelection = editor.hasSelection();
            interceptSelStart = editor.getSelectionStart();
            interceptSelEnd = editor.getSelectionEnd();
            return false;
        }
        if (interceptDown == null) return false;
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL
                || action == MotionEvent.ACTION_POINTER_DOWN) {
            clearIntercept();
            return false;
        }
        if (action != MotionEvent.ACTION_MOVE) return false;
        if (!ready || e.getPointerCount() != 1 || e.getPointerId(0) != interceptPointerId
                || editor.getVisibility() != VISIBLE || !editor.hasFocus()) {
            clearIntercept();
            return false;
        }
        if (e.getEventTime() - interceptDown.getEventTime() >= ViewConfiguration.getLongPressTimeout()) {
            clearIntercept();
            return false;
        }
        if (editor.hasSelection() && (!interceptHadSelection
                || editor.getSelectionStart() != interceptSelStart
                || editor.getSelectionEnd() != interceptSelEnd)) {
            clearIntercept();
            return false;
        }
        float dx = e.getX() - interceptDown.getX();
        float dy = e.getY() - interceptDown.getY();
        if (Math.hypot(dx, dy) <= config.getScaledTouchSlop()) return false;
        MotionEvent down = interceptDown;
        interceptDown = null;
        if (Math.abs(dx) <= Math.abs(dy) || editor.canScrollHorizontally(dx > 0 ? -1 : 1)) {
            down.recycle();
            return false;
        }
        // ViewGroup cancels the child and skips onTouchEvent for this MOVE.
        queueTouch(down, true);
        down.recycle();
        queueTouch(e, false);
        return true;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) clearIntercept();
        return queueTouch(e, false);
    }

    private boolean queueTouch(MotionEvent e, boolean fromEditor) {
        if (!ready) return false;
        noteTouch(e);
        if (e.getActionMasked() == MotionEvent.ACTION_MOVE && e.getPointerCount() == 1) {
            if (latestMove != null && latestMove.getPointerId(0) == e.getPointerId(0)) {
                for (int i = 0; i < e.getHistorySize(); i++) {
                    latestMove.addBatch(e.getHistoricalEventTime(i), e.getHistoricalX(i),
                            e.getHistoricalY(i), e.getHistoricalPressure(i), e.getHistoricalSize(i), e.getMetaState());
                }
                latestMove.addBatch(e.getEventTime(), e.getX(), e.getY(), e.getPressure(), e.getSize(), e.getMetaState());
                return true;
            }
            flushMove();
            latestMove = MotionEvent.obtain(e);
            requestFrame();
            return true;
        }
        flushMove();
        postTouch(MotionEvent.obtain(e), fromEditor);
        requestFrame();
        return true;
    }

    private void postTouch(MotionEvent copy, boolean fromEditor) {
        Handler owner = worker;
        editor.afterTyping(() -> {
            if (worker != owner || !ready) {
                copy.recycle();
                return;
            }
            owner.post(() -> {
                handleTouch(owner, copy, fromEditor);
                copy.recycle();
            });
        });
    }

    private float span;
    private int centerX, centerY;
    private void pinch(MotionEvent e, long ns) {
        int action = e.getActionMasked();
        if (e.getPointerCount() != 2 || action == MotionEvent.ACTION_POINTER_UP ||
                action == MotionEvent.ACTION_CANCEL) {
            span = 0;
            return;
        }
        float dx = e.getX(1) - e.getX(0);
        float dy = e.getY(1) - e.getY(0);
        float next = (float)Math.hypot(dx, dy);
        float ratio = span > 0 && next > 0 ? next / span : 1;
        int cx = dp(e.getX(0) + dx / 2);
        int cy = dp(e.getY(0) + dy / 2);
        byte[] pan = null;
        if (action == MotionEvent.ACTION_MOVE && span > 0) {
            pan = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                    .putInt(cx - centerX).putInt(cy - centerY).array();
        }
        span = next;
        centerX = cx;
        centerY = cy;
        send(PINCH, Float.floatToIntBits(ratio), cx, cy, ns, pan);
    }

    private void moveTouch(float ex, float ey, float d, long ns) {
        float dx = ex - x, dy = ey - y;
        if (!scrolling && !scrubbing) {
            int slop = config.getScaledTouchSlop();
            double dist = Math.hypot(dx, dy);
            if (dist <= slop) return;
            scrubbing = dragging && Math.abs(dx) >= Math.abs(dy);
            if (dragging && !scrubbing) send(BLUR, 0, 0, 0, ns, null);
            if (!scrubbing) {
                float shift = (float)(slop / dist);
                x += dx * shift;
                y += dy * shift;
            }
        }
        if (scrubbing) {
            send(MOVE, 0, Math.round(16 * ex / d), Math.round(16 * ey / d), ns, null);
        } else {
            int ddx = Math.round(16 * ex / d) - Math.round(16 * x / d);
            int ddy = Math.round(16 * ey / d) - Math.round(16 * y / d);
            if (!scrolling || ddx != 0 || ddy != 0) {
                send(SCROLL, PRECISE | (scrolling ? CHANGED : BEGAN) << 16, ddx, ddy, ns, null);
                if (ddx != 0 || ddy != 0) scrolledSinceTick = true;
                scrolling = true;
            }
            x = ex;
            y = ey;
        }
    }

    private void handleTouch(Handler owner, MotionEvent e, boolean fromEditor) {
        long ns = e.getEventTime() * 1000000L;
        int action = e.getActionMasked();
        float d = density;
        float ex = e.getX(), ey = e.getY();
        boolean finitePos = Float.isFinite(ex) && Float.isFinite(ey);
        boolean validDensity = d > 0f && Float.isFinite(d);
        if (action == MotionEvent.ACTION_DOWN) {
            cancelTouch(ns);
            if (!finitePos || !validDensity) return;
            x = ex;
            y = ey;
            velocity = VelocityTracker.obtain();
            int mods = e.getPointerCount() == 0 || e.getToolType(0) != MotionEvent.TOOL_TYPE_FINGER
                    ? NON_FINGER : 0;
            send(DOWN, mods, Math.round(16 * x / d), Math.round(16 * y / d), ns, null);
            if (fromEditor && !dragging) {
                cancelTouch(ns);
                return;
            }
        }
        if (action == MotionEvent.ACTION_POINTER_DOWN) cancelTouch(ns);
        if (e.getPointerCount() > 1) {
            pinch(e, ns);
            return;
        }
        if (velocity == null) return;
        if (action == MotionEvent.ACTION_CANCEL) {
            cancelTouch(ns);
            return;
        }
        if (finitePos) velocity.addMovement(e);
        if (action == MotionEvent.ACTION_MOVE) {
            if (finitePos && validDensity) moveTouch(ex, ey, d, ns);
        } else if (action == MotionEvent.ACTION_UP) {
            // A quick swipe may arrive as just DOWN and UP.
            if (finitePos && validDensity && !scrubbing && (ex != x || ey != y)) moveTouch(ex, ey, d, ns);
            boolean wasDragging = scrolling || scrubbing;
            if (scrolling) {
                velocity.computeCurrentVelocity(1000, config.getScaledMaximumFlingVelocity());
                int vx = (int)velocity.getXVelocity(), vy = (int)velocity.getYVelocity();
                byte[] speed = speeds(-vx, -vy);
                int flags = dispatch(owner, SCROLL, PRECISE | ENDED << 16, 0, 0, ns, speed);
                if (validDensity && (flags & STOP_FLING) == 0 && Math.hypot(vx, vy) >= config.getScaledMinimumFlingVelocity()) {
                    flingX = flingY = 0;
                    flags = dispatch(owner, SCROLL, PRECISE | BEGAN << 19, 0, 0, ns, speed);
                    if ((flags & STOP_FLING) != 0) {
                        finishFling(ns);
                    } else {
                        horizontal.fling(vx, d);
                        vertical.fling(vy, d);
                        if (coasting()) main.post(this::requestFrame);
                        else finishFling(ns);
                    }
                }
            } else if (finitePos && validDensity) {
                send(UP, 0, Math.round(16 * ex / d), Math.round(16 * ey / d), ns, null);
            } else {
                cancelTouch(ns);
                return;
            }
            velocity.recycle();
            velocity = null;
            if (wasDragging && !coasting()) flushDeferredReaderNow(owner);
        }
    }

    @Override public boolean onHoverEvent(MotionEvent e) {
        boolean exit = e.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT;
        send(MOVE, 0, exit ? -16 : dp(e.getX()), exit ? -16 : dp(e.getY()), e.getEventTime() * 1000000L, null);
        return true;
    }

    @Override public boolean onGenericMotionEvent(MotionEvent e) {
        if (e.getActionMasked() != MotionEvent.ACTION_SCROLL) return super.onGenericMotionEvent(e);
        noteInputBoost();
        long ns = e.getEventTime() * 1000000L;
        send(MOVE, 0, dp(e.getX()), dp(e.getY()), ns, null);
        send(SCROLL, 0, dp(-e.getAxisValue(MotionEvent.AXIS_HSCROLL) * config.getScaledHorizontalScrollFactor()),
                dp(e.getAxisValue(MotionEvent.AXIS_VSCROLL) * config.getScaledVerticalScrollFactor()), ns, null);
        return true;
    }
}
