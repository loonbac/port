package org.bloodlang.ui;

import android.content.Context;
import android.graphics.Insets;
import android.hardware.SensorManager;
import android.hardware.display.DisplayManager;
import android.view.Display;
import android.os.Build;
import android.os.Bundle;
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
import android.view.WindowInsetsController;
import android.widget.FrameLayout;

import android.view.KeyEvent;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Load the application's Blood library before constructing this view. */
public final class BloodView extends FrameLayout implements SurfaceHolder.Callback, DisplayManager.DisplayListener {
    private static native long open(Context context, byte[] state, boolean encoded, boolean translucent);
    private static native android.graphics.Typeface typeface(long token, int face);
    private static native void close(long token);
    private static native boolean window(long token, Surface surface, int w, int h, float scale);
    private static native int event(long token, int kind, int mods, int a, int b, long ns, byte[] text, boolean[] surface, boolean reduced);
    final BloodEditor editor;
    private static native byte[] readerState(long token);
    private static native byte[] editorState(long token);
    private static native byte[] save(long token);

    private static final int TICK = 1, RESIZE = 2, MOVE = 3, DOWN = 4, UP = 5, SCROLL = 6;
    private static final int BLUR = 12, FOCUS = 13;
    private static final int EDGES = 257, PINCH = 259, IME = 268;
    private static final int FRAME = 1, SNAPSHOT = 4, DRAGGING = 16, BACK = 32, CAPTURE = 64;
    private static final int PREVIEW = 128, BACK_GESTURE = 267;
    private static final int BEGAN = 2, CHANGED = 3, ENDED = 5, CANCELLED = 6;
    private static final int PRECISE = 1 << 22;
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
    private boolean[] surfaceLive;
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
    // Unanimated docked IME height step smoothing (0.5 < |step| <= 80 dp):
    // hold one frame, then settle on a 0.34 s critically damped spring.
    private static final float IME_STEP_MIN_DP = 0.5f;
    private static final float IME_STEP_MAX_DP = 80f;
    private static final double IME_STEP_DURATION_S = 0.34;
    private boolean imeStepActive, imeStepWaitFrame;
    private float imeStepHoldPx, imeStepVelPx, imeStepScale = 1f;
    private int lastEmittedImeHoldPx;
    private long imeStepLastNs;
    private long deferredNs, lastFrameNs;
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
    private Boolean darkIcons;
    private WindowInsets edges;
    private int animations;
    // Only accessed by the render thread, including during save and detach.
    private long token;
    private boolean configured, dragging;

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

            @Override public void onPrepare(WindowInsetsAnimation animation) {
                animations++;
                if ((animation.getTypeMask() & WindowInsets.Type.ime()) != 0) {
                    imeAnimations++;
                    cancelImeStep();
                    // Schedule the handoff tick on the next vsync (or let a
                    // same-vsync onProgress drive it) so onPrepare never stacks
                    // a second buffer into the FIFO swapchain after doFrame.
                    if (editor.beginImeMove()) requestFrame();
                }
            }
            @Override public WindowInsetsAnimation.Bounds onStart(WindowInsetsAnimation animation,
                    WindowInsetsAnimation.Bounds bounds) {
                if ((animation.getTypeMask() & WindowInsets.Type.ime()) != 0) {
                    keyboard = animation;
                    imeAnimating = true;
                    low = bounds.getLowerBound().bottom;
                    high = bounds.getUpperBound().bottom;
                }
                return bounds;
            }
            @Override public WindowInsets onProgress(WindowInsets current, List<WindowInsetsAnimation> running) {
                updateEdges(current);
                if (keyboard != null && running.contains(keyboard)) {
                    reportKeyboard(current, 1);
                    drawInsetsFrame(true);
                }
                return current;
            }
            @Override public void onEnd(WindowInsetsAnimation animation) {
                boolean isIme = (animation.getTypeMask() & WindowInsets.Type.ime()) != 0;
                if (isIme && imeAnimations > 0) imeAnimations--;
                boolean wasKeyboard = keyboard == animation;
                if (wasKeyboard) {
                    keyboard = null;
                    imeAnimating = false;
                    reportKeyboard(getRootWindowInsets(), 0);
                }
                if (--animations == 0) updateEdges(getRootWindowInsets());
                if (wasKeyboard || (isIme && imeAnimations == 0)) drawInsetsFrame(false);
            }
        });
    }
    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        getContext().getSystemService(DisplayManager.class).registerDisplayListener(this, main);
        if (thread == null) {
            thread = new HandlerThread("BloodView");
            thread.start();
        }
        refreshRate();
        Context appContext = getContext().getApplicationContext();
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
            openHintSession(appContext);
        });
        worker = owner;
        reduced = !android.animation.ValueAnimator.areAnimatorsEnabled();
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
        }
        refreshRate();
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
            if (!configured) {
                post(() -> { if (worker == owner) ready = false; });
                return;
            }
            event(token, RESIZE, 0, Math.round(16 * w / d), Math.round(16 * h / d), System.nanoTime(), null, null, reduced);
        });
        accessChanged();
        cancelImeStep();
        edges = null;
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
        owner.post(() -> {
            cancelReaderFlush(owner);
            lastReaderSyncMs = 0;
            readerUrgent = false;
            closeHintSession();
            snapshot();
            if (token != 0) close(token);
            token = 0;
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
        editor.commitImeMove(false);
        animations = 0;
        getContext().getSystemService(DisplayManager.class).unregisterDisplayListener(this);
        super.onDetachedFromWindow();
    }

    @Override public void onVisibilityAggregated(boolean shown) {
        super.onVisibilityAggregated(shown);
        visible = shown;
        updateBack();
        if (shown) requestFrame();
        else stopFrames();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) {
            reduced = !android.animation.ValueAnimator.areAnimatorsEnabled();
            applyIcons();
        } else stopTouch();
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
        if (animations == 0) updateEdges(current, imeAnimations == 0);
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
        if (wasActive && imeAnimations == 0) editor.commitImeMove(false);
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
        } else {
            imeStepHoldPx = (float) x1;
            imeStepVelPx = (float) v1;
        }
        int holdPx = Math.round(imeStepHoldPx);
        if (holdPx != lastEmittedImeHoldPx || settled) {
            emitEdges(edges, holdPx);
        }
    }

    private void updateEdges(WindowInsets current) {
        updateEdges(current, false);
    }

    private void updateEdges(WindowInsets current, boolean allowStep) {
        if (!ready || current == null || current.equals(edges)) return;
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
        data.putInt(dp(current.getStableInsetTop()));
        data.position(16);
        data.putInt(dp(current.getStableInsetLeft())).putInt(0)
                .putInt(dp(current.getStableInsetRight())).putInt(dp(current.getStableInsetBottom()));
        DisplayCutout cutout = current.getDisplayCutout();
        if (cutout != null) {
            data.putInt(dp(cutout.getSafeInsetLeft())).putInt(dp(cutout.getSafeInsetTop()))
                    .putInt(dp(cutout.getSafeInsetRight())).putInt(dp(cutout.getSafeInsetBottom()));
        }
        if (current.getSystemWindowInsetBottom() > current.getStableInsetBottom())
            data.putInt(60, dp(current.getSystemWindowInsetBottom()));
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
    // Worker thread only.
    private long lastReaderSyncMs;
    private boolean readerDirty, readerFlushScheduled;
    private boolean[] readerLive;
    private final Runnable flushReader = this::runReaderFlush;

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
        readerDirty = false;
        readerLive = null;
        readerUrgent = false;
        lastReaderSyncMs = SystemClock.uptimeMillis();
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
        boolean due = lastReaderSyncMs == 0 || nowMs - lastReaderSyncMs >= READER_INTERVAL_MS;
        if (due || !busy || urgent || readerUrgent) {
            cancelReaderFlush(owner);
            readerUrgent = false;
            lastReaderSyncMs = nowMs;
            return readerState(token);
        }
        readerDirty = true;
        readerLive = live;
        if (!readerFlushScheduled) {
            readerFlushScheduled = true;
            long delay = Math.max(1L, READER_INTERVAL_MS - (nowMs - lastReaderSyncMs));
            owner.postDelayed(flushReader, delay);
        }
        return null;
    }

    void accessChanged() {
        if (reader.enabled) readerUrgent = true;
        if (ready) send(263, 0, reader.enabled ? 1 : 0, 0, System.nanoTime(), null);
    }

    void accessAction(int action, long key, String text) {
        readerUrgent = true;
        byte[] payload = text == null ? null : text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        send(action <= 2 ? 17 : 264, action, (int)key, (int)(key >>> 32), System.nanoTime(), payload);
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

    private int dispatch(Handler owner, int kind, int mods, int a, int b, long ns, byte[] bytes) {
        return dispatch(owner, kind, mods, a, b, ns, bytes, true);
    }

    private int dispatch(Handler owner, int kind, int mods, int a, int b, long ns, byte[] bytes, boolean request) {
        int flags = event(token, kind, mods, a, b, ns, bytes, null, reduced);
        if ((flags & SNAPSHOT) != 0) snapshot();
        reportBack(owner, flags);
        if (kind == DOWN) {
            dragging = (flags & DRAGGING) != 0;
            scrubbing = (flags & CAPTURE) != 0;
        }
        if (request && (flags & FRAME) != 0) main.post(() -> {
            if (worker == owner) requestFrame();
        });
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
    private Surface target;
    private float voted;
    private boolean touching, flinging, animating, boosting, boostAnimations = true;
    private final Runnable releaseRate = () -> {
        vote(0);
        refreshRate();
    };

    // ADPF render-thread session (API 31+). Session is owned by the worker
    // thread; desiredHintTargetNs is written on the UI thread.
    private static final long MIN_HINT_TARGET_NS = 4_000_000L;
    private static final long MAX_HINT_TARGET_NS = 16_666_667L;
    private volatile long desiredHintTargetNs = hintTargetNs(60f);
    private PerformanceHintManager.Session hintSession;
    private long appliedHintTargetNs;

    private static long hintTargetNs(float hz) {
        if (!(hz > 0f)) hz = 60f;
        long target = Math.round(850_000_000.0 / hz);
        return Math.max(MIN_HINT_TARGET_NS, Math.min(MAX_HINT_TARGET_NS, target));
    }

    private void openHintSession(Context context) {
        if (Build.VERSION.SDK_INT < 31 || context == null) return;
        try {
            PerformanceHintManager manager = context.getSystemService(PerformanceHintManager.class);
            if (manager == null) return;
            int tid = android.os.Process.myTid();
            if (tid <= 0) return;
            long target = desiredHintTargetNs;
            hintSession = manager.createHintSession(new int[] { tid }, target);
            appliedHintTargetNs = target;
        } catch (RuntimeException ignored) {
            hintSession = null;
        }
    }

    private void reportHintWork(long elapsedNs) {
        if (Build.VERSION.SDK_INT < 31 || hintSession == null || elapsedNs <= 0) return;
        try {
            long target = desiredHintTargetNs;
            if (target != appliedHintTargetNs) {
                hintSession.updateTargetWorkDuration(target);
                appliedHintTargetNs = target;
            }
            hintSession.reportActualWorkDuration(elapsedNs);
        } catch (RuntimeException ignored) {
        }
    }

    private void closeHintSession() {
        if (Build.VERSION.SDK_INT < 31 || hintSession == null) return;
        PerformanceHintManager.Session session = hintSession;
        hintSession = null;
        appliedHintTargetNs = 0;
        try {
            session.close();
        } catch (RuntimeException ignored) {
        }
    }

    /** UI thread: disable while only decorative animation needs ticks. */
    public void setBoostAnimations(boolean enabled) {
        boostAnimations = enabled;
        updateRate();
    }

    private void updateRate() {
        if (!visible || !ready || target == null || Build.VERSION.SDK_INT < 30) return;
        boolean active = touching || flinging || (animating && boostAnimations);
        if (active == boosting) return;
        boosting = active;
        if (active) {
            main.removeCallbacks(releaseRate);
            refreshRate();
        } else {
            main.postDelayed(releaseRate, 250);
        }
    }

    private void refreshRate() {
        Display display = getDisplay();
        if (display == null) return;
        Display.Mode current = display.getMode();
        float peak = current.getRefreshRate();
        for (Display.Mode mode : display.getSupportedModes()) {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                    && mode.getPhysicalHeight() == current.getPhysicalHeight()) {
                peak = Math.max(peak, mode.getRefreshRate());
            }
        }
        desiredHintTargetNs = hintTargetNs(boosting ? peak : display.getRefreshRate());
        if (boosting) vote(peak);
    }

    @android.annotation.SuppressLint("WrongConstant")
    private void vote(float hz) {
        if (Build.VERSION.SDK_INT < 30 || hz == voted || target == null || !target.isValid()) return;
        // Two arguments request seamless changes only. AT_LEAST (API 36) is
        // the UI compatibility value; keep compilation with SDK 30 possible.
        int compatibility = Build.VERSION.SDK_INT >= 36 && hz > 0 ? 2 : Surface.FRAME_RATE_COMPATIBILITY_DEFAULT;
        target.setFrameRate(hz, compatibility);
        voted = hz;
    }

    @Override public void onDisplayAdded(int id) {}
    @Override public void onDisplayRemoved(int id) {}
    @Override public void onDisplayChanged(int id) {
        refreshRate();
    }

    /** Request a single display tick on the UI thread. */
    public void requestFrame() {
        pending = true;
        if (!visible || !ready || scheduled || inFlight || deferredNs != 0) return;
        scheduled = true;
        clock.postFrameCallback(frame);
    }

    private long frameIntervalNs() {
        Display display = getDisplay();
        float hz = display == null ? 60f : display.getRefreshRate();
        if (!(hz > 0f)) hz = 60f;
        return Math.round(1_000_000_000.0 / hz);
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
        long budgetMs = Math.min(IME_SYNC_WAIT_MS, Math.max(4L, intervalNs / 1_000_000L - 3L));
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
            clock.removeFrameCallback(frame);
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
        main.removeCallbacks(flushDeferred);
        deferredNs = 0;
        inFlightStartNs = 0;
        touching = flinging = animating = boosting = false;
        vote(0);
        clock.removeFrameCallback(frame);
        scheduled = false;
        stopTouch();
    }

    private final Choreographer.FrameCallback frame = ns -> {
        if (imeAnimating || imeAnimations > 0) {
            // CALLBACK_ANIMATION runs before CALLBACK_INSETS_ANIMATION inside
            // the same Choreographer.doFrame. Let onProgress trigger the draw
            // with this vsync's inset; flushDeferred runs right after doFrame
            // if an interactive drag is stationary and emits no onProgress.
            scheduled = false;
            deferFrame(ns);
            return;
        }
        drawFrame(ns);
    };

    private int tick(long ns, boolean[] live) {
        try {
            return event(token, TICK, 0, 0, 0, ns, null, live, reduced);
        } finally {
            finishGpuWork(live);
        }
    }

    private void drawFrame(long rawNs) {
        final long ns = Math.max(lastFrameNs, rawNs);
        lastFrameNs = ns;
        flushMove();
        scheduled = pending = false;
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
            final boolean moving;
            final boolean rendered;
            final int flags;
            try {
                seenSeq[0] = drainInsets(owner, false);
                boolean hadDragMove = scrolledSinceTick;
                scrolledSinceTick = false;
                if (visible && ready) advanceFling(owner, ns, intervalNs, hadDragMove);
                moving = coasting();
                rendered = visible && ready && configured;
                flags = rendered ? tick(ns, live) : 0;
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
            if (rendered) reportHintWork(System.nanoTime() - workStartNs);
            main.post(() -> {
                if (worker != owner) return;
                boolean currentSurface = visible && ready && surfaceLive == live;
                if (currentSurface) {
                    flinging = moving;
                    animating = pending || (flags & FRAME) != 0 || imeAnimating || imeStepActive;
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
                    if (pending || (flags & FRAME) != 0 || moving || imeStepActive) requestFrame();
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
        clearIntercept();
        touching = flinging = false;
        updateRate();
        if (latestMove != null) {
            latestMove.recycle();
            latestMove = null;
        }
        long ns = System.nanoTime();
        if (worker != null) worker.post(() -> cancelTouch(ns));
    }

    private void cancelTouch(long ns) {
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
                dp(nextX) - dp(flingX), dp(nextY) - dp(flingY), ns, speed);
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
        int action = e.getActionMasked();
        touching = action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_CANCEL;
        updateRate();
        if (e.getActionMasked() == MotionEvent.ACTION_MOVE && e.getPointerCount() == 1) {
            if (latestMove != null) {
                for (int i = 0; i < e.getHistorySize(); i++) {
                    latestMove.addBatch(e.getHistoricalEventTime(i), e.getHistoricalX(i),
                            e.getHistoricalY(i), e.getHistoricalPressure(i), e.getHistoricalSize(i), e.getMetaState());
                }
                latestMove.addBatch(e.getEventTime(), e.getX(), e.getY(), e.getPressure(), e.getSize(), e.getMetaState());
                return true;
            }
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

    private void moveTouch(MotionEvent e, long ns) {
        float dx = e.getX() - x, dy = e.getY() - y;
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
            send(MOVE, 0, dp(e.getX()), dp(e.getY()), ns, null);
        } else {
            int ddx = dp(e.getX()) - dp(x), ddy = dp(e.getY()) - dp(y);
            send(SCROLL, PRECISE | (scrolling ? CHANGED : BEGAN) << 16, ddx, ddy, ns, null);
            if (ddx != 0 || ddy != 0) scrolledSinceTick = true;
            scrolling = true;
            x = e.getX();
            y = e.getY();
        }
    }

    private void handleTouch(Handler owner, MotionEvent e, boolean fromEditor) {
        long ns = e.getEventTime() * 1000000L;
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            cancelTouch(ns);
            x = e.getX();
            y = e.getY();
            velocity = VelocityTracker.obtain();
            send(DOWN, 0, dp(x), dp(y), ns, null);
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
        velocity.addMovement(e);
        if (action == MotionEvent.ACTION_CANCEL) cancelTouch(ns);
        else if (action == MotionEvent.ACTION_MOVE) moveTouch(e, ns);
        else if (action == MotionEvent.ACTION_UP) {
            // A quick swipe may arrive as just DOWN and UP.
            if (!scrubbing && (e.getX() != x || e.getY() != y)) moveTouch(e, ns);
            if (scrolling) {
                velocity.computeCurrentVelocity(1000, config.getScaledMaximumFlingVelocity());
                int vx = (int)velocity.getXVelocity(), vy = (int)velocity.getYVelocity();
                byte[] speed = speeds(-vx, -vy);
                int flags = dispatch(owner, SCROLL, PRECISE | ENDED << 16, 0, 0, ns, speed);
                if ((flags & STOP_FLING) == 0 && Math.hypot(vx, vy) >= config.getScaledMinimumFlingVelocity()) {
                    flingX = flingY = 0;
                    flags = dispatch(owner, SCROLL, PRECISE | BEGAN << 19, 0, 0, ns, speed);
                    if ((flags & STOP_FLING) != 0) {
                        finishFling(ns);
                    } else {
                        horizontal.fling(vx, density);
                        vertical.fling(vy, density);
                        if (coasting()) main.post(this::requestFrame);
                        else finishFling(ns);
                    }
                }
            } else send(UP, 0, dp(e.getX()), dp(e.getY()), ns, null);
            velocity.recycle();
            velocity = null;
        }
    }

    @Override public boolean onHoverEvent(MotionEvent e) {
        boolean exit = e.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT;
        send(MOVE, 0, exit ? -16 : dp(e.getX()), exit ? -16 : dp(e.getY()), e.getEventTime() * 1000000L, null);
        return true;
    }

    @Override public boolean onGenericMotionEvent(MotionEvent e) {
        if (e.getActionMasked() != MotionEvent.ACTION_SCROLL) return super.onGenericMotionEvent(e);
        long ns = e.getEventTime() * 1000000L;
        send(MOVE, 0, dp(e.getX()), dp(e.getY()), ns, null);
        send(SCROLL, 0, dp(-e.getAxisValue(MotionEvent.AXIS_HSCROLL) * config.getScaledHorizontalScrollFactor()),
                dp(e.getAxisValue(MotionEvent.AXIS_VSCROLL) * config.getScaledVerticalScrollFactor()), ns, null);
        return true;
    }
}
