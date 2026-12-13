package wtf.mohave.phonemirror;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.util.DisplayMetrics;
import android.view.WindowManager;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.util.ArrayList;

public class MirrorService extends Service {

    static final String ACTION_START = "wtf.mohave.phonemirror.START";
    static final String ACTION_STOP = "wtf.mohave.phonemirror.STOP";
    static final String CHANNEL = "mirror";
    static final int FRAME_PORT = 8686;
    static final int BEACON_PORT = 8687;
    static final String AP_IP = "192.168.4.1";

    static volatile boolean running = false;
    static volatile boolean fillMode = true;
    static volatile int quality = 70;
    static volatile String status = "Tap START to mirror this phone onto the tiny screen.";
    static volatile String deviceLine = "";

    MediaProjection projection;
    VirtualDisplay virtualDisplay;
    ImageReader reader;
    HandlerThread captureThread;
    Thread sendThread;
    volatile boolean stopFlag = false;

    final Object frameLock = new Object();
    Bitmap latest;
    long latestStamp = 0;

    int targetW = 172;
    int targetH = 320;

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || ACTION_STOP.equals(intent.getAction())) {
            shutdown("Stopped. Tap START to mirror again.");
            return START_NOT_STICKY;
        }
        if (ACTION_START.equals(intent.getAction())) {
            if (running) return START_NOT_STICKY;
            goForeground();
            int code = intent.getIntExtra("code", 0);
            Intent data = intent.getParcelableExtra("data");
            MediaProjectionManager mpm = (MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
            try {
                projection = mpm.getMediaProjection(code, data);
            } catch (Exception e) {
                projection = null;
            }
            if (projection == null) {
                shutdown("Screen sharing failed. Tap START to try again.");
                return START_NOT_STICKY;
            }
            running = true;
            stopFlag = false;
            startCapture();
            sendThread = new Thread(this::sendLoop, "mirror-send");
            sendThread.start();
        }
        return START_NOT_STICKY;
    }

    void goForeground() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        NotificationChannel ch = new NotificationChannel(CHANNEL, "Phone Mirror", NotificationManager.IMPORTANCE_LOW);
        nm.createNotificationChannel(ch);

        Intent stop = new Intent(this, MirrorService.class);
        stop.setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_IMMUTABLE);
        Intent open = new Intent(this, MainActivity.class);
        PendingIntent openPi = PendingIntent.getActivity(this, 2, open, PendingIntent.FLAG_IMMUTABLE);

        Notification n = new Notification.Builder(this, CHANNEL)
                .setContentTitle("Phone Mirror")
                .setContentText("Mirroring to the tiny screen")
                .setSmallIcon(R.drawable.ic_stat_mirror)
                .setColor(0xFF1565FF)
                .setContentIntent(openPi)
                .addAction(new Notification.Action.Builder(null, "STOP", stopPi).build())
                .setOngoing(true)
                .build();
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(7, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
        } else {
            startForeground(7, n);
        }
    }

    void startCapture() {
        WindowManager wm = (WindowManager) getSystemService(Context.WINDOW_SERVICE);
        DisplayMetrics dm = new DisplayMetrics();
        wm.getDefaultDisplay().getRealMetrics(dm);
        int sw = Math.min(dm.widthPixels, dm.heightPixels);
        int sh = Math.max(dm.widthPixels, dm.heightPixels);
        int capW = 360;
        int capH = Math.round(capW * (sh / (float) sw));
        capH = capH & ~1;

        captureThread = new HandlerThread("mirror-capture");
        captureThread.start();
        Handler h = new Handler(captureThread.getLooper());

        projection.registerCallback(new MediaProjection.Callback() {
            @Override
            public void onStop() {
                shutdown("Screen sharing ended. Tap START to mirror again.");
            }
        }, h);

        portW = capW;
        portH = capH;
        dpi = dm.densityDpi / 3;
        captureHandler = h;
        reader = makeReader(capW, capH);
        boolean land = isLandscape();
        if (land) {
            reader.close();
            reader = makeReader(capH, capW);
        }
        landscapeNow = land;
        virtualDisplay = projection.createVirtualDisplay("phonemirror", reader.getWidth(), reader.getHeight(), dpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, reader.getSurface(), null, h);

        DisplayManager dmgr = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        displayListener = new DisplayManager.DisplayListener() {
            @Override public void onDisplayAdded(int id) { }
            @Override public void onDisplayRemoved(int id) { }
            @Override public void onDisplayChanged(int id) {
                if (id == android.view.Display.DEFAULT_DISPLAY) applyOrientation();
            }
        };
        dmgr.registerDisplayListener(displayListener, h);
    }

    int portW, portH, dpi;
    Handler captureHandler;
    boolean landscapeNow = false;
    DisplayManager.DisplayListener displayListener;

    boolean isLandscape() {
        DisplayManager dmgr = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        android.view.Display d = dmgr.getDisplay(android.view.Display.DEFAULT_DISPLAY);
        int r = d.getRotation();
        return r == android.view.Surface.ROTATION_90 || r == android.view.Surface.ROTATION_270;
    }

    /** Swaps the capture between portrait and landscape when the phone turns. */
    void applyOrientation() {
        if (virtualDisplay == null || reader == null) return;
        boolean land = isLandscape();
        if (land == landscapeNow) return;
        landscapeNow = land;
        int w = land ? portH : portW;
        int h = land ? portW : portH;
        ImageReader old = reader;
        reader = makeReader(w, h);
        virtualDisplay.setSurface(reader.getSurface());
        virtualDisplay.resize(w, h, dpi);
        old.close();
    }

    ImageReader makeReader(int w, int h) {
        ImageReader r = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 2);
        r.setOnImageAvailableListener(rd -> {
            Image img = null;
            try {
                img = rd.acquireLatestImage();
                if (img == null) return;
                int fw = img.getWidth();
                int fh = img.getHeight();
                Image.Plane p = img.getPlanes()[0];
                ByteBuffer buf = p.getBuffer();
                int pixelStride = p.getPixelStride();
                int rowStride = p.getRowStride();
                int padW = rowStride / pixelStride;
                Bitmap full = Bitmap.createBitmap(padW, fh, Bitmap.Config.ARGB_8888);
                full.copyPixelsFromBuffer(buf);
                Bitmap crop = padW == fw ? full : Bitmap.createBitmap(full, 0, 0, fw, fh);
                synchronized (frameLock) {
                    if (latest != null && latest != crop) latest.recycle();
                    latest = crop;
                    latestStamp = System.nanoTime();
                    frameLock.notifyAll();
                }
                if (crop != full) full.recycle();
            } catch (Exception ignored) {
            } finally {
                if (img != null) img.close();
            }
        }, captureHandler);
        return r;
    }

    String[] discover() {
        WifiManager wifi = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        WifiManager.MulticastLock lock = wifi.createMulticastLock("phonemirror");
        lock.setReferenceCounted(false);
        lock.acquire();
        DatagramSocket sock = null;
        try {
            sock = new DatagramSocket(null);
            sock.setReuseAddress(true);
            sock.setBroadcast(true);
            sock.bind(new InetSocketAddress(BEACON_PORT));
            sock.setSoTimeout(800);
            long end = System.currentTimeMillis() + 2000;
            byte[] b = new byte[256];
            while (System.currentTimeMillis() < end && !stopFlag) {
                DatagramPacket pk = new DatagramPacket(b, b.length);
                try {
                    sock.receive(pk);
                } catch (SocketTimeoutException t) {
                    continue;
                }
                String msg = new String(pk.getData(), 0, pk.getLength(), "UTF-8").trim();
                String[] parts = msg.split(" ");
                if (parts.length >= 5 && parts[0].equals("PHONEMIRROR")) {
                    return parts;
                }
            }
        } catch (Exception ignored) {
        } finally {
            if (sock != null) sock.close();
            lock.release();
        }
        return null;
    }

    Socket connect() {
        SharedPreferences prefs = getSharedPreferences("mirror", MODE_PRIVATE);
        status = "No board on USB. Looking for the tiny screen on WiFi...";
        String[] found = discover();
        java.util.ArrayList<String> tries = new java.util.ArrayList<>();
        if (found != null) {
            try {
                targetW = Integer.parseInt(found[2]);
                targetH = Integer.parseInt(found[3]);
            } catch (Exception ignored) {
            }
            tries.add(found[4]);
        }
        String last = prefs.getString("lastIp", "");
        if (!last.isEmpty() && !tries.contains(last)) tries.add(last);
        if (found == null) {
            status = "Searching this WiFi for the tiny screen...";
            String hit = scanSubnet();
            if (hit != null && !tries.contains(hit)) tries.add(0, hit);
        }
        if (!tries.contains(AP_IP)) tries.add(AP_IP);

        for (String ip : tries) {
            if (stopFlag) return null;
            status = "Connecting to " + ip + " ...";
            try {
                Socket s = new Socket();
                Boards.bindToWifi(this, s, ip);
                s.connect(new InetSocketAddress(ip, FRAME_PORT), 2500);
                s.setTcpNoDelay(true);
                s.setSoTimeout(4000);
                prefs.edit().putString("lastIp", ip).apply();
                deviceLine = "Tiny screen at " + ip;
                return s;
            } catch (Exception ignored) {
            }
        }
        status = "Tiny screen not found on this WiFi. Plug it into this phone with the USB-C cable and tap BOARD WIFI. Retrying...";
        deviceLine = "";
        return null;
    }

    /** Saves the board's WiFi address from its USB greeting so WiFi mode knows where to look. */
    static void rememberIp(Context ctx, String hello) {
        if (hello == null) return;
        String[] p = hello.split(" ");
        if (p.length >= 5 && p[4].contains(".")) {
            ctx.getSharedPreferences("mirror", MODE_PRIVATE).edit().putString("lastIp", p[4]).apply();
            Boards.Board b = Boards.parse(hello, p[4]);
            if (b != null) {
                java.util.ArrayList<Boards.Board> one = new java.util.ArrayList<>();
                one.add(b);
                Boards.saveKnown(ctx, one);
            }
        }
    }

    /** Knocks on the frame port of every address on the phone's WiFi network and returns the one that answers. */
    String scanSubnet() {
        String base = null;
        int self = -1;
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            for (android.net.Network n : cm.getAllNetworks()) {
                android.net.NetworkCapabilities caps = cm.getNetworkCapabilities(n);
                if (caps == null || !caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)) continue;
                android.net.LinkProperties lp = cm.getLinkProperties(n);
                if (lp == null) continue;
                for (android.net.LinkAddress la : lp.getLinkAddresses()) {
                    if (la.getAddress() instanceof java.net.Inet4Address) {
                        byte[] a = la.getAddress().getAddress();
                        base = (a[0] & 0xFF) + "." + (a[1] & 0xFF) + "." + (a[2] & 0xFF) + ".";
                        self = a[3] & 0xFF;
                    }
                }
            }
        } catch (Exception ignored) {
        }
        if (base == null) return null;
        java.util.concurrent.ExecutorService pool = java.util.concurrent.Executors.newFixedThreadPool(48);
        java.util.concurrent.ExecutorCompletionService<String> ecs = new java.util.concurrent.ExecutorCompletionService<>(pool);
        int jobs = 0;
        for (int i = 1; i < 255; i++) {
            if (i == self) continue;
            final String ip = base + i;
            ecs.submit(() -> {
                try (Socket s = new Socket()) {
                    Boards.bindToWifi(this, s, ip);
                    s.connect(new InetSocketAddress(ip, FRAME_PORT), 600);
                    return ip;
                } catch (Exception e) {
                    return null;
                }
            });
            jobs++;
        }
        String hit = null;
        try {
            for (int i = 0; i < jobs && hit == null && !stopFlag; i++) {
                hit = ecs.take().get();
            }
        } catch (Exception ignored) {
        }
        pool.shutdownNow();
        return hit;
    }

    byte[] encode(Bitmap src) {
        boolean land = src.getWidth() > src.getHeight();
        int targetW = land ? Math.max(this.targetW, this.targetH) : Math.min(this.targetW, this.targetH);
        int targetH = land ? Math.min(this.targetW, this.targetH) : Math.max(this.targetW, this.targetH);
        Bitmap out = Bitmap.createBitmap(targetW, targetH, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(out);
        c.drawColor(fillMode ? Color.BLACK : 0xFF1565FF);
        Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
        float sx = targetW / (float) src.getWidth();
        float sy = targetH / (float) src.getHeight();
        float s = fillMode ? Math.max(sx, sy) : Math.min(sx, sy);
        float dw = src.getWidth() * s;
        float dh = src.getHeight() * s;
        float left = (targetW - dw) / 2f;
        float top = (targetH - dh) / 2f;
        c.drawBitmap(src, null, new android.graphics.RectF(left, top, left + dw, top + dh), paint);
        ByteArrayOutputStream bos = new ByteArrayOutputStream(32 * 1024);
        out.compress(Bitmap.CompressFormat.JPEG, quality, bos);
        out.recycle();
        return bos.toByteArray();
    }

    static volatile boolean needsFlash = false;

    long sentStamp = 0;
    long frames = 0;
    long fpsStart = 0;

    /** Waits up to two seconds for a new screen frame; resends the last one as a keepalive. */
    Bitmap nextFrame() throws InterruptedException {
        synchronized (frameLock) {
            long waitUntil = System.currentTimeMillis() + 2000;
            while (!stopFlag && latestStamp == sentStamp && System.currentTimeMillis() < waitUntil) {
                frameLock.wait(250);
            }
            if (latest != null && !latest.isRecycled()) {
                sentStamp = latestStamp;
                return latest.copy(Bitmap.Config.ARGB_8888, false);
            }
        }
        return null;
    }

    void countFrame(String how) {
        frames++;
        long now = System.currentTimeMillis();
        long el = now - fpsStart;
        if (el > 2000) {
            float fps = frames * 1000f / el;
            status = "Mirroring " + how + ". " + String.format(java.util.Locale.US, "%.1f", fps) + " frames per second.";
            frames = 0;
            fpsStart = now;
        }
    }

    void runUsb() {
        UsbLink link = UsbLink.open(this);
        if (link == null) {
            status = "Board found on USB. Tap START and allow USB access when Android asks.";
            deviceLine = "Tiny screen on USB";
            return;
        }
        try {
            String hi = link.hello();
            if (hi == null) {
                needsFlash = true;
                status = "The board on USB does not have the Phone Mirror firmware yet. Tap FLASH BOARD.";
                deviceLine = "Tiny screen on USB, not flashed";
                return;
            }
            needsFlash = false;
            rememberIp(this, hi);
            String[] parts = hi.split(" ");
            if (parts.length >= 4) {
                try {
                    targetW = Integer.parseInt(parts[2]);
                    targetH = Integer.parseInt(parts[3]);
                } catch (Exception ignored) {
                }
            }
            deviceLine = "Tiny screen on USB";
            status = "Mirroring over USB.";
            sentStamp = 0;
            frames = 0;
            fpsStart = System.currentTimeMillis();
            while (!stopFlag) {
                Bitmap frame = nextFrame();
                if (frame == null) continue;
                byte[] jpg = encode(frame);
                frame.recycle();
                if (!link.sendFrame(jpg)) {
                    if (!stopFlag) status = "USB connection dropped. Reconnecting...";
                    break;
                }
                countFrame("over USB");
            }
        } catch (InterruptedException ignored) {
        } finally {
            link.close();
        }
    }

    // ---------- wall: one big picture cut across many boards ----------

    void runWall() {
        String startMode = Boards.mode(this);
        ArrayList<Boards.Board> boards = Boards.wallBoards(this);
        if (boards.isEmpty()) {
            status = "Looking for boards on this WiFi...";
            Boards.find(this);
            boards = Boards.wallBoards(this);
        }
        if (boards.isEmpty()) {
            status = "No boards found on this WiFi. Open the menu, tap FIND BOARDS. Retrying...";
            sleepQuiet(2000);
            return;
        }
        int n = boards.size();
        Socket[] socks = new Socket[n];
        int live = 0;
        for (int i = 0; i < n; i++) {
            try {
                Socket sk = new Socket();
                Boards.bindToWifi(this, sk, boards.get(i).ip);
                sk.connect(new InetSocketAddress(boards.get(i).ip, FRAME_PORT), 1500);
                sk.setTcpNoDelay(true);
                sk.setSoTimeout(4000);
                socks[i] = sk;
                live++;
            } catch (Exception ignored) {
                socks[i] = null;
            }
        }
        if (live == 0) {
            status = "Boards did not answer. Searching again...";
            Boards.find(this);
            sleepQuiet(1000);
            return;
        }
        int cols = Math.min(Boards.cols(this), n);
        int rows = (n + cols - 1) / cols;
        boolean wide = Boards.wide(this);
        int gap = Boards.gap(this);
        int tw = wide ? Math.max(targetW, targetH) : Math.min(targetW, targetH);
        int th = wide ? Math.min(targetW, targetH) : Math.max(targetW, targetH);
        int worldW = cols * tw + (cols - 1) * gap;
        int worldH = rows * th + (rows - 1) * gap;
        java.util.concurrent.ExecutorService pool = java.util.concurrent.Executors.newFixedThreadPool(Math.min(32, n));
        status = "Wall running on " + live + " of " + n + " boards.";
        deviceLine = "Wall " + cols + " across, " + rows + " down";
        sentStamp = 0;
        frames = 0;
        fpsStart = System.currentTimeMillis();
        try {
            while (!stopFlag && startMode.equals(Boards.mode(this))) {
                Bitmap frame = nextFrame();
                if (frame == null) continue;
                Bitmap world = Bitmap.createBitmap(worldW, worldH, Bitmap.Config.ARGB_8888);
                Canvas c = new Canvas(world);
                c.drawColor(fillMode ? Color.BLACK : 0xFF1565FF);
                float sx = worldW / (float) frame.getWidth();
                float sy = worldH / (float) frame.getHeight();
                float sc = fillMode ? Math.max(sx, sy) : Math.min(sx, sy);
                float dw = frame.getWidth() * sc, dh = frame.getHeight() * sc;
                float left = (worldW - dw) / 2f, top = (worldH - dh) / 2f;
                c.drawBitmap(frame, null, new android.graphics.RectF(left, top, left + dw, top + dh), new Paint(Paint.FILTER_BITMAP_FLAG));
                frame.recycle();

                ArrayList<java.util.concurrent.Future<Boolean>> sends = new ArrayList<>();
                for (int i = 0; i < n; i++) {
                    if (socks[i] == null) continue;
                    final int idx = i;
                    final int x = (i % cols) * (tw + gap);
                    final int y = (i / cols) * (th + gap);
                    final boolean flip = Boards.flipped(this, boards.get(i).id);
                    sends.add(pool.submit(() -> {
                        Bitmap tile = Bitmap.createBitmap(world, x, y, tw, th);
                        if (flip) {
                            android.graphics.Matrix m = new android.graphics.Matrix();
                            m.postRotate(180);
                            Bitmap r = Bitmap.createBitmap(tile, 0, 0, tw, th, m, true);
                            tile.recycle();
                            tile = r;
                        }
                        ByteArrayOutputStream bos = new ByteArrayOutputStream(24 * 1024);
                        tile.compress(Bitmap.CompressFormat.JPEG, quality, bos);
                        tile.recycle();
                        byte[] jpg = bos.toByteArray();
                        int len = jpg.length | 0x80000000;
                        OutputStream os = socks[idx].getOutputStream();
                        os.write(new byte[]{(byte) len, (byte) (len >> 8), (byte) (len >> 16), (byte) (len >> 24)});
                        os.write(jpg);
                        os.flush();
                        return socks[idx].getInputStream().read() == 'K';
                    }));
                }
                for (java.util.concurrent.Future<Boolean> f : sends) {
                    if (!f.get()) throw new Exception("board dropped");
                }
                world.recycle();
                byte[] show = new byte[]{(byte) 0xFF, (byte) 0xFF, (byte) 0xFF, (byte) 0xFF};
                for (Socket sk : socks) {
                    if (sk == null) continue;
                    sk.getOutputStream().write(show);
                    sk.getOutputStream().flush();
                }
                for (Socket sk : socks) {
                    if (sk == null) continue;
                    if (sk.getInputStream().read() != 'K') throw new Exception("board dropped");
                }
                countFrame("on the wall");
            }
        } catch (Exception e) {
            if (!stopFlag) status = "A wall board dropped. Reconnecting...";
        } finally {
            pool.shutdownNow();
            for (Socket sk : socks) {
                try {
                    if (sk != null) sk.close();
                } catch (Exception ignored) {
                }
            }
        }
        if (!stopFlag) sleepQuiet(800);
    }

    // ---------- same picture on every board, sent once over the air ----------

    void runAll() {
        String startMode = Boards.mode(this);
        ArrayList<Boards.Board> boards = Boards.wallBoards(this);
        status = "Sending to every board on this WiFi.";
        deviceLine = boards.isEmpty() ? "Broadcasting" : boards.size() + " known boards plus broadcast";
        sentStamp = 0;
        frames = 0;
        fpsStart = System.currentTimeMillis();
        int fid = 0;
        try (java.net.DatagramSocket sock = new java.net.DatagramSocket()) {
            sock.setBroadcast(true);
            java.net.InetAddress bcast = java.net.InetAddress.getByName(Boards.broadcastAddress(this));
            ArrayList<java.net.InetAddress> direct = new ArrayList<>();
            if (boards.size() <= 8) for (Boards.Board b : boards) direct.add(java.net.InetAddress.getByName(b.ip));
            long last = 0;
            while (!stopFlag && startMode.equals(Boards.mode(this))) {
                Bitmap frame = nextFrame();
                if (frame == null) continue;
                byte[] jpg = encode(frame);
                frame.recycle();
                int q = quality;
                while (jpg.length > 46 * 1400 && q > 20) {
                    q -= 15;
                    int keep = quality;
                    quality = q;
                    Bitmap again = null;
                    synchronized (frameLock) {
                        if (latest != null && !latest.isRecycled()) again = latest.copy(Bitmap.Config.ARGB_8888, false);
                    }
                    if (again == null) break;
                    jpg = encode(again);
                    again.recycle();
                    quality = keep;
                }
                if (jpg.length > 46 * 1400) continue;
                int cnt = (jpg.length + 1399) / 1400;
                fid = (fid + 1) & 0xFFFF;
                for (int i = 0; i < cnt; i++) {
                    int off = i * 1400;
                    int dl = Math.min(1400, jpg.length - off);
                    byte[] pk = new byte[8 + dl];
                    pk[0] = 'B'; pk[1] = 'M'; pk[2] = 'F';
                    pk[3] = (byte) fid; pk[4] = (byte) (fid >> 8);
                    pk[5] = (byte) i; pk[6] = (byte) cnt; pk[7] = 0;
                    System.arraycopy(jpg, off, pk, 8, dl);
                    sock.send(new java.net.DatagramPacket(pk, pk.length, bcast, Boards.WALL_PORT));
                    for (java.net.InetAddress a : direct) sock.send(new java.net.DatagramPacket(pk, pk.length, a, Boards.WALL_PORT));
                }
                countFrame("to every board");
                long wait = 70 - (System.currentTimeMillis() - last);
                if (wait > 0) sleepQuiet(wait);
                last = System.currentTimeMillis();
            }
        } catch (Exception e) {
            if (!stopFlag) status = "Broadcast stopped. Restarting...";
            sleepQuiet(800);
        }
    }

    void sendLoop() {
        while (!stopFlag) {
            String mode = Boards.mode(this);
            if (Boards.MODE_WALL.equals(mode)) {
                runWall();
                continue;
            }
            if (Boards.MODE_ALL.equals(mode)) {
                runAll();
                continue;
            }
            if (UsbLink.findBoard(this) != null) {
                runUsb();
                if (!stopFlag) sleepQuiet(1000);
                continue;
            }
            needsFlash = false;
            Socket sock = connect();
            if (sock == null) {
                sleepQuiet(1500);
                continue;
            }
            status = "Mirroring over WiFi.";
            sentStamp = 0;
            frames = 0;
            fpsStart = System.currentTimeMillis();
            try {
                OutputStream os = sock.getOutputStream();
                InputStream is = sock.getInputStream();
                while (!stopFlag) {
                    if (UsbLink.findBoard(this) != null) break;
                    Bitmap frame = nextFrame();
                    if (frame == null) continue;
                    byte[] jpg = encode(frame);
                    frame.recycle();
                    int n = jpg.length;
                    byte[] hdr = new byte[]{(byte) n, (byte) (n >> 8), (byte) (n >> 16), (byte) (n >> 24)};
                    os.write(hdr);
                    os.write(jpg);
                    os.flush();
                    int ack = is.read();
                    if (ack != 'K') throw new Exception("no ack");
                    countFrame("over WiFi");
                }
            } catch (Exception e) {
                if (!stopFlag) status = "Connection dropped. Reconnecting...";
            } finally {
                try {
                    sock.close();
                } catch (Exception ignored) {
                }
            }
            if (!stopFlag) sleepQuiet(800);
        }
    }

    void sleepQuiet(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException ignored) {
        }
    }

    synchronized void shutdown(String msg) {
        stopFlag = true;
        running = false;
        status = msg;
        deviceLine = "";
        synchronized (frameLock) {
            frameLock.notifyAll();
        }
        if (displayListener != null) {
            ((DisplayManager) getSystemService(Context.DISPLAY_SERVICE)).unregisterDisplayListener(displayListener);
            displayListener = null;
        }
        if (virtualDisplay != null) {
            virtualDisplay.release();
            virtualDisplay = null;
        }
        if (projection != null) {
            MediaProjection p = projection;
            projection = null;
            try {
                p.stop();
            } catch (Exception ignored) {
            }
        }
        if (reader != null) {
            reader.close();
            reader = null;
        }
        if (captureThread != null) {
            captureThread.quitSafely();
            captureThread = null;
        }
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override
    public void onDestroy() {
        if (running) shutdown("Stopped. Tap START to mirror again.");
        super.onDestroy();
    }
}
