package wtf.mohave.phonemirror;

import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.os.Build;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.zip.Deflater;

/**
 * Writes the Phone Mirror firmware to the board over the USB cable using the
 * chip's built-in ROM download protocol (the same one esptool speaks).
 */
public class FlashJob {

    static final String ASSET = "2026-12-08-blue-phonemirror-v1.bin";
    static final int SECTOR = 0x1000;
    static final int BLOCK = 0x400;
    static final int FLASH_SIZE = 4 * 1024 * 1024;

    static final int CMD_SYNC = 0x08;
    static final int CMD_SPI_SET_PARAMS = 0x0B;
    static final int CMD_SPI_ATTACH = 0x0D;
    static final int CMD_DEFL_BEGIN = 0x10;
    static final int CMD_DEFL_DATA = 0x11;
    static final int CMD_MD5 = 0x13;

    static volatile boolean running = false;

    final Context ctx;
    UsbLink link;
    final ByteArrayOutputStream rxFrame = new ByteArrayOutputStream();
    boolean inFrame = false;
    boolean escape = false;
    final ArrayList<byte[]> frames = new ArrayList<>();
    final byte[] rx = new byte[1024];

    FlashJob(Context ctx) {
        this.ctx = ctx.getApplicationContext();
    }

    static void say(String s) {
        MirrorService.status = s;
    }

    String wifiSsid = "";
    String wifiPass = "";

    static void start(Context ctx, String ssid, String pass) {
        if (running) return;
        running = true;
        new Thread(() -> {
            FlashJob job = new FlashJob(ctx);
            job.wifiSsid = ssid == null ? "" : ssid;
            job.wifiPass = pass == null ? "" : pass;
            try {
                job.run();
            } catch (Exception e) {
                say("Flash failed: " + e.getMessage()
                        + " Hold BOOT on the board, tap RESET, let go of BOOT, then tap FLASH BOARD again.");
            } finally {
                if (job.link != null) job.link.close();
                running = false;
            }
        }, "mirror-flash").start();
    }

    // ---------- USB device handling ----------

    static void askPermission(Context ctx, UsbDevice d) {
        UsbManager um = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        Intent pi = new Intent(MainActivity.ACTION_USB_PERMISSION);
        pi.setPackage(ctx.getPackageName());
        pi.putExtra("flash", true);
        int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
        um.requestPermission(d, PendingIntent.getBroadcast(ctx, 4, pi, flags));
    }

    /** Waits for the board to be on the bus with permission, then opens it. */
    UsbLink waitForBoard(long waitMs) throws Exception {
        long end = System.currentTimeMillis() + waitMs;
        boolean asked = false;
        long firstSeen = 0;
        while (System.currentTimeMillis() < end) {
            UsbDevice d = UsbLink.findBoard(ctx);
            if (d != null) {
                if (firstSeen == 0) firstSeen = System.currentTimeMillis();
                if (UsbLink.hasPermission(ctx, d)) {
                    UsbLink l = UsbLink.open(ctx);
                    if (l != null) return l;
                } else if (!asked && System.currentTimeMillis() - firstSeen > 1200) {
                    say("Tap OK to let Phone Mirror use the board.");
                    askPermission(ctx, d);
                    asked = true;
                    end = Math.max(end, System.currentTimeMillis() + 30000);
                }
            }
            Thread.sleep(150);
        }
        return null;
    }

    // ---------- SLIP framing ----------

    void sendCommand(int op, byte[] data, int chk) {
        byte[] pkt = new byte[8 + data.length];
        pkt[0] = 0;
        pkt[1] = (byte) op;
        pkt[2] = (byte) data.length;
        pkt[3] = (byte) (data.length >> 8);
        putInt(pkt, 4, chk);
        System.arraycopy(data, 0, pkt, 8, data.length);
        ByteArrayOutputStream out = new ByteArrayOutputStream(pkt.length + 16);
        out.write(0xC0);
        for (byte b : pkt) {
            if (b == (byte) 0xC0) {
                out.write(0xDB);
                out.write(0xDC);
            } else if (b == (byte) 0xDB) {
                out.write(0xDB);
                out.write(0xDD);
            } else {
                out.write(b);
            }
        }
        out.write(0xC0);
        link.write(out.toByteArray(), 2000);
    }

    void pump(int timeoutMs) {
        int n = link.read(rx, timeoutMs);
        for (int i = 0; i < n; i++) {
            int b = rx[i] & 0xFF;
            if (b == 0xC0) {
                if (inFrame && rxFrame.size() > 0) frames.add(rxFrame.toByteArray());
                rxFrame.reset();
                inFrame = true;
                escape = false;
            } else if (inFrame) {
                if (escape) {
                    rxFrame.write(b == 0xDC ? 0xC0 : (b == 0xDD ? 0xDB : b));
                    escape = false;
                } else if (b == 0xDB) {
                    escape = true;
                } else {
                    rxFrame.write(b);
                }
            }
        }
    }

    /** Returns the response data (after the eight byte header) for the given op, or null on timeout. */
    byte[] waitResponse(int op, long timeoutMs) {
        long end = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < end) {
            while (!frames.isEmpty()) {
                byte[] f = frames.remove(0);
                if (f.length >= 8 && f[0] == 1 && (f[1] & 0xFF) == op) {
                    byte[] d = new byte[f.length - 8];
                    System.arraycopy(f, 8, d, 0, d.length);
                    return d;
                }
            }
            pump(100);
        }
        return null;
    }

    byte[] check(String what, int op, byte[] data, int chk, int respLen, long timeoutMs) throws Exception {
        for (int attempt = 0; attempt < 3; attempt++) {
            sendCommand(op, data, chk);
            byte[] d = waitResponse(op, timeoutMs);
            if (d == null) continue;
            if (d.length < respLen + 2) throw new Exception(what + " gave a short reply.");
            if (d[respLen] != 0) {
                throw new Exception(what + " was refused by the board (code " + (d[respLen + 1] & 0xFF) + ").");
            }
            return d;
        }
        throw new Exception(what + " got no reply.");
    }

    boolean sync() {
        long drainEnd = System.currentTimeMillis() + 200;
        while (System.currentTimeMillis() < drainEnd) pump(50);
        frames.clear();
        byte[] data = new byte[36];
        data[0] = 0x07; data[1] = 0x07; data[2] = 0x12; data[3] = 0x20;
        for (int i = 4; i < 36; i++) data[i] = 0x55;
        for (int i = 0; i < 12; i++) {
            frames.clear();
            sendCommand(CMD_SYNC, data, 0);
            byte[] r = waitResponse(CMD_SYNC, 250);
            if (r != null) {
                long end = System.currentTimeMillis() + 300;
                while (System.currentTimeMillis() < end) pump(50);
                frames.clear();
                return true;
            }
        }
        return false;
    }

    // ---------- the flash ----------

    void run() throws Exception {
        say("Getting the board ready...");
        link = waitForBoard(4000);
        if (link == null) {
            say("No board found. Plug the board into this phone with the USB-C cable, then tap FLASH BOARD.");
            return;
        }

        byte[] image = loadImage();
        if (wifiSsid.length() > 0) bakeWifi(image, wifiSsid, wifiPass);

        boolean synced = sync();
        if (!synced) {
            say("Putting the board into download mode...");
            link.setLines(false, false);
            Thread.sleep(100);
            link.setLines(true, false);
            Thread.sleep(100);
            link.setLines(true, true);
            link.setLines(false, true);
            Thread.sleep(100);
            link.setLines(false, false);
            link.close();
            link = null;
            long gone = System.currentTimeMillis() + 1500;
            while (System.currentTimeMillis() < gone && UsbLink.findBoard(ctx) != null) Thread.sleep(50);
            Thread.sleep(400);
            link = waitForBoard(8000);
            if (link == null) throw new Exception("The board did not come back after reset.");
            synced = sync();
        }
        if (!synced) throw new Exception("The board did not answer in download mode.");

        say("Connected to the board. Preparing flash...");
        check("Flash attach", CMD_SPI_ATTACH, new byte[8], 0, 0, 3000);
        byte[] params = new byte[24];
        putInt(params, 0, 0);
        putInt(params, 4, FLASH_SIZE);
        putInt(params, 8, 64 * 1024);
        putInt(params, 12, 4 * 1024);
        putInt(params, 16, 256);
        putInt(params, 20, 0xFFFF);
        check("Flash setup", CMD_SPI_SET_PARAMS, params, 0, 0, 3000);

        ArrayList<int[]> segs = segments(image);
        int totalBytes = 0;
        for (int[] s : segs) totalBytes += s[1] - s[0];
        int doneBytes = 0;

        for (int[] s : segs) {
            int start = s[0];
            int len = s[1] - s[0];
            byte[] raw = new byte[len];
            System.arraycopy(image, start, raw, 0, len);
            byte[] comp = deflate(raw);
            int blocks = (comp.length + BLOCK - 1) / BLOCK;
            int eraseSize = ((len + BLOCK - 1) / BLOCK) * BLOCK;

            byte[] begin = new byte[20];
            putInt(begin, 0, eraseSize);
            putInt(begin, 4, blocks);
            putInt(begin, 8, BLOCK);
            putInt(begin, 12, start);
            putInt(begin, 16, 0);
            say("Erasing... " + pct(doneBytes, totalBytes));
            long eraseTimeout = Math.max(5000, (long) (eraseSize / 1048576.0 * 40000) + 5000);
            check("Erase", CMD_DEFL_BEGIN, begin, 0, 0, eraseTimeout);

            for (int b = 0; b < blocks; b++) {
                int off = b * BLOCK;
                int bl = Math.min(BLOCK, comp.length - off);
                byte[] pkt = new byte[16 + bl];
                putInt(pkt, 0, bl);
                putInt(pkt, 4, b);
                System.arraycopy(comp, off, pkt, 16, bl);
                int chk = 0xEF;
                for (int i = 0; i < bl; i++) chk ^= comp[off + i] & 0xFF;
                check("Write", CMD_DEFL_DATA, pkt, chk, 0, 10000);
                int written = doneBytes + (int) ((long) len * (b + 1) / blocks);
                if (b % 8 == 0 || b == blocks - 1) say("Flashing... " + pct(written, totalBytes));
            }

            say("Checking what was written...");
            byte[] md5req = new byte[16];
            putInt(md5req, 0, start);
            putInt(md5req, 4, len);
            long md5Timeout = Math.max(5000, (long) (len / 1048576.0 * 8000) + 5000);
            byte[] r = check("Check", CMD_MD5, md5req, 0, 32, md5Timeout);
            String got = new String(r, 0, 32, "US-ASCII").toLowerCase();
            String want = md5hex(raw);
            if (!got.equals(want)) throw new Exception("The written firmware did not match.");
            doneBytes += len;
        }

        say("Flash done. Restarting the board...");
        link.setLines(false, true);
        Thread.sleep(200);
        link.setLines(false, false);
        link.close();
        link = null;
        MirrorService.needsFlash = false;
        Thread.sleep(2500);
        say("Board flashed. Tap START to mirror your screen.");
    }

    // ---------- WiFi baked into the image ----------

    static final byte[] BAKE_TAG = {(byte) 0xB7, 0x50, 0x4D, 0x57, 0x49, 0x46, 0x49, (byte) 0x9E};

    static int getInt(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8) | ((b[o + 2] & 0xFF) << 16) | ((b[o + 3] & 0xFF) << 24);
    }

    /** Writes the WiFi name and password into the firmware block, then fixes the app image checksum and hash. */
    static void bakeWifi(byte[] img, String ssid, String pass) throws Exception {
        byte[] sb = ssid.getBytes("UTF-8");
        byte[] pb = pass.getBytes("UTF-8");
        if (sb.length > 32) throw new Exception("The WiFi name is longer than 32 characters.");
        if (pb.length > 64) throw new Exception("The WiFi password is longer than 64 characters.");

        int app = -1;
        for (int e = 0x8000; e < 0x8C00; e += 32) {
            if ((img[e] & 0xFF) != 0xAA || (img[e + 1] & 0xFF) != 0x50) break;
            if (img[e + 2] == 0) { app = getInt(img, e + 4); break; }
        }
        if (app < 0) throw new Exception("No app found in the firmware file.");

        int tag = -1;
        outer:
        for (int i = app; i + 128 <= img.length; i++) {
            for (int k = 0; k < BAKE_TAG.length; k++) if (img[i + k] != BAKE_TAG[k]) continue outer;
            tag = i;
            break;
        }
        if (tag < 0) throw new Exception("This firmware has no WiFi block.");

        byte[] block = new byte[128];
        System.arraycopy(BAKE_TAG, 0, block, 0, 8);
        byte[] stamp = new byte[8];
        new java.security.SecureRandom().nextBytes(stamp);
        System.arraycopy(stamp, 0, block, 8, 8);
        System.arraycopy(sb, 0, block, 16, sb.length);
        System.arraycopy(pb, 0, block, 49, pb.length);

        int delta = 0;
        for (int i = 0; i < 128; i++) delta ^= (img[tag + i] ^ block[i]) & 0xFF;
        System.arraycopy(block, 0, img, tag, 128);

        if ((img[app] & 0xFF) != 0xE9) throw new Exception("The firmware app header is damaged.");
        int count = img[app + 1] & 0xFF;
        boolean hashed = img[app + 23] == 1;
        int pos = app + 24;
        for (int s = 0; s < count; s++) pos += 8 + getInt(img, pos + 4);
        while ((pos - app + 1) % 16 != 0) pos++;
        img[pos] = (byte) ((img[pos] & 0xFF) ^ delta);
        if (hashed) {
            MessageDigest sha = MessageDigest.getInstance("SHA-256");
            sha.update(img, app, pos + 1 - app);
            System.arraycopy(sha.digest(), 0, img, pos + 1, 32);
        }
    }

    // ---------- helpers ----------

    byte[] loadImage() throws Exception {
        InputStream is = ctx.getAssets().open(ASSET);
        ByteArrayOutputStream bos = new ByteArrayOutputStream(FLASH_SIZE);
        byte[] buf = new byte[65536];
        int n;
        while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
        is.close();
        return bos.toByteArray();
    }

    /** Finds the parts of the image that hold data, sector by sector, plus the boot selection sectors. */
    static ArrayList<int[]> segments(byte[] img) {
        ArrayList<int[]> out = new ArrayList<>();
        int sectors = (img.length + SECTOR - 1) / SECTOR;
        int runStart = -1;
        for (int s = 0; s <= sectors; s++) {
            boolean used = false;
            if (s < sectors) {
                int a = s * SECTOR;
                int b = Math.min(img.length, a + SECTOR);
                if (a >= 0xE000 && a < 0x10000) used = true;
                for (int i = a; i < b && !used; i++) if (img[i] != (byte) 0xFF) used = true;
            }
            if (used && runStart < 0) runStart = s * SECTOR;
            if (!used && runStart >= 0) {
                out.add(new int[]{runStart, Math.min(img.length, s * SECTOR)});
                runStart = -1;
            }
        }
        return out;
    }

    static byte[] deflate(byte[] raw) {
        Deflater d = new Deflater(9);
        d.setInput(raw);
        d.finish();
        ByteArrayOutputStream bos = new ByteArrayOutputStream(raw.length / 2 + 64);
        byte[] buf = new byte[65536];
        while (!d.finished()) {
            int n = d.deflate(buf);
            bos.write(buf, 0, n);
        }
        d.end();
        return bos.toByteArray();
    }

    static String md5hex(byte[] raw) throws Exception {
        byte[] h = MessageDigest.getInstance("MD5").digest(raw);
        StringBuilder sb = new StringBuilder();
        for (byte b : h) sb.append(String.format("%02x", b & 0xFF));
        return sb.toString();
    }

    static String pct(long a, long b) {
        if (b <= 0) return "";
        return (a * 100 / b) + " percent";
    }

    static void putInt(byte[] b, int off, int v) {
        b[off] = (byte) v;
        b[off + 1] = (byte) (v >> 8);
        b[off + 2] = (byte) (v >> 16);
        b[off + 3] = (byte) (v >> 24);
    }
}
