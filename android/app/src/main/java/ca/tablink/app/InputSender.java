package ca.tablink.app;

import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.view.MotionEvent;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.HashSet;
import java.util.Set;

/**
 * Turns Android touch / S Pen events into TabLink input packets (32 bytes each, see host/input.h)
 * and sends them off the UI thread.
 */
final class InputSender {
    interface Geometry {
        /** Maps a view coordinate to 0..1 across the video picture; writes into out[0], out[1]. */
        void toVideo(float x, float y, float[] out);
    }

    private static final int PTR_MOUSE = 0, PTR_TOUCH = 1, PTR_PEN = 2;
    private static final int ACT_DOWN = 0, ACT_MOVE = 1, ACT_UP = 2, ACT_LEAVE = 3;

    private final HandlerThread thread = new HandlerThread("tablink-input");
    private final Handler handler;
    private final Geometry geometry;
    private volatile WsClient ws;
    private final float[] tmp = new float[2];

    private final Set<Integer> activeTouches = new HashSet<>();
    private long penLastSeen;
    private boolean penNear;
    private final Runnable penLeave = this::sendPenLeave;
    private final Handler ui;
    private float lastPenX, lastPenY;

    /** Called when the pen comes near (true) or leaves (false), to hide the PC cursor overlay. */
    Runnable onPenSeen;

    InputSender(Geometry g, Handler uiHandler) {
        geometry = g;
        ui = uiHandler;
        thread.start();
        handler = new Handler(thread.getLooper());
    }

    void setConnection(WsClient c) { ws = c; }

    void quit() { thread.quitSafely(); }

    // ------------------------------------------------------------ packing

    private ByteBuffer batch = newBatch(32 * 64);

    private static ByteBuffer newBatch(int size) {
        return ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN);
    }

    private void put(int pointer, int action, int buttons, int id, float vx, float vy, float pressure,
                     float tiltX, float tiltY, float twist) {
        if (batch.remaining() < 32) {
            ByteBuffer bigger = newBatch(batch.capacity() * 2);
            batch.flip();
            bigger.put(batch);
            batch = bigger;
        }
        geometry.toVideo(vx, vy, tmp);
        batch.put((byte) 10).put((byte) pointer).put((byte) action).put((byte) buttons);
        batch.putInt(id);
        batch.putFloat(tmp[0]).putFloat(tmp[1]).putFloat(pressure);
        batch.putFloat(tiltX).putFloat(tiltY).putFloat(twist);
    }

    private void flush() {
        if (batch.position() == 0) return;
        final byte[] data = java.util.Arrays.copyOf(batch.array(), batch.position());
        batch.clear();
        final WsClient c = ws;
        if (c == null) return;
        handler.post(() -> c.sendBinary(data, 0, data.length));
    }

    // ------------------------------------------------------------ helpers

    private static int pointerKind(MotionEvent e, int i) {
        switch (e.getToolType(i)) {
            case MotionEvent.TOOL_TYPE_STYLUS:
            case MotionEvent.TOOL_TYPE_ERASER: return PTR_PEN;
            case MotionEvent.TOOL_TYPE_MOUSE: return PTR_MOUSE;
            default: return PTR_TOUCH;
        }
    }

    private static int buttonsFor(MotionEvent e, int i, boolean contact) {
        int b = contact ? 1 : 0;
        int s = e.getButtonState();
        if (e.getToolType(i) == MotionEvent.TOOL_TYPE_MOUSE) {
            b = 0;
            if ((s & MotionEvent.BUTTON_PRIMARY) != 0) b |= 1;
            if ((s & MotionEvent.BUTTON_SECONDARY) != 0) b |= 2;
            if ((s & MotionEvent.BUTTON_TERTIARY) != 0) b |= 4;
            return b;
        }
        if ((s & (MotionEvent.BUTTON_STYLUS_PRIMARY | MotionEvent.BUTTON_SECONDARY)) != 0) b |= 2;
        if (e.getToolType(i) == MotionEvent.TOOL_TYPE_ERASER && contact) b = (b & ~1) | 0x20;
        return b;
    }

    /** Converts Android's tilt (angle from vertical) + orientation into tiltX / tiltY in degrees. */
    private static void tilt(float tiltRad, float orientRad, float[] out) {
        double sx = Math.sin(tiltRad) * Math.sin(orientRad);
        double sy = -Math.sin(tiltRad) * Math.cos(orientRad);
        double c = Math.cos(tiltRad);
        out[0] = (float) Math.toDegrees(Math.atan2(sx, c));
        out[1] = (float) Math.toDegrees(Math.atan2(sy, c));
    }

    private final float[] tiltOut = new float[2];

    private void putPointer(MotionEvent e, int i, int action, boolean contact, int hist) {
        int kind = pointerKind(e, i);
        float x = hist < 0 ? e.getX(i) : e.getHistoricalX(i, hist);
        float y = hist < 0 ? e.getY(i) : e.getHistoricalY(i, hist);
        float p = hist < 0 ? e.getPressure(i) : e.getHistoricalPressure(i, hist);
        float t = hist < 0 ? e.getAxisValue(MotionEvent.AXIS_TILT, i)
                : e.getHistoricalAxisValue(MotionEvent.AXIS_TILT, i, hist);
        float o = hist < 0 ? e.getOrientation(i) : e.getHistoricalOrientation(i, hist);
        if (kind == PTR_PEN) {
            tilt(t, o, tiltOut);
            lastPenX = x;
            lastPenY = y;
        } else {
            tiltOut[0] = tiltOut[1] = 0;
            if (kind == PTR_MOUSE) p = 0.5f;
        }
        float twist = kind == PTR_PEN ? (float) ((Math.toDegrees(o) + 360) % 360) : 0;
        put(kind, action, buttonsFor(e, i, contact), e.getPointerId(i), x, y, Math.min(1f, p),
                tiltOut[0], tiltOut[1], twist);
    }

    private void penSeen() {
        penLastSeen = SystemClock.uptimeMillis();
        ui.removeCallbacks(penLeave);
        if (!penNear) {
            penNear = true;
            cancelTouches();
            if (onPenSeen != null) onPenSeen.run();
        }
    }

    private void cancelTouches() {
        for (int id : activeTouches) put(PTR_TOUCH, ACT_LEAVE, 0, id, 0, 0, 0, 0, 0, 0);
        activeTouches.clear();
    }

    private void sendPenLeave() {
        penNear = false;
        put(PTR_PEN, ACT_LEAVE, 0, 0, lastPenX, lastPenY, 0, 0, 0, 0);
        flush();
    }

    private boolean palmBlocked(MotionEvent e, int i) {
        return pointerKind(e, i) == PTR_TOUCH && (penNear || SystemClock.uptimeMillis() - penLastSeen < 400);
    }

    // ------------------------------------------------------------ events from the view

    /** Touch / pen contact events. Must be called on the UI thread. */
    void onTouch(MotionEvent e) {
        int am = e.getActionMasked();
        int ai = e.getActionIndex();
        for (int i = 0; i < e.getPointerCount(); i++)
            if (pointerKind(e, i) == PTR_PEN) penSeen();

        switch (am) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                if (palmBlocked(e, ai)) break;
                if (pointerKind(e, ai) == PTR_TOUCH) activeTouches.add(e.getPointerId(ai));
                putPointer(e, ai, ACT_DOWN, true, -1);
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                for (int h = 0; h <= e.getHistorySize(); h++) {
                    int hist = h == e.getHistorySize() ? -1 : h;
                    for (int i = 0; i < e.getPointerCount(); i++) {
                        if (pointerKind(e, i) == PTR_TOUCH && !activeTouches.contains(e.getPointerId(i))) continue;
                        putPointer(e, i, ACT_MOVE, true, hist);
                    }
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                int kind = pointerKind(e, ai);
                if (kind == PTR_TOUCH && !activeTouches.remove(e.getPointerId(ai))) break;
                putPointer(e, ai, ACT_UP, false, -1);
                if (kind == PTR_PEN) {
                    // Pen lifted: if no hover events follow, treat it as having left.
                    ui.postDelayed(penLeave, 300);
                }
                break;
            }
            case MotionEvent.ACTION_CANCEL: {
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int kind = pointerKind(e, i);
                    if (kind == PTR_TOUCH && !activeTouches.remove(e.getPointerId(i))) continue;
                    putPointer(e, i, ACT_LEAVE, false, -1);
                }
                break;
            }
        }
        flush();
    }

    /** Hover events (S Pen near the screen, mouse moving with no button). UI thread. */
    void onHover(MotionEvent e) {
        int kind = pointerKind(e, 0);
        int am = e.getActionMasked();
        if (kind == PTR_PEN) {
            if (am == MotionEvent.ACTION_HOVER_EXIT) {
                // HOVER_EXIT also fires just before the tip touches down, so wait a moment.
                ui.removeCallbacks(penLeave);
                ui.postDelayed(penLeave, 150);
                return;
            }
            penSeen();
        }
        if (am != MotionEvent.ACTION_HOVER_ENTER && am != MotionEvent.ACTION_HOVER_MOVE) return;
        for (int h = 0; h <= e.getHistorySize(); h++)
            putPointer(e, 0, ACT_MOVE, false, h == e.getHistorySize() ? -1 : h);
        flush();
    }
}
