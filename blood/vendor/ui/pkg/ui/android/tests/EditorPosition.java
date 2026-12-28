package org.bloodlang.ui;

import android.graphics.Canvas;
import android.graphics.Color;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

// Install as the content view of an edge-to-edge activity. Four seconds after launch,
// the display should show black text on white at (100,300), size 600x80.
// adb exec-out screencap -p | magick png:- -crop 600x80+100+300 -colorspace gray \
//     -threshold 50% -format '%[fx:(1-mean)*48000]' info:
// Expect 100–12000 dark pixels. A stale transparent region leaves zero.
public final class EditorPosition extends FrameLayout {
    public EditorPosition(android.content.Context context) {
        super(context);
        SurfaceView surface = new SurfaceView(context);
        surface.getHolder().addCallback(new SurfaceHolder.Callback() {
            public void surfaceCreated(SurfaceHolder holder) {}
            public void surfaceDestroyed(SurfaceHolder holder) {}
            public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
                Canvas canvas = holder.lockCanvas();
                canvas.drawColor(Color.WHITE);
                holder.unlockCanvasAndPost(canvas);
            }
        });
        addView(surface);
        BloodEditor editor = new BloodEditor(new BloodView(context));
        editor.setShowSoftInputOnFocus(false);
        editor.setCursorVisible(false);
        addView(editor);
        editor.sync(state(4000), 1, null, null);
        postDelayed(() -> editor.sync(state(300), 1, null, null), 1500);
    }

    private static byte[] state(int y) {
        byte[] text = "Moving editor".getBytes(java.nio.charset.StandardCharsets.UTF_8);
        ByteBuffer b = ByteBuffer.allocate(96 + text.length).order(ByteOrder.LITTLE_ENDIAN);
        b.putLong(1).putLong(1).putInt(0).putInt(0);
        for (int i = 0; i < 2; i++) { // field and clip
            b.putFloat(100).putFloat(y).putFloat(600).putFloat(80);
        }
        b.putFloat(42).putFloat(56).putInt(Color.BLACK).putInt(0).putInt(0).putInt(0).putInt(0).putInt(0).putInt(0).putInt(0);
        return b.put(text).array();
    }
}
