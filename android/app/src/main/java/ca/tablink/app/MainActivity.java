package ca.tablink.app;

import android.app.Activity;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.TextView;

import org.json.JSONObject;

public class MainActivity extends Activity {
    private static final int PORT = 47600;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private FrameLayout root;
    private SurfaceView surface;
    private CursorView cursor;
    private TextView stats;
    private LinearLayout menu;
    private TextView status;
    private RadioButton usbButton;
    private EditText ipField;
    private CheckBox statsBox;

    private volatile VideoPlayer player;
    private volatile WsClient ws;
    private volatile boolean wantConnection;
    private Thread netThread;
    private InputSender input;
    private int videoW = 16, videoH = 10;
    private volatile int cfgW, cfgH;  // last stream size from the PC
    private SharedPreferences prefs;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        prefs = getSharedPreferences("tablink", MODE_PRIVATE);

        root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        surface = new SurfaceView(this);
        root.addView(surface, new FrameLayout.LayoutParams(1, 1, Gravity.CENTER));

        cursor = new CursorView(this);
        root.addView(cursor, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        stats = new TextView(this);
        stats.setTextColor(0xFF88FF88);
        stats.setBackgroundColor(0x99000000);
        stats.setPadding(12, 6, 12, 6);
        stats.setTextSize(12);
        stats.setVisibility(View.GONE);
        root.addView(stats, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));

        buildMenu();
        setContentView(root);

        input = new InputSender((x, y, out) -> {
            out[0] = (x - surface.getLeft()) / Math.max(1f, surface.getWidth());
            out[1] = (y - surface.getTop()) / Math.max(1f, surface.getHeight());
        }, ui);
        input.onPenGone = () -> cursor.penGone();

        // Events are read on the full-screen root so letterbox areas still track the pen.
        root.setOnTouchListener((v, e) -> {
            if (menu.getVisibility() == View.VISIBLE) return false;
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) v.requestUnbufferedDispatch(e);
            trackPen(e);
            input.onTouch(e);
            return true;
        });
        root.setOnHoverListener((v, e) -> {
            if (menu.getVisibility() == View.VISIBLE) return false;
            trackPen(e);
            input.onHover(e);
            return true;
        });
        root.addOnLayoutChangeListener((v, l, t, r, bt, ol, ot, or, ob) -> layoutVideo());

        surface.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) {
                VideoPlayer p = new VideoPlayer(h.getSurface(), () -> {
                    WsClient c = ws;
                    if (c != null) c.sendText("{\"t\":\"key\"}");
                });
                player = p;
                if (cfgW > 0) new Thread(() -> p.configure(cfgW, cfgH)).start();
            }
            @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { }
            @Override public void surfaceDestroyed(SurfaceHolder h) {
                VideoPlayer p = player;
                player = null;
                if (p != null) p.release();
            }
        });

        ui.postDelayed(statsTick, 1000);
    }

    // ------------------------------------------------------------ connect screen

    private void buildMenu() {
        menu = new LinearLayout(this);
        menu.setOrientation(LinearLayout.VERTICAL);
        menu.setGravity(Gravity.CENTER);
        menu.setBackgroundColor(0xEE000000);
        menu.setPadding(48, 48, 48, 48);

        TextView title = new TextView(this);
        title.setText("TabLink");
        title.setTextSize(30);
        title.setTextColor(Color.WHITE);
        title.setGravity(Gravity.CENTER);
        menu.addView(title);

        status = new TextView(this);
        status.setTextColor(0xFFCCCCCC);
        status.setTextSize(16);
        status.setGravity(Gravity.CENTER);
        status.setPadding(0, 16, 0, 24);
        status.setText("Start TabLink on your PC, then tap Connect.");
        menu.addView(status);

        RadioGroup mode = new RadioGroup(this);
        mode.setOrientation(RadioGroup.HORIZONTAL);
        mode.setGravity(Gravity.CENTER);
        usbButton = new RadioButton(this);
        usbButton.setText("USB cable");
        usbButton.setTextColor(Color.WHITE);
        usbButton.setId(View.generateViewId());
        RadioButton wifi = new RadioButton(this);
        wifi.setText("Wi-Fi");
        wifi.setTextColor(Color.WHITE);
        wifi.setId(View.generateViewId());
        mode.addView(usbButton);
        mode.addView(wifi);
        menu.addView(mode);

        ipField = new EditText(this);
        ipField.setHint("PC address shown in TabLink, e.g. 192.168.1.20");
        ipField.setHintTextColor(0xFF777777);
        ipField.setTextColor(Color.WHITE);
        ipField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        ipField.setText(prefs.getString("ip", ""));
        menu.addView(ipField, new LinearLayout.LayoutParams(700, ViewGroup.LayoutParams.WRAP_CONTENT));

        boolean useUsb = prefs.getBoolean("usb", true);
        (useUsb ? usbButton : wifi).setChecked(true);
        ipField.setVisibility(useUsb ? View.GONE : View.VISIBLE);
        mode.setOnCheckedChangeListener((g, id) -> ipField.setVisibility(usbButton.isChecked() ? View.GONE : View.VISIBLE));

        statsBox = new CheckBox(this);
        statsBox.setText("Show stats");
        statsBox.setTextColor(Color.WHITE);
        statsBox.setChecked(prefs.getBoolean("stats", false));
        menu.addView(statsBox);

        Button go = new Button(this);
        go.setText("Connect");
        go.setOnClickListener(v -> startConnection());
        menu.addView(go);

        TextView tip = new TextView(this);
        tip.setText("Press Back to return here.");
        tip.setTextColor(0xFF888888);
        tip.setPadding(0, 24, 0, 0);
        menu.addView(tip);

        root.addView(menu, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private String targetHost() {
        if (usbButton.isChecked()) return "127.0.0.1";
        String s = ipField.getText().toString().trim();
        s = s.replaceFirst("^https?://", "");
        int colon = s.indexOf(':');
        if (colon >= 0) s = s.substring(0, colon);
        int slash = s.indexOf('/');
        if (slash >= 0) s = s.substring(0, slash);
        return s;
    }

    private void startConnection() {
        final String host = targetHost();
        if (host.isEmpty()) { status.setText("Type the PC address first."); return; }
        prefs.edit().putBoolean("usb", usbButton.isChecked()).putString("ip", ipField.getText().toString().trim())
                .putBoolean("stats", statsBox.isChecked()).apply();
        stats.setVisibility(statsBox.isChecked() ? View.VISIBLE : View.GONE);
        menu.setVisibility(View.GONE);
        immersive();
        stopConnection();
        wantConnection = true;
        netThread = new Thread(() -> netLoop(host), "tablink-net");
        netThread.start();
    }

    private void stopConnection() {
        wantConnection = false;
        WsClient c = ws;
        if (c != null) c.close();
        if (netThread != null) netThread.interrupt();
    }

    private void showMenu(String msg) {
        ui.post(() -> {
            status.setText(msg);
            menu.setVisibility(View.VISIBLE);
        });
    }

    private void netLoop(String host) {
        int failures = 0;
        while (wantConnection) {
            WsClient c = new WsClient();
            try {
                c.connect(host, PORT, 3000);
                failures = 0;
                ws = c;
                input.setConnection(c);
                ui.post(() -> status.setText("Connected"));
                c.sendText("{\"t\":\"hello\",\"w\":" + root.getWidth() + ",\"h\":" + root.getHeight() + "}");
                c.run(new WsClient.Listener() {
                    @Override public void onText(String text) { handleText(text); }
                    @Override public void onBinary(byte[] d, int len) {
                        VideoPlayer p = player;
                        if (p != null && len > 0 && d[0] == 1) p.feed(d, len);
                    }
                });
            } catch (Exception e) {
                failures++;
                if (failures == 3 && wantConnection) {
                    showMenu(usbButton.isChecked()
                            ? "Can't reach the PC over USB. Is TabLink running and does it say \"USB: tablet linked\"? Still retrying..."
                            : "Can't reach " + host + ". Check the address and that both devices are on the same network. Still retrying...");
                }
            } finally {
                input.setConnection(null);
                ws = null;
                c.close();
                VideoPlayer p = player;
                if (p != null) p.release();
            }
            try { Thread.sleep(1000); } catch (InterruptedException e) { return; }
        }
    }

    private void handleText(String text) {
        try {
            JSONObject m = new JSONObject(text);
            String t = m.optString("t");
            if (t.equals("config")) {
                final int w = m.getInt("w"), h = m.getInt("h");
                cfgW = w;
                cfgH = h;
                VideoPlayer p = player;
                if (p != null) p.configure(w, h);
                ui.post(() -> {
                    videoW = w;
                    videoH = h;
                    layoutVideo();
                    if (wantConnection) menu.setVisibility(View.GONE);
                });
            } else if (t.equals("cursor")) {
                final float x = (float) m.optDouble("x"), y = (float) m.optDouble("y");
                final boolean v = m.optInt("v") == 1;
                ui.post(() -> cursor.move(surface.getLeft() + x * surface.getWidth(),
                        surface.getTop() + y * surface.getHeight(), v));
            }
        } catch (Exception ignored) { }
    }

    /** Draws the cursor under the pen locally so it follows with no network delay. */
    private void trackPen(MotionEvent e) {
        for (int i = 0; i < e.getPointerCount(); i++) {
            int tt = e.getToolType(i);
            if (tt == MotionEvent.TOOL_TYPE_STYLUS || tt == MotionEvent.TOOL_TYPE_ERASER) {
                cursor.penAt(e.getX(i), e.getY(i));
                return;
            }
        }
    }

    // ------------------------------------------------------------ layout

    /** Sizes the video to fit the screen without stretching. */
    private void layoutVideo() {
        int rw = root.getWidth(), rh = root.getHeight();
        if (rw == 0 || rh == 0) return;
        float scale = Math.min((float) rw / videoW, (float) rh / videoH);
        int w = Math.round(videoW * scale), h = Math.round(videoH * scale);
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) surface.getLayoutParams();
        if (lp.width != w || lp.height != h) {
            lp.width = w;
            lp.height = h;
            surface.setLayoutParams(lp);
        }
    }

    private void immersive() {
        WindowInsetsController c = getWindow().getInsetsController();
        if (c != null) {
            c.hide(WindowInsets.Type.systemBars());
            c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
    }

    private final Runnable statsTick = new Runnable() {
        @Override public void run() {
            VideoPlayer p = player;
            if (p != null) {
                int shown = p.framesShown, got = p.framesReceived;
                p.framesShown = 0;
                p.framesReceived = 0;
                String err = p.lastError;
                // Errors always show, even with stats turned off.
                if (err != null && stats.getVisibility() != View.VISIBLE) stats.setVisibility(View.VISIBLE);
                if (stats.getVisibility() == View.VISIBLE) {
                    stats.setText(shown + " fps shown, " + got + " received, dropped " + p.framesDropped + "   "
                            + videoW + "x" + videoH + "   " + p.decoderInfo + (err != null ? "\n" + err : ""));
                }
            } else if (stats.getVisibility() == View.VISIBLE) {
                stats.setText("no video surface yet");
            }
            ui.postDelayed(this, 1000);
        }
    };

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && menu.getVisibility() != View.VISIBLE) immersive();
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (menu.getVisibility() == View.VISIBLE) {
            super.onBackPressed();
        } else {
            stopConnection();
            showMenu("Disconnected.");
        }
    }

    @Override
    protected void onDestroy() {
        stopConnection();
        input.quit();
        ui.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    // ------------------------------------------------------------ PC cursor overlay

    static final class CursorView extends View {
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path arrow = new Path();
        private float x, y, px, py;
        private boolean visible, penMode;

        CursorView(android.content.Context c) {
            super(c);
            fill.setColor(Color.WHITE);
            stroke.setColor(Color.BLACK);
            stroke.setStyle(Paint.Style.STROKE);
            stroke.setStrokeWidth(2.5f);
            stroke.setStrokeJoin(Paint.Join.ROUND);
            float s = 1.6f;
            arrow.moveTo(0, 0);
            arrow.lineTo(0, 16 * s);
            arrow.lineTo(4 * s, 12 * s);
            arrow.lineTo(7 * s, 19 * s);
            arrow.lineTo(10 * s, 18 * s);
            arrow.lineTo(7 * s, 11 * s);
            arrow.lineTo(13 * s, 11 * s);
            arrow.close();
        }

        void move(float nx, float ny, boolean v) {
            x = nx; y = ny; visible = v;
            if (!penMode) invalidate();
        }

        void penAt(float nx, float ny) { penMode = true; px = nx; py = ny; invalidate(); }

        void penGone() { penMode = false; invalidate(); }

        @Override protected void onDraw(Canvas c) {
            if (!penMode && !visible) return;
            c.save();
            if (penMode) c.translate(px, py); else c.translate(x, y);
            c.drawPath(arrow, fill);
            c.drawPath(arrow, stroke);
            c.restore();
        }
    }
}
