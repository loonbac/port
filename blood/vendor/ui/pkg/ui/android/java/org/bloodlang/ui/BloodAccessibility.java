package org.bloodlang.ui;

import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.LocaleList;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.style.LocaleSpan;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewParent;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;

import static android.view.accessibility.AccessibilityNodeInfo.*;

/** Virtual descendants in Blood's reading order. Android ids survive re-layout. */
final class BloodAccessibility extends AccessibilityNodeProvider {
    private static final String[] CLASSES = {
        "ViewGroup", "GridView", "ScrollView", "ListView", "TextView", "TextView",
        "TextView", "Button", "EditText", "Switch", "ViewGroup", "View",
        "RadioButton", "ImageView"
    };
    private static final int FLAG_LIVE_POLITE = 256;
    // Virtual child id bit for a text field's non-focusable label node (keeps EditText contentDescription unset).
    private static final int FIELD_LABEL_BIT = 1 << 30;
    // TalkBack treats ids in the Android framework range as system actions.
    private static final int CUSTOM = 0x7f010000;
    private static final int OP_EXPAND = 10;
    private static final int OP_COLLAPSE = 11;
    private static final int OP_DISMISS = 12;
    private static final int TAG_EXPAND = 16;
    private static final int TAG_COLLAPSE = 17;
    private static final int TAG_DISMISS = 18;
    private static final class Node {
        long key;
        int id, role, flags;
        Node parent;
        int scrollY, maxScrollY;
        ArrayList<Integer> children = new ArrayList<>();
        Rect bounds;
        String label, value, hold, clickLabel, paneTitle, locale;
        String expandLabel, collapseLabel, dismissLabel;
        int rangeKind, traversal, traversalBefore;
        float rangeCur, rangeMin, rangeMax;
        long focusSeq;
        ArrayList<String> actions = new ArrayList<>();
    }

    private final BloodView host;
    private final AccessibilityManager manager;
    private final AccessibilityManager.AccessibilityStateChangeListener listener = this::enable;
    private LinkedHashMap<Integer, Node> nodes = new LinkedHashMap<>();
    private final ArrayList<Integer> roots = new ArrayList<>();
    private final ArrayList<Long> openers = new ArrayList<>();
    private byte[] last;
    private int next = 1, focused, hovered, input;
    private long lastFocusKey, pendingFocusKey, lastFocusReqKey, lastFocusReqSeq, lastClickKey;
    volatile boolean enabled;

    BloodAccessibility(BloodView view) {
        host = view;
        manager = view.getContext().getSystemService(AccessibilityManager.class);
    }

    void attach() {
        manager.addAccessibilityStateChangeListener(listener);
        enable(manager.isEnabled());
    }

    void detach() {
        manager.removeAccessibilityStateChangeListener(listener);
        enable(false);
    }

    private void enable(boolean active) {
        enabled = active;
        host.accessChanged();
        if (!active) {
            nodes.clear();
            roots.clear();
            openers.clear();
            last = null;
            focused = hovered = input = 0;
            lastFocusKey = pendingFocusKey = lastFocusReqKey = lastFocusReqSeq = lastClickKey = 0;
        }
    }

    private static String string(ByteBuffer data) {
        int count = data.getInt();
        String result = new String(data.array(), data.position(), count, StandardCharsets.UTF_8);
        data.position(data.position() + count);
        return result;
    }

    private static String className(Node n) {
        if (n.rangeKind == 3) return "android.widget.SeekBar";
        String pkg = (n.role == 0 || n.role == 10 || n.role == 11) ? "android.view." : "android.widget.";
        return pkg + CLASSES[n.role];
    }

    private static CharSequence withLocale(String text, String tag) {
        if (tag == null || tag.isEmpty() || text.isEmpty() || Build.VERSION.SDK_INT < 24) return text;
        LocaleList locales = LocaleList.forLanguageTags(tag);
        if (locales.isEmpty()) return text;
        SpannableString spanned = new SpannableString(text);
        spanned.setSpan(new LocaleSpan(locales), 0, text.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        return spanned;
    }

    void update(byte[] bytes, float scale) {
        if (!enabled || manager == null || !manager.isEnabled() || bytes == null || Arrays.equals(bytes, last)) return;
        last = bytes;
        ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        long focus = data.getLong();
        int depth = data.getInt();
        LinkedHashMap<Long, Integer> previous = new LinkedHashMap<>();
        for (Node n : nodes.values()) previous.put(n.key, n.id);
        // The opener is absent from the sheet, so keep its Blood key.
        Node opener = nodes.get(focused);
        long openerKey = opener != null ? opener.key : (previous.containsKey(lastClickKey) ? lastClickKey : 0L);
        if (openers.size() < depth) {
            while (openers.size() < depth) openers.add(openerKey);
            lastClickKey = 0;
        }
        long restore = 0;
        while (openers.size() > depth) restore = openers.remove(openers.size() - 1);
        LinkedHashMap<Integer, Node> current = new LinkedHashMap<>();
        LinkedHashMap<Long, Node> byKey = new LinkedHashMap<>();
        int oldInput = input;
        input = 0;
        roots.clear();
        boolean hasTraversal = false;
        Node reqNode = null;
        while (data.hasRemaining()) {
            Node n = new Node();
            n.key = data.getLong();
            Integer old = previous.get(n.key);
            n.id = old == null ? next++ : old;
            n.role = data.getInt();
            n.flags = data.getInt();
            n.parent = byKey.get(data.getLong());
            if (n.parent != null) n.parent.children.add(n.id);
            else roots.add(n.id);
            byKey.put(n.key, n);
            if (n.role == 2 || n.role == 3) {
                n.scrollY = Math.round(data.getFloat() * scale);
                n.maxScrollY = Math.round(data.getFloat() * scale);
            }
            float x = data.getFloat(), y = data.getFloat();
            n.bounds = new Rect(Math.round(x * scale), Math.round(y * scale),
                    Math.round((x + data.getFloat()) * scale), Math.round((y + data.getFloat()) * scale));
            n.label = string(data);
            n.value = string(data);
            int action;
            while ((action = data.getInt()) != 0) {
                if (action == 4) {
                    n.hold = string(data);
                } else if (action == 10) {
                    n.clickLabel = string(data);
                } else if (action == 11) {
                    n.rangeKind = data.getInt() + 1;
                    n.rangeCur = data.getFloat();
                    n.rangeMin = data.getFloat();
                    n.rangeMax = data.getFloat();
                } else if (action == 12) {
                    n.traversal = data.getInt();
                    if (n.traversal != 0) hasTraversal = true;
                } else if (action == 13) {
                    n.focusSeq = data.getLong();
                    if (n.focusSeq != 0) reqNode = n;
                } else if (action == 14) {
                    n.paneTitle = string(data);
                } else if (action == 15) {
                    n.locale = string(data);
                } else if (action == TAG_EXPAND || action == TAG_COLLAPSE || action == TAG_DISMISS) {
                    if (data.remaining() < 4) {
                        data.position(data.limit());
                        break;
                    }
                    int count = data.getInt();
                    if (count < 0 || count > data.remaining()) {
                        data.position(data.limit());
                        break;
                    }
                    String text = new String(data.array(), data.position(), count, StandardCharsets.UTF_8);
                    data.position(data.position() + count);
                    if (!text.isEmpty()) {
                        if (action == TAG_EXPAND) n.expandLabel = text;
                        else if (action == TAG_COLLAPSE) n.collapseLabel = text;
                        else n.dismissLabel = text;
                    }
                } else {
                    n.actions.add(string(data));
                }
            }
            if (focus == n.key) input = n.id;
            current.put(n.id, n);
        }
        if (!current.containsKey(focused)) clearFocus();
        if (!current.containsKey(hovered)) hovered = 0;
        LinkedHashMap<Integer, Node> before = nodes;
        nodes = current;
        if (hasTraversal) {
            // Keep nodes in draw order for explore(); sort only reading order.
            java.util.Comparator<Integer> byOrder = (a, b) ->
                    Integer.compare(nodes.get(a).traversal, nodes.get(b).traversal);
            roots.sort(byOrder);
            for (Node n : nodes.values()) if (n.children.size() > 1) n.children.sort(byOrder);
            ArrayList<Integer> order = new ArrayList<>(nodes.size());
            collectOrder(roots, order);
            for (int i = 0; i + 1 < order.size(); i++)
                nodes.get(order.get(i)).traversalBefore = order.get(i + 1);
        }
        for (Node n : nodes.values()) {
            Node old = before.get(n.id);
            if (Build.VERSION.SDK_INT >= 30 && n.id == focused && n.role != 8
                    && old != null && !old.value.equals(n.value))
                emit(n.id, AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED,
                        AccessibilityEvent.CONTENT_CHANGE_TYPE_STATE_DESCRIPTION);
            if ((n.flags & FLAG_LIVE_POLITE) != 0
                    && (old == null || !old.label.equals(n.label) || !old.value.equals(n.value)))
                emit(n.id, AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED,
                        AccessibilityEvent.CONTENT_CHANGE_TYPE_TEXT
                                | AccessibilityEvent.CONTENT_CHANGE_TYPE_CONTENT_DESCRIPTION);
            if (old != null && old.scrollY != n.scrollY)
                emit(n.id, AccessibilityEvent.TYPE_VIEW_SCROLLED);
        }
        if (Build.VERSION.SDK_INT >= 28) {
            for (Node old : before.values()) {
                Node cur = nodes.get(old.id);
                if (old.paneTitle != null && (cur == null || cur.paneTitle == null))
                    emitNode(old, AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED,
                            AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_DISAPPEARED);
            }
            for (Node n : nodes.values()) {
                if (n.paneTitle == null) continue;
                Node old = before.get(n.id);
                if (old == null || old.paneTitle == null)
                    emitNode(n, AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED,
                            AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_APPEARED);
                else if (!old.paneTitle.equals(n.paneTitle))
                    emitNode(n, AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED,
                            AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_TITLE);
            }
        }
        try {
            host.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
        } catch (IllegalStateException ex) {
            // AccessibilityManager can flip disabled on a Binder thread after isEnabled().
            if (manager.isEnabled()) throw ex;
        }
        if (focus != lastFocusKey) {
            lastFocusKey = focus;
            pendingFocusKey = focus;
        }
        if (input != oldInput && input != 0) emit(input, AccessibilityEvent.TYPE_VIEW_FOCUSED);
        int a11yTarget = 0;
        if (reqNode != null && (reqNode.key != lastFocusReqKey || reqNode.focusSeq != lastFocusReqSeq)) {
            lastFocusReqKey = reqNode.key;
            lastFocusReqSeq = reqNode.focusSeq;
            a11yTarget = reqNode.id;
        }
        if (a11yTarget == 0 && pendingFocusKey != 0) {
            Node pf = byKey.get(pendingFocusKey);
            if (pf != null) {
                pendingFocusKey = 0;
                a11yTarget = pf.id;
            }
        }
        if (a11yTarget == 0 && restore != 0) {
            Node rn = byKey.get(restore);
            if (rn != null) a11yTarget = rn.id;
        }
        if (a11yTarget != 0) performAction(a11yTarget, ACTION_ACCESSIBILITY_FOCUS, null);
    }

    @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
        if (id == HOST_VIEW_ID) {
            AccessibilityNodeInfo root = AccessibilityNodeInfo.obtain(host);
            host.onInitializeAccessibilityNodeInfo(root);
            for (int child : roots) root.addChild(host, child);
            return root;
        }
        boolean fieldLabel = id > 0 && (id & FIELD_LABEL_BIT) != 0;
        Node n = nodes.get(fieldLabel ? (id & ~FIELD_LABEL_BIT) : id);
        if (n == null) return null;
        String value = n.value;
        BloodEditor editor = n.role == 8 ? host.editor : null;
        boolean liveEditor = editor != null && editor.fieldId() == n.key;
        boolean isPassword = liveEditor && editor.password();
        if (liveEditor && !isPassword) {
            CharSequence live = editor.getText();
            value = live != null ? live.toString() : "";
        }
        // Keep the virtual label child only when the field shows text distinct from its label;
        // an empty field already exposes n.label on the EditText via setHintText/setText.
        boolean hasFieldLabel = n.role == 8 && !n.label.isEmpty() && !value.isEmpty() && !n.label.equals(value);
        if (fieldLabel && !hasFieldLabel) return null;
        AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain();
        info.setSource(host, id);
        if (fieldLabel) info.setParent(host, n.id);
        else if (n.parent == null) info.setParent(host);
        else info.setParent(host, n.parent.id);
        if (!fieldLabel) {
            for (int child : n.children) info.addChild(host, child);
            if (hasFieldLabel) info.addChild(host, n.id | FIELD_LABEL_BIT);
        }
        info.setPackageName(host.getContext().getPackageName());
        info.setClassName(fieldLabel ? "android.view.View" : className(n));
        if (!fieldLabel && n.paneTitle != null && Build.VERSION.SDK_INT >= 28) info.setPaneTitle(n.paneTitle);
        Rect relative = new Rect(n.bounds);
        if (fieldLabel) relative.offset(-n.bounds.left, -n.bounds.top);
        else if (n.parent != null) relative.offset(-n.parent.bounds.left, -n.parent.bounds.top);
        info.setBoundsInParent(relative);
        Rect screen = new Rect(n.bounds);
        int[] xy = new int[2];
        host.getLocationOnScreen(xy);
        screen.offset(xy[0], xy[1]);
        info.setBoundsInScreen(screen);
        info.setVisibleToUser(host.isShown());
        if (fieldLabel) {
            info.setContentDescription(withLocale(n.label, n.locale));
            info.setEnabled((n.flags & 8) == 0);
            return info;
        }
        if (n.role == 8) {
            if (liveEditor) {
                info.setPassword(isPassword);
                if (!isPassword) {
                    info.setTextSelection(editor.getSelectionStart(), editor.getSelectionEnd());
                }
            }
            info.setHintText(n.label);
            info.setShowingHintText(value.isEmpty());
            info.setText(value.isEmpty() ? n.label : value);
        } else if (value.isEmpty()) {
            if (n.locale != null) info.setText(withLocale(n.label, n.locale));
            else info.setContentDescription(n.label);
        } else if (Build.VERSION.SDK_INT >= 30) {
            info.setText(withLocale(n.label, n.locale));
            info.setStateDescription(value);
        } else {
            info.setContentDescription(withLocale(n.label + ", " + value, n.locale));
        }
        info.setEnabled((n.flags & 8) == 0);
        info.setHeading(n.role == 5);
        info.setSelected((n.flags & 4) != 0);
        info.setCheckable(n.role == 9 || n.role == 12);
        info.setChecked((n.flags & 1) != 0);
        if ((n.flags & FLAG_LIVE_POLITE) != 0) info.setLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        if (n.traversalBefore != 0) info.setTraversalBefore(host, n.traversalBefore);
        boolean isEnabled = (n.flags & 8) == 0;
        if (isEnabled && n.collapseLabel != null) {
            info.addAction(new AccessibilityAction(ACTION_COLLAPSE, n.collapseLabel));
        } else if ((n.flags & 2) != 0) {
            info.addAction(ACTION_COLLAPSE);
        }
        if (isEnabled && n.expandLabel != null) {
            info.addAction(new AccessibilityAction(ACTION_EXPAND, n.expandLabel));
        }
        if (isEnabled && n.dismissLabel != null) {
            info.addAction(new AccessibilityAction(ACTION_DISMISS, n.dismissLabel));
        }
        boolean paneOnly = n.paneTitle != null && n.label.isEmpty();
        info.setFocusable(!paneOnly);
        info.setFocused(id == input);
        if (!paneOnly) info.addAction(ACTION_FOCUS);
        info.setAccessibilityFocused(id == focused);
        info.addAction(id == focused ? ACTION_CLEAR_ACCESSIBILITY_FOCUS : ACTION_ACCESSIBILITY_FOCUS);
        if (n.role == 7 || n.role == 8 || n.role == 9 || n.role == 4 || n.role == 12 || n.clickLabel != null) {
            info.setClickable(true);
            info.addAction(n.clickLabel != null
                    ? new AccessibilityAction(ACTION_CLICK, n.clickLabel)
                    : AccessibilityAction.ACTION_CLICK);
        }
        if (n.rangeKind != 0) {
            info.setRangeInfo(RangeInfo.obtain(RangeInfo.RANGE_TYPE_FLOAT, n.rangeMin, n.rangeMax, n.rangeCur));
            if (n.rangeKind >= 2 && (n.flags & 8) == 0) {
                info.addAction(AccessibilityAction.ACTION_SET_PROGRESS);
                if (n.rangeCur < n.rangeMax) info.addAction(AccessibilityAction.ACTION_SCROLL_FORWARD);
                if (n.rangeCur > n.rangeMin) info.addAction(AccessibilityAction.ACTION_SCROLL_BACKWARD);
            }
        }
        if (n.role == 8 && (n.flags & 32) == 0) {
            info.setEditable(true);
            info.addAction(ACTION_SET_TEXT);
        }
        if (n.role == 2 || n.role == 3) {
            info.setScrollable(true);
            if (n.scrollY < n.maxScrollY) info.addAction(ACTION_SCROLL_FORWARD);
            if (n.scrollY > 0) info.addAction(ACTION_SCROLL_BACKWARD);
        }
        if (n.hold != null) {
            info.setLongClickable(true);
            info.addAction(new AccessibilityAction(ACTION_LONG_CLICK, n.hold));
        }
        for (int i = 0; i < n.actions.size(); i++)
            info.addAction(new AccessibilityAction(CUSTOM + i, n.actions.get(i)));
        return info;
    }

    @Override public AccessibilityNodeInfo findFocus(int type) {
        return createAccessibilityNodeInfo(type == FOCUS_ACCESSIBILITY ? focused : input);
    }

    private void collectOrder(ArrayList<Integer> ids, ArrayList<Integer> out) {
        for (int id : ids) {
            out.add(id);
            Node n = nodes.get(id);
            if (n != null && !n.children.isEmpty()) collectOrder(n.children, out);
        }
    }

    @SuppressWarnings("deprecation")
    private static AccessibilityEvent newEvent(int type) {
        return Build.VERSION.SDK_INT >= 30
                ? new AccessibilityEvent(type)
                : AccessibilityEvent.obtain(type);
    }

    /** Dispatches packed [polite: u8][len: u32 LE][utf8] announcements on the UI thread. */
    void announceBatch(byte[] packed) {
        if (packed == null || packed.length == 0) return;
        if (!enabled || manager == null || !manager.isEnabled()) return;
        ByteBuffer data = ByteBuffer.wrap(packed).order(ByteOrder.LITTLE_ENDIAN);
        while (data.remaining() >= 5) {
            boolean polite = data.get() != 0;
            int count = data.getInt();
            if (count <= 0 || count > data.remaining()) break;
            String text = new String(packed, data.position(), count, StandardCharsets.UTF_8);
            data.position(data.position() + count);
            announce(text, polite);
        }
    }

    boolean announce(String text, boolean polite) {
        // Android's TYPE_ANNOUNCEMENT has no separate polite/assertive priority flag;
        // avoid AccessibilityManager.interrupt() because it can race and drop the event.
        if (!enabled || manager == null || !manager.isEnabled()) return false;
        if (text == null || text.isEmpty() || !host.isAttachedToWindow()) return false;
        ViewParent parent = host.getParent();
        if (parent == null) return false;
        AccessibilityEvent e = newEvent(AccessibilityEvent.TYPE_ANNOUNCEMENT);
        host.onInitializeAccessibilityEvent(e);
        e.getText().add(text);
        e.setContentDescription(null);
        try {
            return parent.requestSendAccessibilityEvent(host, e);
        } catch (IllegalStateException ex) {
            // AccessibilityManager can flip disabled on a Binder thread after isEnabled().
            if (manager.isEnabled()) throw ex;
            return false;
        }
    }

    private void emit(int id, int event) {
        emit(id, event, 0);
    }

    private void emit(int id, int event, int changeTypes) {
        Node n = nodes.get(id);
        if (n != null) emitNode(n, event, changeTypes);
    }

    private void emitNode(Node n, int event, int changeTypes) {
        if (!enabled || manager == null || !manager.isEnabled()) return;
        if (host.getParent() == null) return;
        AccessibilityEvent e = AccessibilityEvent.obtain(event);
        e.setSource(host, n.id);
        e.setPackageName(host.getContext().getPackageName());
        if (event == AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
            e.setContentChangeTypes(changeTypes);
            e.setClassName(className(n));
            if (n.paneTitle != null) e.getText().add(n.paneTitle);
        } else if (event == AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED && changeTypes != 0) {
            e.setContentChangeTypes(changeTypes);
        } else {
            e.setContentDescription(withLocale(n.label, n.locale));
        }
        if (event == AccessibilityEvent.TYPE_VIEW_SCROLLED) {
            e.setClassName("android.widget." + CLASSES[n.role]);
            e.setScrollable(true);
            e.setScrollY(n.scrollY);
            e.setMaxScrollY(n.maxScrollY);
        }
        try {
            host.getParent().requestSendAccessibilityEvent(host, e);
        } catch (IllegalStateException ex) {
            // AccessibilityManager can flip disabled on a Binder thread after isEnabled().
            if (manager.isEnabled()) throw ex;
        }
    }

    private void clearFocus() {
        int old = focused;
        focused = 0;
        if (old != 0) emit(old, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED);
    }

    boolean explore(MotionEvent event) {
        if (!manager.isTouchExplorationEnabled()) return false;
        int target = 0;
        if (event.getActionMasked() != MotionEvent.ACTION_HOVER_EXIT) {
            for (Node n : nodes.values())
                if (n.bounds.contains((int)event.getX(), (int)event.getY())) target = n.id;
        }
        if (target == hovered) return target != 0;
        emit(target, AccessibilityEvent.TYPE_VIEW_HOVER_ENTER);
        emit(hovered, AccessibilityEvent.TYPE_VIEW_HOVER_EXIT);
        hovered = target;
        return true;
    }

    @Override public boolean performAction(int id, int action, Bundle args) {
        if (id == HOST_VIEW_ID) return host.performAccessibilityAction(action, args);
        Node n = nodes.get(id);
        if (n == null) return false;
        if (action == ACTION_ACCESSIBILITY_FOCUS && focused != id) {
            clearFocus();
            focused = id;
            emit(id, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED);
            return true;
        }
        if (action == ACTION_CLEAR_ACCESSIBILITY_FOCUS && focused == id) {
            clearFocus();
            return true;
        }
        if ((n.flags & 8) != 0) return false;
        int op;
        String text = null;
        switch (action) {
            case ACTION_CLICK: lastClickKey = n.key; op = n.role == 8 ? 2 : 1; break;
            case ACTION_COLLAPSE:
                if (n.collapseLabel != null) {
                    op = OP_COLLAPSE;
                    text = n.collapseLabel;
                } else {
                    op = n.role == 8 ? 2 : 1;
                }
                break;
            case ACTION_EXPAND:
                if (n.expandLabel == null) return false;
                op = OP_EXPAND;
                text = n.expandLabel;
                break;
            case ACTION_DISMISS:
                if (n.dismissLabel == null) return false;
                op = OP_DISMISS;
                text = n.dismissLabel;
                break;
            case ACTION_FOCUS: op = 2; break;
            case ACTION_LONG_CLICK:
                if (n.hold == null) return false;
                op = 4;
                text = n.hold;
                break;
            case ACTION_SCROLL_FORWARD: op = 5; break;
            case ACTION_SCROLL_BACKWARD: op = 6; break;
            case ACTION_SET_TEXT:
                if (n.role != 8 || (n.flags & 32) != 0 || args == null) return false;
                text = args.getCharSequence(ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "").toString();
                op = 7;
                break;
            case android.R.id.accessibilityActionSetProgress:
                if (n.rangeKind < 2 || args == null || !args.containsKey(ACTION_ARGUMENT_PROGRESS_VALUE)) return false;
                text = Float.toString(args.getFloat(ACTION_ARGUMENT_PROGRESS_VALUE));
                op = 9;
                break;
            default:
                int index = action - CUSTOM;
                if (index < 0 || index >= n.actions.size()) return false;
                op = 8;
                text = n.actions.get(index);
        }
        host.accessAction(op, n.key, text);
        return true;
    }
}
