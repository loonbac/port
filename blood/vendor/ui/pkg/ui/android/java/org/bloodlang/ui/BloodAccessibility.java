package org.bloodlang.ui;

import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.view.MotionEvent;
import android.view.View;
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
        "TextView", "Button", "EditText", "Switch", "ViewGroup", "View"
    };
    // TalkBack treats ids in the Android framework range as system actions.
    private static final int CUSTOM = 0x7f010000;
    private static final class Node {
        long key;
        int id, role, flags;
        Node parent;
        int scrollY, maxScrollY;
        ArrayList<Integer> children = new ArrayList<>();
        Rect bounds;
        String label, value, hold;
        ArrayList<String> actions = new ArrayList<>();
    }

    private final BloodView host;
    private final AccessibilityManager manager;
    private final AccessibilityManager.AccessibilityStateChangeListener listener = this::enable;
    private LinkedHashMap<Integer, Node> nodes = new LinkedHashMap<>();
    private final ArrayList<Long> openers = new ArrayList<>();
    private byte[] last;
    private int next = 1, focused, hovered, input;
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
            openers.clear();
            last = null;
            focused = hovered = input = 0;
        }
    }

    private static String string(ByteBuffer data) {
        int count = data.getInt();
        String result = new String(data.array(), data.position(), count, StandardCharsets.UTF_8);
        data.position(data.position() + count);
        return result;
    }

    void update(byte[] bytes, float scale) {
        if (!enabled || bytes == null || Arrays.equals(bytes, last)) return;
        last = bytes;
        ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        long focus = data.getLong();
        int depth = data.getInt();
        // The opener is absent from the sheet, so keep its Blood key.
        Node opener = nodes.get(focused);
        while (openers.size() < depth) openers.add(opener == null ? 0L : opener.key);
        long restore = 0;
        while (openers.size() > depth) restore = openers.remove(openers.size() - 1);
        LinkedHashMap<Long, Integer> previous = new LinkedHashMap<>();
        for (Node n : nodes.values()) previous.put(n.key, n.id);
        LinkedHashMap<Integer, Node> current = new LinkedHashMap<>();
        LinkedHashMap<Long, Node> byKey = new LinkedHashMap<>();
        int oldInput = input;
        input = 0;
        while (data.hasRemaining()) {
            Node n = new Node();
            n.key = data.getLong();
            Integer old = previous.get(n.key);
            n.id = old == null ? next++ : old;
            n.role = data.getInt();
            n.flags = data.getInt();
            n.parent = byKey.get(data.getLong());
            if (n.parent != null) n.parent.children.add(n.id);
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
                if (action == 4) n.hold = string(data);
                else n.actions.add(string(data));
            }
            if (focus == n.key) input = n.id;
            current.put(n.id, n);
        }
        if (!current.containsKey(focused)) clearFocus();
        if (!current.containsKey(hovered)) hovered = 0;
        LinkedHashMap<Integer, Node> before = nodes;
        nodes = current;
        for (Node n : nodes.values()) {
            Node old = before.get(n.id);
            if (Build.VERSION.SDK_INT >= 30 && n.id == focused && n.role != 8
                    && old != null && !old.value.equals(n.value))
                emit(n.id, AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
            if (old != null && old.scrollY != n.scrollY)
                emit(n.id, AccessibilityEvent.TYPE_VIEW_SCROLLED);
        }
        host.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
        if (input != oldInput && input != 0) emit(input, AccessibilityEvent.TYPE_VIEW_FOCUSED);
        if (restore != 0) {
            for (Node n : nodes.values()) {
                if (n.key == restore) {
                    performAction(n.id, ACTION_ACCESSIBILITY_FOCUS, null);
                    break;
                }
            }
        }
    }

    @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
        if (id == HOST_VIEW_ID) {
            AccessibilityNodeInfo root = AccessibilityNodeInfo.obtain(host);
            host.onInitializeAccessibilityNodeInfo(root);
            for (Node n : nodes.values()) if (n.parent == null) root.addChild(host, n.id);
            return root;
        }
        Node n = nodes.get(id);
        if (n == null) return null;
        AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain();
        info.setSource(host, id);
        if (n.parent == null) info.setParent(host);
        else info.setParent(host, n.parent.id);
        for (int child : n.children) info.addChild(host, child);
        info.setPackageName(host.getContext().getPackageName());
        info.setClassName((n.role == 0 || n.role >= 10 ? "android.view." : "android.widget.") + CLASSES[n.role]);
        Rect relative = new Rect(n.bounds);
        if (n.parent != null) relative.offset(-n.parent.bounds.left, -n.parent.bounds.top);
        info.setBoundsInParent(relative);
        Rect screen = new Rect(n.bounds);
        int[] xy = new int[2];
        host.getLocationOnScreen(xy);
        screen.offset(xy[0], xy[1]);
        info.setBoundsInScreen(screen);
        info.setVisibleToUser(host.isShown());
        String value = n.value;
        if (n.role == 8) {
            BloodEditor editor = host.editor;
            if (editor.fieldId() == n.key) {
                info.setPassword(editor.password());
                if (!editor.password()) {
                    value = editor.getText().toString();
                    info.setTextSelection(editor.getSelectionStart(), editor.getSelectionEnd());
                }
            }
            info.setHintText(n.label);
            info.setShowingHintText(value.isEmpty());
            info.setText(value.isEmpty() ? n.label : value);
        } else if (value.isEmpty()) {
            info.setContentDescription(n.label);
        } else if (Build.VERSION.SDK_INT >= 30) {
            info.setText(n.label);
            info.setStateDescription(value);
        } else {
            info.setContentDescription(n.label + ", " + value);
        }
        info.setEnabled((n.flags & 8) == 0);
        info.setHeading(n.role == 5);
        info.setSelected((n.flags & 4) != 0);
        info.setCheckable(n.role == 9);
        info.setChecked((n.flags & 1) != 0);
        if ((n.flags & 2) != 0) info.addAction(ACTION_COLLAPSE);
        info.setFocusable(true);
        info.setFocused(id == input);
        info.addAction(ACTION_FOCUS);
        info.setAccessibilityFocused(id == focused);
        info.addAction(id == focused ? ACTION_CLEAR_ACCESSIBILITY_FOCUS : ACTION_ACCESSIBILITY_FOCUS);
        if (n.role == 7 || n.role == 8 || n.role == 9 || n.role == 4) {
            info.setClickable(true);
            info.addAction(ACTION_CLICK);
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

    private void emit(int id, int event) {
        if (!nodes.containsKey(id) || host.getParent() == null) return;
        AccessibilityEvent e = AccessibilityEvent.obtain(event);
        e.setSource(host, id);
        e.setPackageName(host.getContext().getPackageName());
        Node n = nodes.get(id);
        if (event == AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED && Build.VERSION.SDK_INT >= 30) {
            e.setContentChangeTypes(AccessibilityEvent.CONTENT_CHANGE_TYPE_STATE_DESCRIPTION);
        } else {
            e.setContentDescription(n.label);
        }
        if (event == AccessibilityEvent.TYPE_VIEW_SCROLLED) {
            e.setClassName("android.widget." + CLASSES[n.role]);
            e.setScrollable(true);
            e.setScrollY(n.scrollY);
            e.setMaxScrollY(n.maxScrollY);
        }
        host.getParent().requestSendAccessibilityEvent(host, e);
    }

    private void clearFocus() {
        if (focused != 0) emit(focused, AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED);
        focused = 0;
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
            case ACTION_CLICK: case ACTION_COLLAPSE: op = n.role == 8 ? 2 : 1; break;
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
