package org.bloodlang.ui;

import android.graphics.Canvas;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.os.Build;
import android.text.Editable;
import android.text.InputType;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.TypefaceSpan;
import android.util.TypedValue;
import android.view.ActionMode;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.Menu;
import android.view.MenuItem;
import android.view.MotionEvent;
import android.view.ViewConfiguration;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.view.inputmethod.InputConnection;
import android.widget.EditText;
import android.widget.FrameLayout;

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
    private static final int ACTION_MASK = 0x3fffffff;
    private static final Rect EMPTY_CLIP = new Rect(0, 0, 0, 0);
    private static final byte[] EMPTY_SPANS = new byte[0];

    private final BloodView owner;
    private final InputMethodManager ime;
    private long field, revision;
    private int kind, action;
    private boolean updating, holdIme, heldDirty;
    private ActionMode activeActionMode;
    private float density;
    private int lastHeight;
    private int lastFace;
    private int lastCaret;
    private float lastSize, lastLine;
    private final ArrayList<Object> ownedSpans = new ArrayList<>();
    private byte[] lastSpans = EMPTY_SPANS;
    private String lastSpanText;
    private Typeface lastMediumFont;

    BloodEditor(BloodView owner) {
        super(owner.getContext());
        this.owner = owner;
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
            if (action == 3 && (event == null || !event.isCtrlPressed())) return false;
            if (event == null || event.getAction() == KeyEvent.ACTION_DOWN) submit();
            return true;
        });
        ActionMode.Callback guardActionMode = new ActionMode.Callback() {
            @Override public boolean onCreateActionMode(ActionMode mode, Menu menu) {
                if (holdIme) return false;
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

    @Override protected void onDraw(Canvas canvas) {
        if (holdIme) return;
        super.onDraw(canvas);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        if (holdIme) return false;
        return super.dispatchTouchEvent(event);
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        if (holdIme) return false;
        return super.onTouchEvent(event);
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

    private void submit() {
        if (holdIme) return;
        long id = field, version = revision;
        afterTyping(() -> {
            if (isAttachedToWindow() && !holdIme && field == id && revision == version) submitCurrent();
        });
    }

    private void submitCurrent() {
        if (holdIme) return;
        publish();
        owner.editorEvent(261, action, 0, header(0).array());
        if (action == 1) owner.tab(false);
        if (action == 0) ime.hideSoftInputFromWindow(getWindowToken(), 0);
    }

    @Override public boolean onKeyDown(int code, KeyEvent event) {
        if (code == KeyEvent.KEYCODE_ENTER || code == KeyEvent.KEYCODE_NUMPAD_ENTER) {
            if (holdIme) return true;
            if (action != 3 || event.isCtrlPressed()) {
                if (event.getRepeatCount() == 0) submit();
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
        publish();
    }

    private void setHoldIme(boolean hold) {
        if (holdIme == hold) return;
        holdIme = hold;
        if (hold) {
            if (activeActionMode != null) {
                activeActionMode.finish();
                activeActionMode = null;
            }
            setCursorVisible(false);
            setAlpha(0f);
        } else {
            setAlpha(1f);
            setCursorVisible(true);
        }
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
        if (field == 0 || holdIme || kind != 1 || getLayout() == null) return;
        int height = Math.round(16 * getLayout().getHeight() / density) + 128;
        if (height == lastHeight) return;
        lastHeight = height;
        owner.editorEvent(262, height, 0, header(0).array());
    }

    private void configure(int face, float size, float line, Typeface font) {
        int type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT;
        if (kind == 1) type |= InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES;
        if (kind == 2) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD;
        if (kind == 3) type = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
        if (kind == 4) type = InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL;
        if (kind == 5) type = InputType.TYPE_CLASS_TEXT;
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

    void sync(byte[] bytes, float scale, Typeface font, Typeface mediumFont) {
        if (bytes == null) {
            if (field == 0) return;
            field = 0;
            setHoldIme(false);
            heldDirty = false;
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
        if (bytes.length < HEADER_BYTES) return;
        density = scale;
        ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        long id = data.getLong(), version = data.getLong();
        int anchor = data.getInt(), caret = data.getInt();
        int x = px(data), y = px(data), w = px(data), h = px(data);
        int left = px(data) - x, top = px(data) - y;
        int clipW = px(data), clipH = px(data);
        float size = data.getFloat() * scale, line = data.getFloat() * scale;
        int color = data.getInt() | 0xff000000, face = data.getInt();
        int keyboard = data.getInt(), actionWord = data.getInt();
        int enter = actionWord & ACTION_MASK;
        boolean hold = (actionWord & ACTION_HOLD_IME) != 0;
        boolean wasHeld = holdIme;
        if (hold) {
            setClipBounds(EMPTY_CLIP);
        } else {
            setClipBounds(new Rect(left, top, left + clipW, top + clipH));
            FrameLayout.LayoutParams params = (FrameLayout.LayoutParams)getLayoutParams();
            if (params.width != w || params.height != h) {
                params.width = w;
                params.height = h;
                setLayoutParams(params);
            } else if ((getX() != x || getY() != y) && !isLayoutRequested()) {
                // Recompute the window's transparent region over the SurfaceView.
                requestLayout();
            }
            setX(x);
            setY(y);
        }
        setHoldIme(hold);
        if (getCurrentTextColor() != color) setTextColor(color);
        int hintColor = data.getInt() | 0xff000000, length = data.getInt();
        int caretColor = data.getInt();
        int spanCount = data.getInt();
        int bodyLen = bytes.length - HEADER_BYTES;
        if (length < 0 || length > bodyLen || spanCount < 0 || spanCount > (bodyLen - length) / SPAN_BYTES) return;
        int spanBytes = spanCount * SPAN_BYTES;
        int valueStart = HEADER_BYTES + length;
        int valueLen = bodyLen - length - spanBytes;
        int spansStart = valueStart + valueLen;
        String hint = new String(bytes, HEADER_BYTES, length, StandardCharsets.UTF_8);
        if (getCurrentHintTextColor() != hintColor) setHintTextColor(hintColor);
        if (!android.text.TextUtils.equals(getHint(), hint)) setHint(hint);
        if (caretColor != lastCaret && Build.VERSION.SDK_INT >= 29) {
            Drawable cursor = getTextCursorDrawable();
            if (cursor != null) {
                cursor = cursor.mutate();
                if (caretColor == 0) cursor.setTintList(null);
                else cursor.setTint(caretColor);
                setTextCursorDrawable(cursor);
            }
            lastCaret = caretColor;
        }
        boolean changed = field != id || keyboard != kind || action != enter;
        boolean restore = wasHeld && !hold && heldDirty;
        // An echo, even one several frames old, must never reset the live Editable.
        if (!changed && !restore && revision == version) {
            boolean fontChanged = face != lastFace || size != lastSize || line != lastLine;
            if (fontChanged) {
                configure(face, size, line, font);
                if (hold) setCursorVisible(false);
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
        heldDirty = false;
        BaseInputConnection.removeComposingSpans(getText());
        configure(face, size, line, font);
        if (hold) setCursorVisible(false);
        ownedSpans.clear();
        lastSpans = EMPTY_SPANS;
        lastSpanText = null;
        lastMediumFont = null;
        String value = new String(bytes, valueStart, valueLen, StandardCharsets.UTF_8);
        setText(value);
        setSelection(utf8ToUtf16(bytes, valueStart, valueLen, anchor, value.length()),
                utf8ToUtf16(bytes, valueStart, valueLen, caret, value.length()));
        if (spanCount > 0) {
            applySpans(data, bytes, valueStart, valueLen, spansStart, spanCount, value, face, mediumFont);
        }
        lastHeight = 0;
        setVisibility(VISIBLE);
        requestFocus();
        updating = false;
        ime.restartInput(this);
        if (changed && !hold) post(() -> {
            if (hasFocus()) ime.showSoftInput(this, 0);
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

    private int px(ByteBuffer data) { return Math.round(data.getFloat() * density); }
}
