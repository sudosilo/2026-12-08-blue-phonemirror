package wtf.mohave.phonemirror;

import android.content.Context;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;

import java.nio.charset.StandardCharsets;

/** Talks to the board's built-in USB serial port straight through the Android USB host API. */
public class UsbLink {

    static final int ESPRESSIF_VID = 0x303A;

    UsbDeviceConnection conn;
    UsbInterface intf;
    UsbEndpoint in;
    UsbEndpoint out;
    final byte[] rx = new byte[512];

    static UsbDevice findBoard(Context ctx) {
        UsbManager um = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        if (um == null) return null;
        for (UsbDevice d : um.getDeviceList().values()) {
            if (d.getVendorId() == ESPRESSIF_VID) return d;
        }
        return null;
    }

    static boolean hasPermission(Context ctx, UsbDevice d) {
        UsbManager um = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        return um != null && um.hasPermission(d);
    }

    /** Returns null when the board is missing or has no permission. */
    static UsbLink open(Context ctx) {
        UsbDevice d = findBoard(ctx);
        if (d == null || !hasPermission(ctx, d)) return null;
        UsbManager um = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        UsbLink link = new UsbLink();
        for (int i = 0; i < d.getInterfaceCount(); i++) {
            UsbInterface f = d.getInterface(i);
            if (f.getInterfaceClass() != UsbConstants.USB_CLASS_CDC_DATA) continue;
            UsbEndpoint ein = null, eout = null;
            for (int e = 0; e < f.getEndpointCount(); e++) {
                UsbEndpoint ep = f.getEndpoint(e);
                if (ep.getType() != UsbConstants.USB_ENDPOINT_XFER_BULK) continue;
                if (ep.getDirection() == UsbConstants.USB_DIR_IN) ein = ep;
                else eout = ep;
            }
            if (ein != null && eout != null) {
                link.intf = f;
                link.in = ein;
                link.out = eout;
                break;
            }
        }
        if (link.intf == null) return null;
        link.conn = um.openDevice(d);
        if (link.conn == null) return null;
        if (!link.conn.claimInterface(link.intf, true)) {
            link.conn.close();
            return null;
        }
        return link;
    }

    void drain() {
        while (conn.bulkTransfer(in, rx, rx.length, 30) > 0) { }
    }

    /** Asks the board for its firmware greeting. Returns the greeting or null. */
    String hello() {
        drain();
        write("BHEL".getBytes(StandardCharsets.US_ASCII), 1000);
        StringBuilder sb = new StringBuilder();
        long end = System.currentTimeMillis() + 1500;
        while (System.currentTimeMillis() < end) {
            int n = conn.bulkTransfer(in, rx, rx.length, 200);
            if (n > 0) {
                sb.append(new String(rx, 0, n, StandardCharsets.US_ASCII));
                int at = sb.indexOf("PHONEMIRROR");
                if (at >= 0) {
                    int nl = sb.indexOf("\n", at);
                    if (nl > at) return sb.substring(at, nl).trim();
                }
            }
        }
        return null;
    }

    boolean write(byte[] data, int timeoutMs) {
        int off = 0;
        while (off < data.length) {
            int chunk = Math.min(16384, data.length - off);
            int n = conn.bulkTransfer(out, data, off, chunk, timeoutMs);
            if (n <= 0) return false;
            off += n;
        }
        return true;
    }

    boolean sendFrame(byte[] jpg) {
        int n = jpg.length;
        byte[] pkt = new byte[8 + n];
        pkt[0] = 'B'; pkt[1] = 'M'; pkt[2] = 'I'; pkt[3] = 'R';
        pkt[4] = (byte) n; pkt[5] = (byte) (n >> 8); pkt[6] = (byte) (n >> 16); pkt[7] = (byte) (n >> 24);
        System.arraycopy(jpg, 0, pkt, 8, n);
        if (!write(pkt, 2000)) return false;
        long end = System.currentTimeMillis() + 3000;
        while (System.currentTimeMillis() < end) {
            int r = conn.bulkTransfer(in, rx, rx.length, 500);
            for (int i = 0; i < r; i++) if (rx[i] == 'K') return true;
        }
        return false;
    }

    void close() {
        try {
            conn.releaseInterface(intf);
        } catch (Exception ignored) {
        }
        try {
            conn.close();
        } catch (Exception ignored) {
        }
    }
}
