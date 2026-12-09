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

public class MainActivity extends Activity {

    static final int REQ_CAPTURE = 41;
    static final int REQ_NOTIFY = 42;
    static final int BLUE = 0xFF1565FF;
    static final String ACTION_USB_PERMISSION = "wtf.mohave.phonemirror.USB_PERMISSION";
    static final String FLASHER_URL = "https://sudosilo.github.io/2026-12-08-blue-phonemirror/2026-12-08-blue-phonemirror-v1.html";

    Button flashButton;
    Button wifiButton;
    static final int BUNDLED_FW = 4;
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
            if (MirrorService.running) {
                Intent stop = new Intent(this, MirrorService.class);
                stop.setAction(MirrorService.ACTION_STOP);
                startService(stop);
            }
            FlashJob.start(this);
        });

        wifiButton = makeButton("BOARD WIFI", Color.WHITE, BLUE);
        FrameLayout.LayoutParams wp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64));
        wp.topMargin = dp(652);
        wp.leftMargin = dp(24);
        wp.rightMargin = dp(24);
        root.addView(wifiButton, wp);
        wifiButton.setOnClickListener(v -> startWifiSetup());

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

    static int fwVersion(String hello) {
        try {
            return Integer.parseInt(hello.split(" ")[1]);
        } catch (Exception e) {
            return 0;
        }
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
