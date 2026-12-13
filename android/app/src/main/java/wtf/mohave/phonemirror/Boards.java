package wtf.mohave.phonemirror;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.wifi.WifiManager;

import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;

/** Finds every Phone Mirror board on the WiFi and keeps the wall layout. */
public class Boards {

    static final int WALL_PORT = 8688;

    public static class Board {
        String id;
        String ip;
        int version;

        Board(String id, String ip, int version) {
            this.id = id;
            this.ip = ip;
            this.version = version;
        }
    }

    // ---------- layout settings ----------

    static final String MODE_ONE = "one";
    static final String MODE_WALL = "wall";
    static final String MODE_ALL = "all";

    static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences("mirror", Context.MODE_PRIVATE);
    }

    static String mode(Context c) { return prefs(c).getString("mode", MODE_ONE); }
    static void setMode(Context c, String m) { prefs(c).edit().putString("mode", m).apply(); }
    static int cols(Context c) { return prefs(c).getInt("cols", 1); }
    static void setCols(Context c, int v) { prefs(c).edit().putInt("cols", Math.max(1, Math.min(20, v))).apply(); }
    static boolean wide(Context c) { return prefs(c).getBoolean("wide", true); }
    static void setWide(Context c, boolean v) { prefs(c).edit().putBoolean("wide", v).apply(); }
    static int gap(Context c) { return prefs(c).getInt("gap", 0); }
    static void setGap(Context c, int v) { prefs(c).edit().putInt("gap", Math.max(0, Math.min(60, v))).apply(); }

    static ArrayList<String> order(Context c) {
        ArrayList<String> out = new ArrayList<>();
        for (String s : prefs(c).getString("order", "").split(",")) if (!s.isEmpty()) out.add(s);
        return out;
    }

    static void setOrder(Context c, ArrayList<String> ids) {
        prefs(c).edit().putString("order", String.join(",", ids)).apply();
    }

    static boolean flipped(Context c, String id) {
        return prefs(c).getBoolean("flip_" + id, false);
    }

    static void setFlipped(Context c, String id, boolean v) {
        prefs(c).edit().putBoolean("flip_" + id, v).apply();
    }

    static LinkedHashMap<String, String> known(Context c) {
        LinkedHashMap<String, String> m = new LinkedHashMap<>();
        for (String s : prefs(c).getString("known", "").split(",")) {
            String[] p = s.split("@");
            if (p.length == 2) m.put(p[0], p[1]);
        }
        return m;
    }

    static void saveKnown(Context c, ArrayList<Board> boards) { saveKnown(c, boards, false); }

    static void saveKnown(Context c, ArrayList<Board> boards, boolean prune) {
        if (!prune || boards.isEmpty()) { addKnown(c, boards, known(c)); return; }
        // a full search drops boards that no longer answer (old ids from older firmware)
        LinkedHashMap<String, String> m = new LinkedHashMap<>();
        java.util.HashSet<String> live = new java.util.HashSet<>();
        for (Board b : boards) live.add(b.id);
        ArrayList<String> kept = new ArrayList<>();
        for (String id : order(c)) if (live.contains(id)) kept.add(id);
        setOrder(c, kept);
        addKnown(c, boards, m);
    }

    static void addKnown(Context c, ArrayList<Board> boards, LinkedHashMap<String, String> m) {
        for (Board b : boards) m.put(b.id, b.ip);
        StringBuilder sb = new StringBuilder();
        for (String k : m.keySet()) {
            if (sb.length() > 0) sb.append(',');
            sb.append(k).append('@').append(m.get(k));
        }
        prefs(c).edit().putString("known", sb.toString()).apply();
        ArrayList<String> ord = order(c);
        for (Board b : boards) if (!ord.contains(b.id)) ord.add(b.id);
        setOrder(c, ord);
    }

    // ---------- discovery ----------

    static String wifiBase(Context ctx) {
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
            for (android.net.Network n : cm.getAllNetworks()) {
                android.net.NetworkCapabilities caps = cm.getNetworkCapabilities(n);
                if (caps == null || !caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)) continue;
                android.net.LinkProperties lp = cm.getLinkProperties(n);
                if (lp == null) continue;
                for (android.net.LinkAddress la : lp.getLinkAddresses()) {
                    if (la.getAddress() instanceof java.net.Inet4Address) {
                        byte[] a = la.getAddress().getAddress();
                        return (a[0] & 0xFF) + "." + (a[1] & 0xFF) + "." + (a[2] & 0xFF) + "." + (a[3] & 0xFF);
                    }
                }
            }
        } catch (Exception ignored) {
        }
        ArrayList<String> local = localWifiIps();
        return local.isEmpty() ? null : local.get(0);
    }

    /** Every WiFi address this phone holds, including the one it has while running its own hotspot. */
    static ArrayList<String> localWifiIps() {
        ArrayList<String> out = new ArrayList<>();
        try {
            for (java.net.NetworkInterface ni : java.util.Collections.list(java.net.NetworkInterface.getNetworkInterfaces())) {
                if (!ni.isUp() || ni.isLoopback()) continue;
                String name = ni.getName().toLowerCase();
                if (!(name.startsWith("wlan") || name.startsWith("swlan") || name.startsWith("ap")
                        || name.startsWith("softap") || name.startsWith("wifi") || name.startsWith("p2p"))) continue;
                for (java.net.InetAddress a : java.util.Collections.list(ni.getInetAddresses())) {
                    if (a instanceof java.net.Inet4Address && a.isSiteLocalAddress()) out.add(a.getHostAddress());
                }
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    static String broadcastAddress(Context ctx) {
        String me = wifiBase(ctx);
        if (me == null) return "255.255.255.255";
        return me.substring(0, me.lastIndexOf('.')) + ".255";
    }

    /** Asks one address for its greeting over the frame port. */
    /** The phone's WiFi network, so board traffic skips any VPN. Null while the phone only runs a hotspot. */
    static volatile android.net.Network wifiNet;
    static volatile String hotspotPrefix = "~";

    static android.net.Network findWifiNet(Context ctx) {
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
            for (android.net.Network n : cm.getAllNetworks()) {
                android.net.NetworkCapabilities caps = cm.getNetworkCapabilities(n);
                if (caps != null && caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                        && !caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_VPN)) return n;
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    /** Sends a board socket over WiFi instead of through a VPN. */
    static void bindToWifi(Context ctx, Socket s, String ip) {
        if (wifiNet == null && ctx != null) wifiNet = findWifiNet(ctx);
        android.net.Network n = wifiNet;
        if (n != null && !ip.startsWith(hotspotPrefix)) {
            try { n.bindSocket(s); } catch (Exception ignored) { }
        }
    }

    static Board hello(String ip) {
        try (Socket s = new Socket()) {
            bindToWifi(null, s, ip);
            s.connect(new InetSocketAddress(ip, MirrorService.FRAME_PORT), 900);
            s.setSoTimeout(1500);
            OutputStream os = s.getOutputStream();
            os.write("BHEL".getBytes(StandardCharsets.US_ASCII));
            os.flush();
            InputStream is = s.getInputStream();
            StringBuilder sb = new StringBuilder();
            int c;
            while ((c = is.read()) >= 0 && c != '\n' && sb.length() < 120) sb.append((char) c);
            return parse(sb.toString(), ip);
        } catch (Exception e) {
            return null;
        }
    }

    static Board parse(String line, String fallbackIp) {
        if (line == null) return null;
        int at = line.indexOf("PHONEMIRROR");
        if (at < 0) return null;
        String[] p = line.substring(at).trim().split(" ");
        if (p.length < 6) return null;
        int v = 0;
        try {
            v = Integer.parseInt(p[1]);
        } catch (Exception ignored) {
        }
        String ip = p[4].contains(".") ? p[4] : fallbackIp;
        return new Board(p[5], ip, v);
    }

    /** Adds a board, keeping two boards apart even when old firmware gives them the same id. */
    static void add(LinkedHashMap<String, Board> found, Board bd) {
        Board have = found.get(bd.id);
        if (have != null && !have.ip.equals(bd.ip)) {
            for (Board o : found.values()) if (o.ip.equals(bd.ip)) return;
            bd.id = bd.id + "-" + bd.ip.substring(bd.ip.lastIndexOf('.') + 1);
        }
        found.put(bd.id, bd);
    }

    /** Listens for board announcements and sweeps the network; returns every board found. */
    static ArrayList<Board> find(Context ctx) {
        LinkedHashMap<String, Board> found = new LinkedHashMap<>();
        wifiNet = findWifiNet(ctx);
        String cmIp0 = null;
        try {
            if (wifiNet != null) {
                android.net.ConnectivityManager cm = (android.net.ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
                for (android.net.LinkAddress la : cm.getLinkProperties(wifiNet).getLinkAddresses())
                    if (la.getAddress() instanceof java.net.Inet4Address) cmIp0 = la.getAddress().getHostAddress();
            }
        } catch (Exception ignored) {
        }
        hotspotPrefix = "~";
        for (String ip : localWifiIps()) {
            if (cmIp0 == null || !ip.substring(0, ip.lastIndexOf('.')).equals(cmIp0.substring(0, cmIp0.lastIndexOf('.')))) {
                hotspotPrefix = ip.substring(0, ip.lastIndexOf('.') + 1);
            }
        }

        // announcements
        WifiManager wifi = (WifiManager) ctx.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        WifiManager.MulticastLock lock = wifi.createMulticastLock("phonemirror-find");
        lock.setReferenceCounted(false);
        lock.acquire();
        try (DatagramSocket sock = new DatagramSocket(null)) {
            sock.setReuseAddress(true);
            sock.setBroadcast(true);
            sock.bind(new InetSocketAddress(MirrorService.BEACON_PORT));
            sock.setSoTimeout(400);
            long end = System.currentTimeMillis() + 4000;
            byte[] b = new byte[256];
            while (System.currentTimeMillis() < end) {
                DatagramPacket pk = new DatagramPacket(b, b.length);
                try {
                    sock.receive(pk);
                } catch (SocketTimeoutException t) {
                    continue;
                }
                String msg = new String(pk.getData(), 0, pk.getLength(), StandardCharsets.UTF_8).trim();
                Board bd = parse(msg, pk.getAddress().getHostAddress());
                if (bd != null && !bd.ip.startsWith("192.168.4.")) add(found, bd);
            }
        } catch (Exception ignored) {
        } finally {
            lock.release();
        }

        // sweep
        java.util.LinkedHashSet<String> mine = new java.util.LinkedHashSet<>();
        String cmIp = wifiBase(ctx);
        if (cmIp != null) mine.add(cmIp);
        mine.addAll(localWifiIps());
        java.util.LinkedHashSet<String> bases = new java.util.LinkedHashSet<>();
        for (String m : mine) if (!m.startsWith("192.168.4.")) bases.add(m.substring(0, m.lastIndexOf('.') + 1));
        if (!bases.isEmpty()) {
            java.util.concurrent.ExecutorService pool = java.util.concurrent.Executors.newFixedThreadPool(64);
            ArrayList<java.util.concurrent.Future<Board>> jobs = new ArrayList<>();
            for (String base : bases) for (int i = 1; i < 255; i++) {
                final String ip = base + i;
                if (mine.contains(ip)) continue;
                jobs.add(pool.submit(() -> hello(ip)));
            }
            for (java.util.concurrent.Future<Board> f : jobs) {
                try {
                    Board bd = f.get();
                    if (bd != null) add(found, bd);
                } catch (Exception ignored) {
                }
            }
            pool.shutdownNow();
        }
        ArrayList<Board> out = new ArrayList<>(found.values());
        saveKnown(ctx, out, true);
        return out;
    }

    /** Boards in wall order with their latest known address. */
    static ArrayList<Board> wallBoards(Context ctx) {
        LinkedHashMap<String, String> k = known(ctx);
        ArrayList<Board> out = new ArrayList<>();
        for (String id : order(ctx)) {
            String ip = k.get(id);
            if (ip != null) out.add(new Board(id, ip, 0));
        }
        return out;
    }

    // ---------- Rainbow Run driver ----------

    static volatile boolean rainbowOn = false;

    static void startRainbow(Context ctx) {
        if (rainbowOn) return;
        rainbowOn = true;
        final Context c = ctx.getApplicationContext();
        new Thread(() -> {
            DatagramSocket direct = null;
            try (DatagramSocket sock = new DatagramSocket()) {
                sock.setBroadcast(true);
                // board addresses go out over WiFi, never through a VPN
                direct = new DatagramSocket();
                wifiNet = findWifiNet(c);
                if (wifiNet != null) {
                    try { wifiNet.bindSocket(direct); } catch (Exception ignored) { }
                }
                InetAddress bcast = InetAddress.getByName(broadcastAddress(c));
                long lastCfg = 0;
                long t0 = System.currentTimeMillis();
                while (rainbowOn) {
                    long now = System.currentTimeMillis();
                    if (now - lastCfg > 2000) {
                        lastCfg = now;
                        sendConfig(c, direct, sock);
                    }
                    int t = (int) (now - t0);
                    ArrayList<Board> wb = wallBoards(c);
                    int cols = cols(c);
                    int rows = Math.max(1, (wb.size() + cols - 1) / cols);
                    byte[] tick = new byte[]{'B', 'T', 'K', (byte) t, (byte) (t >> 8), (byte) (t >> 16), (byte) (t >> 24),
                            (byte) cols, (byte) rows, (byte) (wide(c) ? 1 : 0), (byte) gap(c)};
                    sock.send(new DatagramPacket(tick, tick.length, bcast, WALL_PORT));
                    for (Board b : wb) {
                        DatagramSocket out = b.ip.startsWith(hotspotPrefix) ? sock : direct;
                        try { out.send(new DatagramPacket(tick, tick.length, InetAddress.getByName(b.ip), WALL_PORT)); } catch (Exception ignored) { }
                    }
                    Thread.sleep(200);
                }
            } catch (Exception ignored) {
            } finally {
                if (direct != null) direct.close();
                rainbowOn = false;
            }
        }, "mirror-rainbow").start();
    }

    /** Tells every board where it sits on the wall. */
    static void sendConfig(Context c, DatagramSocket direct, DatagramSocket hotspot) throws Exception {
        ArrayList<Board> boards = wallBoards(c);
        int cols = cols(c);
        int rows = Math.max(1, (boards.size() + cols - 1) / cols);
        boolean wide = wide(c);
        for (int i = 0; i < boards.size(); i++) {
            Board b = boards.get(i);
            byte[] id = (b.id + "    ").substring(0, 4).getBytes(StandardCharsets.US_ASCII);
            int flags = (wide ? 1 : 0) | (flipped(c, b.id) ? 2 : 0);
            byte[] pkt = new byte[]{'B', 'C', 'F', id[0], id[1], id[2], id[3],
                    (byte) (i % cols), (byte) (i / cols), (byte) cols, (byte) rows, (byte) flags, (byte) gap(c)};
            DatagramSocket out = b.ip.startsWith(hotspotPrefix) ? hotspot : direct;
            try { out.send(new DatagramPacket(pkt, pkt.length, InetAddress.getByName(b.ip), WALL_PORT)); } catch (Exception ignored) { }
        }
    }
}
