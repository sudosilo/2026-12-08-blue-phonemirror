package wtf.mohave.phonemirror;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;

/** Sets the board's WiFi over the USB cable using the Improv serial protocol the firmware speaks. */
public class WifiSetup {

    static final int TYPE_STATE = 0x01;
    static final int TYPE_ERROR = 0x02;
    static final int TYPE_RPC = 0x03;
    static final int TYPE_RESULT = 0x04;

    final UsbLink link;
    final byte[] rx = new byte[1024];
    final ByteArrayOutputStream buf = new ByteArrayOutputStream();

    WifiSetup(UsbLink link) {
        this.link = link;
    }

    static UsbLink open(Context ctx) {
        return UsbLink.open(ctx);
    }

    void send(int cmd, byte[] payload) {
        byte[] data = new byte[2 + payload.length];
        data[0] = (byte) cmd;
        data[1] = (byte) payload.length;
        System.arraycopy(payload, 0, data, 2, payload.length);
        byte[] pkt = new byte[6 + 3 + data.length + 2];
        byte[] hdr = "IMPROV".getBytes(StandardCharsets.US_ASCII);
        System.arraycopy(hdr, 0, pkt, 0, 6);
        pkt[6] = 1;
        pkt[7] = TYPE_RPC;
        pkt[8] = (byte) data.length;
        System.arraycopy(data, 0, pkt, 9, data.length);
        int sum = 0;
        for (int i = 0; i < 9 + data.length; i++) sum += pkt[i] & 0xFF;
        pkt[9 + data.length] = (byte) sum;
        pkt[10 + data.length] = '\n';
        link.write(pkt, 2000);
    }

    /** Reads the next Improv packet as {type, data...}; null on timeout. */
    byte[] next(long timeoutMs) {
        long end = System.currentTimeMillis() + timeoutMs;
        while (true) {
            byte[] p = parse();
            if (p != null) return p;
            if (System.currentTimeMillis() > end) return null;
            int n = link.read(rx, 200);
            if (n > 0) buf.write(rx, 0, n);
        }
    }

    byte[] parse() {
        byte[] b = buf.toByteArray();
        int at = -1;
        for (int i = 0; i + 6 <= b.length; i++) {
            if (b[i] == 'I' && b[i + 1] == 'M' && b[i + 2] == 'P' && b[i + 3] == 'R' && b[i + 4] == 'O' && b[i + 5] == 'V') {
                at = i;
                break;
            }
        }
        if (at < 0) {
            if (b.length > 4096) buf.reset();
            return null;
        }
        if (b.length < at + 9) return null;
        int len = b[at + 8] & 0xFF;
        int total = 9 + len + 1;
        if (b.length < at + total) return null;
        byte[] out = new byte[1 + len];
        out[0] = b[at + 7];
        System.arraycopy(b, at + 9, out, 1, len);
        buf.reset();
        buf.write(b, at + total, b.length - at - total);
        return out;
    }

    static ArrayList<String> strings(byte[] pkt) {
        ArrayList<String> out = new ArrayList<>();
        int i = 3;
        while (i < pkt.length) {
            int l = pkt[i] & 0xFF;
            i++;
            if (i + l > pkt.length) break;
            out.add(new String(pkt, i, l, StandardCharsets.UTF_8));
            i += l;
        }
        return out;
    }

    /** Asks the board to scan; returns rows of {ssid, rssi, secured}. */
    ArrayList<String[]> scan() {
        ArrayList<String[]> rows = new ArrayList<>();
        buf.reset();
        while (link.read(rx, 50) > 0) { }
        send(0x04, new byte[0]);
        long end = System.currentTimeMillis() + 15000;
        while (System.currentTimeMillis() < end) {
            byte[] p = next(end - System.currentTimeMillis());
            if (p == null) break;
            if ((p[0] & 0xFF) != TYPE_RESULT || p.length < 3 || (p[1] & 0xFF) != 0x04) continue;
            ArrayList<String> s = strings(p);
            if (s.isEmpty()) break;
            if (s.size() >= 3) {
                boolean dup = false;
                for (String[] r : rows) if (r[0].equals(s.get(0))) dup = true;
                if (!dup) rows.add(new String[]{s.get(0), s.get(1), s.get(2)});
            }
        }
        return rows;
    }

    /** Sends the network name and password; returns null on success or an error message. */
    String connect(String ssid, String pass) {
        byte[] s = ssid.getBytes(StandardCharsets.UTF_8);
        byte[] p = pass.getBytes(StandardCharsets.UTF_8);
        byte[] payload = new byte[2 + s.length + p.length];
        payload[0] = (byte) s.length;
        System.arraycopy(s, 0, payload, 1, s.length);
        payload[1 + s.length] = (byte) p.length;
        System.arraycopy(p, 0, payload, 2 + s.length, p.length);
        buf.reset();
        while (link.read(rx, 50) > 0) { }
        send(0x01, payload);
        long end = System.currentTimeMillis() + 30000;
        while (System.currentTimeMillis() < end) {
            byte[] pk = next(end - System.currentTimeMillis());
            if (pk == null) break;
            int type = pk[0] & 0xFF;
            if (type == TYPE_STATE && pk.length > 1 && (pk[1] & 0xFF) == 0x04) return null;
            if (type == TYPE_ERROR && pk.length > 1 && (pk[1] & 0xFF) != 0) {
                return (pk[1] & 0xFF) == 0x03
                        ? "The board could not join that network. Check the password."
                        : "The board refused the WiFi settings.";
            }
        }
        return "The board did not answer.";
    }
}
