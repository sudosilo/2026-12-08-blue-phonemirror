package wtf.mohave.phonemirror;

import android.Manifest;
import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;

public class MainActivity extends Activity {

    static final int REQ_CAPTURE = 41;
    static final int REQ_NOTIFY = 42;
    static final int BLUE = 0xFF1565FF;
    static final String ACTION_USB_PERMISSION = "wtf.mohave.phonemirror.USB_PERMISSION";
    static final String FLASHER_URL = "https://sudosilo.github.io/2026-12-08-blue-phonemirror/2026-12-08-blue-phonemirror-v1.html";

    Button flashButton;
    Button wifiButton;
    static final int BUNDLED_FW = 14;
    static volatile boolean wifiBusy = false;
    boolean usbReceiverOn = false;

    final BroadcastReceiver usbReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context c, Intent i) {
            if (ACTION_USB_PERMISSION.equals(i.getAction())) {
                if (i.getBooleanExtra("flash", false)) return;
                if (i.getBooleanExtra("check", false)) {
                    checkBoard();
                    return;
                }
                askNotifyThenCapture();
            }
        }
    };

    TextView statusView;
    TextView deviceView;
    Button startButton;
    Button modeButton;
    Button qualityButton;
    final Handler ui = new Handler(Looper.getMainLooper());

    final Runnable refresh = new Runnable() {
        @Override
        public void run() {
            statusView.setText(MirrorService.status);
            deviceView.setText(MirrorService.deviceLine);
            startButton.setText(MirrorService.running ? "STOP" : "START");
            flashButton.setText(FlashJob.running ? "FLASHING..." : "FLASH BOARD");
            ui.postDelayed(this, 400);
        }
    };

    int dp(int v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    Button makeButton(String label, int bg, int fg) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(true);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setTextColor(fg);
        GradientDrawable d = new GradientDrawable();
        d.setColor(bg);
        d.setCornerRadius(dp(10));
        d.setStroke(dp(3), Color.BLACK);
        b.setBackground(d);
        b.setStateListAnimator(null);
        return b;
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        SharedPreferences prefs = getSharedPreferences("mirror", MODE_PRIVATE);
        MirrorService.fillMode = prefs.getBoolean("fill", true);
        MirrorService.quality = prefs.getInt("quality", 70);

        getWindow().setStatusBarColor(BLUE);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.WHITE);

        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.VERTICAL);
        header.setBackgroundColor(BLUE);
        header.setGravity(Gravity.CENTER);
        TextView title = new TextView(this);
        title.setText("PHONE MIRROR");
        title.setTextColor(Color.WHITE);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 26);
        title.setGravity(Gravity.CENTER);
        header.addView(title);
        FrameLayout.LayoutParams hp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(76));
        root.addView(header, hp);

        FrameLayout.LayoutParams rule = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(4));
        rule.topMargin = dp(76);
        android.view.View line = new android.view.View(this);
        line.setBackgroundColor(Color.BLACK);
        root.addView(line, rule);

        // fixed position status card
        TextView statusLabel = new TextView(this);
        statusLabel.setText("STATUS");
        statusLabel.setTextColor(BLUE);
        statusLabel.setTypeface(Typeface.DEFAULT_BOLD);
        statusLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        FrameLayout.LayoutParams slp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(24));
        slp.topMargin = dp(100);
        slp.leftMargin = dp(24);
        root.addView(statusLabel, slp);

        statusView = new TextView(this);
        statusView.setTextColor(Color.BLACK);
        statusView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        statusView.setMaxLines(3);
        FrameLayout.LayoutParams sp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(90));
        sp.topMargin = dp(124);
        sp.leftMargin = dp(24);
        sp.rightMargin = dp(24);
        root.addView(statusView, sp);

        deviceView = new TextView(this);
        deviceView.setTextColor(0xFF333333);
        deviceView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        deviceView.setMaxLines(2);
        FrameLayout.LayoutParams dpv = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(50));
        dpv.topMargin = dp(214);
        dpv.leftMargin = dp(24);
        dpv.rightMargin = dp(24);
        root.addView(deviceView, dpv);

        // buttons at fixed spots from the top so nothing pushes them
        startButton = makeButton("START", BLUE, Color.WHITE);
        FrameLayout.LayoutParams bp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(84));
        bp.topMargin = dp(290);
        bp.leftMargin = dp(24);
        bp.rightMargin = dp(24);
        root.addView(startButton, bp);

        modeButton = makeButton(modeLabel(), Color.WHITE, BLUE);
        FrameLayout.LayoutParams mp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64));
        mp.topMargin = dp(400);
        mp.leftMargin = dp(24);
        mp.rightMargin = dp(24);
        root.addView(modeButton, mp);

        qualityButton = makeButton(qualityLabel(), Color.WHITE, BLUE);
        FrameLayout.LayoutParams qp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64));
        qp.topMargin = dp(484);
        qp.leftMargin = dp(24);
        qp.rightMargin = dp(24);
        root.addView(qualityButton, qp);

        flashButton = makeButton("FLASH BOARD", Color.WHITE, BLUE);
        FrameLayout.LayoutParams fp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64));
        fp.topMargin = dp(568);
        fp.leftMargin = dp(24);
        fp.rightMargin = dp(24);
        root.addView(flashButton, fp);
        flashButton.setOnClickListener(v -> {
            if (FlashJob.running) return;
            askFlashWifi();
        });

        wifiButton = makeButton("BOARD WIFI", Color.WHITE, BLUE);
        FrameLayout.LayoutParams wp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64));
        wp.topMargin = dp(652);
        wp.leftMargin = dp(24);
        wp.rightMargin = dp(24);
        root.addView(wifiButton, wp);
        wifiButton.setOnClickListener(v -> startWifiSetup());

        // menu button in the upper left; the menu opens as an overlay so nothing on the page moves
        TextView menuBtn = new TextView(this);
        menuBtn.setText("\u2261");
        menuBtn.setTextColor(Color.WHITE);
        menuBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 36);
        menuBtn.setGravity(Gravity.CENTER);
        FrameLayout.LayoutParams mbp = new FrameLayout.LayoutParams(dp(64), dp(76));
        root.addView(menuBtn, mbp);
        menuBtn.setOnClickListener(v -> openMenu());

        overlay = new FrameLayout(this);
        overlay.setBackgroundColor(0x66000000);
        overlay.setVisibility(android.view.View.GONE);
        overlay.setOnClickListener(v -> overlay.setVisibility(android.view.View.GONE));
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.setBackgroundColor(Color.WHITE);
        scroll.setOnClickListener(v -> { });
        panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setPadding(dp(16), dp(16), dp(16), dp(32));
        scroll.addView(panel);
        int pw = (int) (getResources().getDisplayMetrics().widthPixels * 0.86f);
        overlay.addView(scroll, new FrameLayout.LayoutParams(pw, ViewGroup.LayoutParams.MATCH_PARENT));
        root.addView(overlay, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        setContentView(root);

        IntentFilter f = new IntentFilter(ACTION_USB_PERMISSION);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(usbReceiver, f, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(usbReceiver, f);
        }
        usbReceiverOn = true;

        startButton.setOnClickListener(v -> {
            if (MirrorService.running) {
                Intent stop = new Intent(this, MirrorService.class);
                stop.setAction(MirrorService.ACTION_STOP);
                startService(stop);
            } else {
                startWithUsbCheck();
            }
        });

        modeButton.setOnClickListener(v -> {
            MirrorService.fillMode = !MirrorService.fillMode;
            prefs.edit().putBoolean("fill", MirrorService.fillMode).apply();
            modeButton.setText(modeLabel());
        });

        qualityButton.setOnClickListener(v -> {
            int q = MirrorService.quality;
            q = q == 50 ? 70 : (q == 70 ? 90 : 50);
            MirrorService.quality = q;
            prefs.edit().putInt("quality", q).apply();
            qualityButton.setText(qualityLabel());
        });
    }

    String modeLabel() {
        return MirrorService.fillMode ? "VIEW: FILL" : "VIEW: FIT";
    }

    String qualityLabel() {
        int q = MirrorService.quality;
        return q == 50 ? "QUALITY: FAST" : (q == 90 ? "QUALITY: SHARP" : "QUALITY: NORMAL");
    }

    void startWithUsbCheck() {
        UsbDevice d = UsbLink.findBoard(this);
        if (d != null && !UsbLink.hasPermission(this, d)) {
            UsbManager um = (UsbManager) getSystemService(USB_SERVICE);
            Intent pi = new Intent(ACTION_USB_PERMISSION);
            pi.setPackage(getPackageName());
            int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
            um.requestPermission(d, PendingIntent.getBroadcast(this, 3, pi, flags));
            return;
        }
        askNotifyThenCapture();
    }

    @Override
    protected void onDestroy() {
        if (usbReceiverOn) unregisterReceiver(usbReceiver);
        super.onDestroy();
    }

    void askNotifyThenCapture() {
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, REQ_NOTIFY);
            return;
        }
        startCapture();
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] perms, int[] results) {
        super.onRequestPermissionsResult(code, perms, results);
        if (code == REQ_NOTIFY) startCapture();
    }

    void startCapture() {
        MediaProjectionManager mpm = (MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
        startActivityForResult(mpm.createScreenCaptureIntent(), REQ_CAPTURE);
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (code != REQ_CAPTURE) return;
        if (result != RESULT_OK || data == null) {
            MirrorService.status = "Screen sharing was not allowed. Tap START to try again.";
            return;
        }
        Intent svc = new Intent(this, MirrorService.class);
        svc.setAction(MirrorService.ACTION_START);
        svc.putExtra("code", result);
        svc.putExtra("data", data);
        startForegroundService(svc);
    }

    static volatile boolean checking = false;

    /** Looks at a plugged in board and says whether it needs the firmware. */
    void checkBoard() {
        if (checking || FlashJob.running || MirrorService.running || wifiBusy) return;
        UsbDevice d = UsbLink.findBoard(this);
        if (d == null) return;
        if (!UsbLink.hasPermission(this, d)) {
            UsbManager um = (UsbManager) getSystemService(USB_SERVICE);
            Intent pi = new Intent(ACTION_USB_PERMISSION);
            pi.setPackage(getPackageName());
            pi.putExtra("check", true);
            int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
            um.requestPermission(d, PendingIntent.getBroadcast(this, 5, pi, flags));
            return;
        }
        checking = true;
        new Thread(() -> {
            try {
                UsbLink l = UsbLink.open(this);
                if (l == null) return;
                String hi = l.hello();
                l.close();
                MirrorService.rememberIp(this, hi);
                if (FlashJob.running || MirrorService.running) return;
                if (hi == null) {
                    MirrorService.needsFlash = true;
                    MirrorService.status = "Board connected. It needs the Phone Mirror firmware. Tap FLASH BOARD.";
                } else if (fwVersion(hi) < BUNDLED_FW) {
                    MirrorService.needsFlash = true;
                    MirrorService.status = "Board connected. A firmware update is ready. Tap FLASH BOARD.";
                } else {
                    MirrorService.needsFlash = false;
                    MirrorService.status = "Board connected and ready. Tap START.";
                }
            } finally {
                checking = false;
            }
        }, "mirror-check").start();
    }

    FrameLayout overlay;
    LinearLayout panel;
    static volatile boolean finding = false;

    void openMenu() {
        buildMenu();
        overlay.setVisibility(android.view.View.VISIBLE);
    }

    TextView label(String t, int sp, int color, boolean bold) {
        TextView v = new TextView(this);
        v.setText(t);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        if (bold) v.setTypeface(Typeface.DEFAULT_BOLD);
        v.setPadding(0, dp(10), 0, dp(4));
        return v;
    }

    Button small(String t, boolean on) {
        Button b = makeButton(t, on ? BLUE : Color.WHITE, on ? Color.WHITE : BLUE);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        b.setPadding(dp(6), 0, dp(6), 0);
        return b;
    }

    LinearLayout.LayoutParams full(int h) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(h));
        lp.topMargin = dp(8);
        return lp;
    }

    LinearLayout rowOf(android.view.View... vs) {
        LinearLayout r = new LinearLayout(this);
        r.setOrientation(LinearLayout.HORIZONTAL);
        for (android.view.View v : vs) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, dp(52), 1f);
            lp.rightMargin = dp(6);
            r.addView(v, lp);
        }
        return r;
    }

    /** Builds the SCREENS menu from the saved layout. */
    void buildMenu() {
        panel.removeAllViews();
        panel.addView(label("SCREENS", 24, BLUE, true));
        Button wifiMenu = small("BOARD WIFI", false);
        wifiMenu.setOnClickListener(v -> {
            overlay.setVisibility(android.view.View.GONE);
            startWifiSetup();
        });
        panel.addView(wifiMenu, full(52));
        String mode = Boards.mode(this);
        panel.addView(label("What the boards show", 14, Color.DKGRAY, false));
        String[][] modes = {{Boards.MODE_ONE, "ONE SCREEN"}, {Boards.MODE_WALL, "WALL (ONE BIG SCREEN)"}, {Boards.MODE_ALL, "SAME ON EVERY BOARD"}};
        for (String[] m : modes) {
            Button b = small(m[1], m[0].equals(mode));
            b.setOnClickListener(v -> {
                Boards.setMode(this, m[0]);
                buildMenu();
            });
            panel.addView(b, full(52));
        }

        Button find = small(finding ? "SEARCHING..." : "FIND BOARDS", false);
        find.setOnClickListener(v -> {
            if (finding) return;
            finding = true;
            buildMenu();
            MirrorService.status = "Searching this WiFi for boards...";
            new Thread(() -> {
                ArrayList<Boards.Board> got = Boards.find(this);
                finding = false;
                MirrorService.status = got.isEmpty()
                        ? "No boards found on this WiFi. Put each board on WiFi with BOARD WIFI first."
                        : "Found " + got.size() + (got.size() == 1 ? " board." : " boards.");
                ui.post(this::buildMenu);
            }, "mirror-find").start();
        });
        panel.addView(label("Boards", 18, BLUE, true));
        panel.addView(find, full(52));

        ArrayList<String> order = Boards.order(this);
        java.util.LinkedHashMap<String, String> known = Boards.known(this);
        int cols = Boards.cols(this);
        if (order.isEmpty()) {
            panel.addView(label("No boards yet. Each board shows its ID at the bottom of its info screen (press BOOT).", 14, Color.DKGRAY, false));
        } else {
            panel.addView(label("Wall order runs left to right, then down. Top of the list is the top left board.", 14, Color.DKGRAY, false));
        }
        for (int i = 0; i < order.size(); i++) {
            final int idx = i;
            String id = order.get(i);
            String spot = "row " + (i / cols + 1) + ", spot " + (i % cols + 1);
            panel.addView(label("ID " + id + "   " + spot + "   " + (known.containsKey(id) ? known.get(id) : ""), 15, Color.BLACK, true));
            Button up = small("UP", false);
            up.setOnClickListener(v -> {
                if (idx == 0) return;
                ArrayList<String> o = Boards.order(this);
                java.util.Collections.swap(o, idx, idx - 1);
                Boards.setOrder(this, o);
                buildMenu();
            });
            Button down = small("DOWN", false);
            down.setOnClickListener(v -> {
                ArrayList<String> o = Boards.order(this);
                if (idx >= o.size() - 1) return;
                java.util.Collections.swap(o, idx, idx + 1);
                Boards.setOrder(this, o);
                buildMenu();
            });
            boolean fl = Boards.flipped(this, id);
            Button flip = small(fl ? "FLIPPED" : "FLIP", fl);
            flip.setOnClickListener(v -> {
                Boards.setFlipped(this, id, !Boards.flipped(this, id));
                buildMenu();
            });
            Button drop = small("REMOVE", false);
            drop.setOnClickListener(v -> {
                ArrayList<String> o = Boards.order(this);
                o.remove(id);
                Boards.setOrder(this, o);
                buildMenu();
            });
            panel.addView(rowOf(up, down, flip, drop));
        }

        panel.addView(label("Wall shape", 18, BLUE, true));
        TextView colsLabel = label("Boards across: " + cols, 16, Color.BLACK, false);
        Button cm = small("FEWER", false);
        cm.setOnClickListener(v -> { Boards.setCols(this, Boards.cols(this) - 1); buildMenu(); });
        Button cp = small("MORE", false);
        cp.setOnClickListener(v -> { Boards.setCols(this, Boards.cols(this) + 1); buildMenu(); });
        panel.addView(colsLabel);
        panel.addView(rowOf(cm, cp));

        boolean wide = Boards.wide(this);
        panel.addView(label("Each board sits", 16, Color.BLACK, false));
        Button bw = small("SIDEWAYS", wide);
        bw.setOnClickListener(v -> { Boards.setWide(this, true); buildMenu(); });
        Button bt = small("UPRIGHT", !wide);
        bt.setOnClickListener(v -> { Boards.setWide(this, false); buildMenu(); });
        panel.addView(rowOf(bw, bt));

        int gap = Boards.gap(this);
        panel.addView(label("Edge gap between boards: " + gap, 16, Color.BLACK, false));
        Button gm = small("SMALLER", false);
        gm.setOnClickListener(v -> { Boards.setGap(this, Boards.gap(this) - 2); buildMenu(); });
        Button gp = small("BIGGER", false);
        gp.setOnClickListener(v -> { Boards.setGap(this, Boards.gap(this) + 2); buildMenu(); });
        panel.addView(rowOf(gm, gp));

        panel.addView(label("Rainbow Run", 18, BLUE, true));
        panel.addView(label("Every board draws its own slice of one runner using the wall shape above. The phone only sends the clock.", 14, Color.DKGRAY, false));
        Button rr = small(Boards.rainbowOn ? "STOP RAINBOW RUN" : "START RAINBOW RUN", Boards.rainbowOn);
        rr.setOnClickListener(v -> {
            if (Boards.rainbowOn) {
                Boards.rainbowOn = false;
                MirrorService.status = "Rainbow Run stopped.";
            } else {
                if (MirrorService.running) {
                    Intent stop = new Intent(this, MirrorService.class);
                    stop.setAction(MirrorService.ACTION_STOP);
                    startService(stop);
                }
                Boards.startRainbow(this);
                MirrorService.status = "Rainbow Run is running on the wall.";
            }
            ui.postDelayed(this::buildMenu, 300);
        });
        panel.addView(rr, full(52));

        Button close = small("CLOSE", false);
        close.setOnClickListener(v -> overlay.setVisibility(android.view.View.GONE));
        panel.addView(close, full(52));
    }

    static int fwVersion(String hello) {
        try {
            return Integer.parseInt(hello.split(" ")[1]);
        } catch (Exception e) {
            return 0;
        }
    }

    /** Asks for the WiFi the board should join, then flashes it into the board with the firmware. */
    void askFlashWifi() {
        SharedPreferences sp = getSharedPreferences("mirror", MODE_PRIVATE);
        android.widget.EditText ssid = new android.widget.EditText(this);
        ssid.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        ssid.setHint("WiFi name");
        ssid.setSingleLine(true);
        ssid.setText(sp.getString("flash_ssid", ""));
        android.widget.EditText pass = new android.widget.EditText(this);
        pass.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        pass.setHint("WiFi password");
        pass.setSingleLine(true);
        pass.setText(sp.getString("flash_pass", ""));
        android.widget.LinearLayout box = new android.widget.LinearLayout(this);
        box.setOrientation(android.widget.LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(8), dp(20), 0);
        box.addView(ssid);
        box.addView(pass);
        new android.app.AlertDialog.Builder(this)
                .setTitle("WiFi to flash into the board")
                .setView(box)
                .setPositiveButton("FLASH", (dlg, w) -> {
                    String s1 = ssid.getText().toString().trim();
                    String p1 = pass.getText().toString();
                    sp.edit().putString("flash_ssid", s1).putString("flash_pass", p1).apply();
                    if (MirrorService.running) {
                        Intent stop = new Intent(this, MirrorService.class);
                        stop.setAction(MirrorService.ACTION_STOP);
                        startService(stop);
                    }
                    FlashJob.start(this, s1, p1);
                })
                .setNegativeButton("Cancel", null)
                .show();
    }

    void startWifiSetup() {
        if (wifiBusy || FlashJob.running) return;
        UsbDevice d = UsbLink.findBoard(this);
        if (d == null) {
            MirrorService.status = "Plug the board into this phone with the USB-C cable, then tap BOARD WIFI.";
            return;
        }
        if (!UsbLink.hasPermission(this, d)) {
            UsbManager um = (UsbManager) getSystemService(USB_SERVICE);
            Intent pi = new Intent(ACTION_USB_PERMISSION);
            pi.setPackage(getPackageName());
            pi.putExtra("flash", true);
            int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
            um.requestPermission(d, PendingIntent.getBroadcast(this, 6, pi, flags));
            MirrorService.status = "Tap OK to let Phone Mirror use the board, then tap BOARD WIFI.";
            return;
        }
        if (MirrorService.running) {
            Intent stop = new Intent(this, MirrorService.class);
            stop.setAction(MirrorService.ACTION_STOP);
            startService(stop);
        }
        wifiBusy = true;
        MirrorService.status = "The board is scanning for WiFi...";
        new Thread(() -> {
            UsbLink l = null;
            try {
                Thread.sleep(400);
                l = UsbLink.open(this);
                if (l == null) {
                    MirrorService.status = "Could not open the board. Unplug it, plug it back in, and tap BOARD WIFI.";
                    return;
                }
                String hi = l.hello();
                if (hi == null || fwVersion(hi) < BUNDLED_FW) {
                    MirrorService.status = "Tap FLASH BOARD first, then BOARD WIFI.";
                    return;
                }
                java.util.ArrayList<String[]> rows = new WifiSetup(l).scan();
                l.close();
                l = null;
                if (rows.isEmpty()) {
                    MirrorService.status = "The board found no WiFi networks. Tap BOARD WIFI to scan again.";
                    return;
                }
                MirrorService.status = "Pick a network for the board.";
                ui.post(() -> showNetworks(rows));
            } catch (Exception e) {
                MirrorService.status = "WiFi scan failed. Tap BOARD WIFI to try again.";
            } finally {
                if (l != null) l.close();
                wifiBusy = false;
            }
        }, "mirror-wifi").start();
    }

    void showNetworks(java.util.ArrayList<String[]> rows) {
        String[] names = new String[rows.size()];
        for (int i = 0; i < rows.size(); i++) {
            String[] r = rows.get(i);
            int rssi = 0;
            try {
                rssi = Integer.parseInt(r[1]);
            } catch (Exception ignored) {
            }
            String bars = rssi > -60 ? "strong" : (rssi > -75 ? "good" : "weak");
            names[i] = r[0] + "   (" + bars + ("YES".equals(r[2]) ? ", locked)" : ", open)");
        }
        new android.app.AlertDialog.Builder(this)
                .setTitle("Board WiFi")
                .setItems(names, (dlg, which) -> askPassword(rows.get(which)[0], "YES".equals(rows.get(which)[2])))
                .setNegativeButton("Cancel", null)
                .show();
    }

    void askPassword(String ssid, boolean locked) {
        if (!locked) {
            joinWifi(ssid, "");
            return;
        }
        android.widget.EditText input = new android.widget.EditText(this);
        input.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        input.setHint("Password");
        android.widget.FrameLayout box = new android.widget.FrameLayout(this);
        box.setPadding(dp(20), dp(8), dp(20), 0);
        box.addView(input);
        new android.app.AlertDialog.Builder(this)
                .setTitle(ssid)
                .setView(box)
                .setPositiveButton("JOIN", (dlg, w) -> joinWifi(ssid, input.getText().toString()))
                .setNegativeButton("Cancel", null)
                .show();
    }

    void joinWifi(String ssid, String pass) {
        if (wifiBusy) return;
        wifiBusy = true;
        MirrorService.status = "The board is joining " + ssid + "...";
        new Thread(() -> {
            UsbLink l = null;
            try {
                l = UsbLink.open(this);
                if (l == null) {
                    MirrorService.status = "Could not open the board. Tap BOARD WIFI to try again.";
                    return;
                }
                String err = new WifiSetup(l).connect(ssid, pass);
                if (err == null) MirrorService.rememberIp(this, l.hello());
                MirrorService.status = err == null
                        ? "The board joined " + ssid + ". Its screen shows its address. Tap START to mirror."
                        : err;
            } finally {
                if (l != null) l.close();
                wifiBusy = false;
            }
        }, "mirror-wifi-join").start();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        ui.postDelayed(this::checkBoard, 600);
    }

    @Override
    protected void onResume() {
        super.onResume();
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        ui.post(refresh);
        ui.postDelayed(this::checkBoard, 600);
    }

    @Override
    protected void onPause() {
        super.onPause();
        ui.removeCallbacks(refresh);
    }
}
