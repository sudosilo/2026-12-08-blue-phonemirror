// Doors and little houses demos for Phone Mirror. Kept in a header so the Arduino
// builder does not move function prototypes above the structs they use.
#pragma once

// ---------- doors and houses demos ----------
// Drawn in code, no SD card needed. Every board runs the same script from one shared
// clock and draws only its own part, picked by its board number (spot across).
// Board 1 leads: it sends the clock over ESP-NOW (no WiFi setup needed) and over the
// TX wire when one is fitted. Other boards that hear nothing run on their own clock.
// White background, black line drawing, one red hat and one blue hat.

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define DEMO_CYCLE 62000UL
#define DEMO_GAP 60  // pretend space between screens, so walkers take a moment to cross

const uint16_t INK = 0x0000, PAPER = 0xFFFF;
const uint16_t RED_HAT = RGB565(220, 30, 30), BLUE_HAT = RGB565(30, 80, 220);
const uint16_t DOOR_TINT[6] = { RGB565(236, 200, 196), RGB565(196, 228, 226), RGB565(238, 222, 184),
                                RGB565(220, 204, 232), RGB565(204, 230, 204), RGB565(198, 212, 238) };
const uint16_t ROOM = RGB565(150, 140, 130), GLASS = RGB565(214, 232, 244), LIT = RGB565(252, 238, 170);
const uint16_t STONE = RGB565(200, 200, 200), CLOUD = RGB565(170, 170, 176);

volatile uint32_t demoRxT = 0, demoRxAt = 0;
volatile uint8_t demoRxN = 6;
uint32_t lastDemoTx = 0, lastDemoDraw = 0;

void demoHeard(uint32_t t, int n) {
  demoRxT = t;
  demoRxN = (uint8_t)constrain(n, 1, 40);
  demoRxAt = millis();
}

void onNow(const esp_now_recv_info_t *info, const uint8_t *d, int len) {
  if (len >= 9 && d[0] == 'P' && d[1] == 'M' && d[2] == 'D' && !isLeader()) {
    uint32_t t = d[4] | (d[5] << 8) | (d[6] << 16) | ((uint32_t)d[7] << 24);
    demoHeard(t, d[8]);
  }
}

bool nowReady = false;
void nowBegin() {
  if (esp_now_init() != ESP_OK) return;
  esp_now_register_recv_cb(onNow);
  esp_now_peer_info_t peer;
  memset(&peer, 0, sizeof(peer));
  memset(peer.peer_addr, 0xFF, 6);
  peer.channel = 0;
  peer.ifidx = WIFI_IF_AP;
  peer.encrypt = false;
  nowReady = esp_now_add_peer(&peer) == ESP_OK;
}

// ----- drawing into the frame buffer -----
void fbDisc(int cx, int cy, int r, uint16_t c) {
  for (int dy = -r; dy <= r; dy++) {
    int dx = (int)sqrtf((float)(r * r - dy * dy));
    fbRect(cx - dx, cy + dy, dx * 2 + 1, 1, c);
  }
}
void fbLine(int x0, int y0, int x1, int y1, int th, uint16_t c) {
  int dx = x1 - x0, dy = y1 - y0;
  int n = max(abs(dx), abs(dy));
  if (n == 0) n = 1;
  for (int i = 0; i <= n; i++) {
    int x = x0 + dx * i / n, y = y0 + dy * i / n;
    fbRect(x - th / 2, y - th / 2, th, th, c);
  }
}
void fbBox(int x, int y, int w, int h, int th, uint16_t c) {
  fbRect(x, y, w, th, c); fbRect(x, y + h - th, w, th, c);
  fbRect(x, y, th, h, c); fbRect(x + w - th, y, th, h, c);
}

enum { POSE_STAND, POSE_WALK, POSE_WAVE, POSE_KNOCK, POSE_FLAIL, POSE_SIT };

// Stick figure standing on (x, feet). s is size in percent, face -1 left, 1 right.
void drawFig(int x, int feet, int s, int pose, int face, float phase, uint16_t hat) {
  auto S = [&](int v) { return v * s / 100; };
  int th = max(2, S(4));
  int hy = feet - S(80), r = max(3, S(10));
  int neck = feet - S(68), hip = feet - S(34), sh = feet - S(62);
  if (pose == POSE_SIT) { hip = feet - S(8); neck = hip - S(34); sh = neck + S(6); hy = neck - S(12); }
  fbLine(x, neck, x, hip, th, INK);
  float sw = sinf(phase);
  if (pose == POSE_SIT) {
    fbLine(x, hip, x + face * S(16), hip, th, INK);
    fbLine(x + face * S(16), hip, x + face * S(16), feet, th, INK);
  } else {
    int step = pose == POSE_WALK ? (int)(sw * S(14)) : S(7);
    fbLine(x, hip, x + step, feet, th, INK);
    fbLine(x, hip, x - step, feet, th, INK);
  }
  int ax1, ay1, ax2, ay2;
  switch (pose) {
    case POSE_WALK: ax1 = x - (int)(sw * S(14)); ay1 = sh + S(26); ax2 = x + (int)(sw * S(14)); ay2 = sh + S(26); break;
    case POSE_WAVE: ax1 = x - S(12); ay1 = sh + S(26); ax2 = x + face * S(10) + (int)(sw * S(8)); ay2 = sh - S(22); break;
    case POSE_KNOCK: ax1 = x - face * S(6); ay1 = sh + S(26); ax2 = x + face * (S(20) + (int)(fabsf(sw) * S(6))); ay2 = sh - S(4); break;
    case POSE_FLAIL: ax1 = x - S(20) - (int)(sw * S(8)); ay1 = sh - S(18) + (int)(sw * S(14)); ax2 = x + S(20) + (int)(sw * S(8)); ay2 = sh - S(18) - (int)(sw * S(14)); break;
    case POSE_SIT: ax1 = x + face * S(14); ay1 = sh + S(14); ax2 = x + face * S(16); ay2 = sh + S(16); break;
    default: ax1 = x - S(10); ay1 = sh + S(28); ax2 = x + S(10); ay2 = sh + S(28);
  }
  fbLine(x, sh, ax1, ay1, th, INK);
  fbLine(x, sh, ax2, ay2, th, INK);
  fbDisc(x, hy, r, INK);
  fbDisc(x, hy, r - th + 1, PAPER);
  fbDisc(x + face * r / 2, hy - 1, max(1, th / 2), INK);
  if (hat != PAPER) {
    fbRect(x - r - S(2), hy - r - S(1), 2 * r + S(4), max(2, S(4)), hat);
    fbRect(x - r + S(3), hy - r - S(11), 2 * r - S(6), S(11), hat);
  }
}

// ----- the shared script -----
// Times in seconds within one 62 second cycle. Each cycle picks different houses.
struct Walker { bool on; float wx; int pose; int face; float phase; };

static inline float ramp(float t, float a, float b) { return t <= a ? 0 : t >= b ? 1 : (t - a) / (b - a); }
// door opens over a second from o, starts closing at c, shut a second later
static inline float doorEv(float t, float o, float c) { return min(ramp(t, o, o + 1), 1 - ramp(t, c, c + 1)); }

struct Script {
  float t; int cyc, n, me;
  int redA, redB, blueD, argA;
  float redArrive;
  bool houses;
  int localDoor;  // where a walker goes through the door, in screen pixels
  int wx0(int b) { return (b - 1) * (SCREEN_W + DEMO_GAP); }
  float doorX(int b) { return wx0(b) + localDoor; }
  void setup(uint32_t ms, int count, int mine, bool h) {
    houses = h;
    localDoor = h ? 140 : SCREEN_W / 2;
    n = max(1, count); me = mine;
    cyc = ms / DEMO_CYCLE;
    t = (ms % DEMO_CYCLE) / 1000.0f;
    redA = cyc % n + 1;
    redB = n == 1 ? 1 : (redA % n) + 1;
    if (n >= 3) redB = ((redA + 1) % n) + 1;
    blueD = n - (cyc % n);
    argA = (cyc * 2) % n + 1;
    redArrive = 2 + fabsf(doorX(redB) - doorX(redA)) / 45.0f;
  }
  float door(int b) {  // how far this board's door is open, 0 shut to 1 open
    float f = 0;
    if (b == redA) f = max(f, doorEv(t, 0, 2));
    if (b == redB && redB != redA) f = max(f, doorEv(t, redArrive + 2, redArrive + 3.6f));
    if (b == blueD) f = max(f, max(doorEv(t, 20, 23), doorEv(t, 25, 27)));
    f = max(f, doorEv(t, 30, 34));
    if (b == argA) f = max(f, doorEv(t, 40, 53));
    return f;
  }
  bool knocking(int b) { return b == redB && redB != redA && t >= redArrive && t < redArrive + 2; }
  bool raining() { return t >= 44 && t < 59; }
  Walker red() {
    Walker w = { false, 0, POSE_STAND, 1, 0 };
    int dir = doorX(redB) >= doorX(redA) ? 1 : -1;
    w.face = dir;
    if (t < 1) return w;
    if (t < 2 || redA == redB) { w.on = t < 2; w.wx = doorX(redA); return w; }
    if (t < redArrive) { w.on = true; w.wx = doorX(redA) + dir * 45.0f * (t - 2); w.pose = POSE_WALK; w.phase = w.wx * 0.12f; return w; }
    w.wx = doorX(redB) - (houses ? 10 : 0) * dir;
    if (t < redArrive + 2) { w.on = true; w.pose = POSE_KNOCK; w.phase = t * 9; return w; }
    if (t < redArrive + 3.6f) { w.on = true; return w; }
    if (houses && t < DEMO_CYCLE / 1000.0f - 1) {  // inside with the neighbour
      w.on = true; w.wx = wx0(redB) + 104; w.face = -1;
      w.pose = (t > 30 && t < 34) ? POSE_WAVE : POSE_STAND; w.phase = t * 8;
    }
    return w;
  }
  Walker blue() {
    Walker w = { false, doorX(blueD), POSE_STAND, 1, 0 };
    int dir = blueD * 2 > n ? 1 : -1;
    if (t >= 21 && t < 23) { w.on = true; w.face = ((int)(t * 1.5f) & 1) ? 1 : -1; return w; }
    if (t >= 26 && t < 27) { w.on = true; w.face = dir; return w; }
    if (t >= 27) {
      w.wx = doorX(blueD) + dir * 60.0f * (t - 27);
      w.on = w.wx > -80 && w.wx < wx0(n) + SCREEN_W + 80;
      w.face = dir; w.pose = POSE_WALK; w.phase = w.wx * 0.12f;
    }
    return w;
  }
  bool arguing() { return t >= 41 && t < 52; }
  int lookDir(int b) { return argA > b ? 1 : -1; }  // neighbours look toward the noise
};

// Rain that falls on every screen at once, placed in the shared world so a drop
// crossing a gap lands on the next board.
void drawRain(Script &sc, bool skipHouse) {
  int worldW = sc.wx0(sc.n) + SCREEN_W;
  int drops = sc.n * 46;
  float tt = sc.t;
  float fade = min(ramp(tt, 44, 45.5f), 1 - ramp(tt, 57.5f, 59));
  int shown = (int)(drops * fade);
  int ox = sc.wx0(sc.me);
  for (int i = 0; i < shown; i++) {
    uint32_t h = (uint32_t)i * 2654435761UL;
    int wx = (int)(h % (uint32_t)(worldW + 60)) - 30;
    int sp = 260 + (int)((h >> 8) % 120);
    int y = (int)((tt * sp) + ((h >> 4) % 400)) % (SCREEN_H + 30) - 20;
    int x = wx - ox - y / 6;
    if (x < -10 || x > SCREEN_W + 10) continue;
    if (skipHouse && x > 30 && x < 142 && y > 84 && y < 280) continue;
    fbLine(x, y, x - 2, y + 12, 2, INK);
    if (y > 270 && y < 292) fbRect(x - 4, sc.houses ? 279 : 291, 9, 2, INK);
  }
  // clouds drift across the whole wall
  for (int k = 0; k < sc.n * 2; k++) {
    int cx = (int)(k * 211 + tt * 8) % (worldW + 120) - 60 - ox;
    int cy = 14 + (k * 37) % 26;
    int r = 18 + (k * 13) % 10;
    if (cx < -60 || cx > SCREEN_W + 60) continue;
    int y = cy - (int)((1 - fade) * 60);
    fbDisc(cx, y, r, CLOUD); fbDisc(cx - r, y + 6, r - 6, CLOUD); fbDisc(cx + r, y + 6, r - 5, CLOUD);
  }
}

void drawWalker(Script &sc, Walker w, uint16_t hat, int feet, int size) {
  if (!w.on) return;
  int x = (int)w.wx - sc.wx0(sc.me);
  if (x < -40 || x > SCREEN_W + 40) return;
  drawFig(x, feet, size, w.pose, w.face, w.phase, hat);
}

// Close up: one big door per board, a window above it.
void drawDoorsScene(Script &sc) {
  const int G = 292, DX = 51, DY = 146, DW = 70, DH = G - DY;
  int b = sc.me;
  fbRect(0, 0, SCREEN_W, SCREEN_H, PAPER);
  fbRect(0, G, SCREEN_W, SCREEN_H - G, STONE);
  fbRect(0, G, SCREEN_W, 3, INK);
  // window, someone looks out of it while the neighbours argue
  bool look = sc.arguing() && b != sc.argA && sc.t > 41.5f;
  fbRect(DX, 40, DW, 56, look ? LIT : GLASS);
  if (look) { fbDisc(DX + DW / 2, 78, 8, INK); fbDisc(DX + DW / 2, 78, 6, PAPER); fbDisc(DX + DW / 2 + sc.lookDir(b) * 4, 77, 2, INK); fbLine(DX + DW / 2, 86, DX + DW / 2, 96, 3, INK); }
  fbBox(DX - 3, 37, DW + 6, 62, 3, INK);
  fbRect(DX + DW / 2 - 1, 40, 3, 56, INK);
  fbRect(DX - 8, 99, DW + 16, 4, INK);
  // door: the panel swings in on its left hinge and the room shows behind it
  float f = sc.door(b);
  int shake = sc.knocking(b) ? ((millis() / 70) & 1) * 2 - 1 : 0;
  fbRect(DX - 10, DY - 12, DW + 20, 6, INK);  // lintel
  fbRect(DX, DY, DW, DH, f > 0.02f ? ROOM : DOOR_TINT[(b - 1) % 6]);
  int pw = (int)(DW * (1 - 0.82f * f));
  if (f > 0.02f) {
    fbRect(DX, DY, pw, DH, DOOR_TINT[(b - 1) % 6]);
    fbRect(DX + pw - 2, DY, 3, DH, INK);
  } else {
    fbBox(DX + 10 + shake, DY + 12, DW - 20, 50, 2, INK);
    fbBox(DX + 10 + shake, DY + 74, DW - 20, 56, 2, INK);
    fbDisc(DX + DW - 10 + shake, DY + DH / 2 + 6, 4, INK);
  }
  fbBox(DX - 3, DY - 3, DW + 6, DH + 3, 3, INK);
  fbRect(DX + 22, 120, 26, 18, PAPER);
  fbBox(DX + 22, 120, 26, 18, 2, INK);
  for (int i = 0; i < b && i < 6; i++) fbDisc(DX + 26 + (i % 3) * 9, 125 + (i / 3) * 8, 2, INK);  // house number as dots
  // people at the door
  if (sc.t >= 31 && sc.t < 34) drawFig(DX + DW / 2, G, 100, POSE_WAVE, 1, sc.t * 9, PAPER);
  if (b == sc.argA && sc.t >= 41 && sc.t < 53) {
    float jump = fabsf(sinf(sc.t * 7)) * 8;
    bool out = sc.arguing();
    drawFig(out ? 30 : DX + 20, G - (out ? (int)jump : 0), 100, out ? POSE_FLAIL : POSE_STAND, 1, sc.t * 10, PAPER);
    drawFig(out ? 142 : DX + 50, G - (out ? (int)(8 - jump) : 0), 100, out ? POSE_FLAIL : POSE_STAND, -1, sc.t * 10 + 1.5f, PAPER);
  }
  drawWalker(sc, sc.blue(), BLUE_HAT, G, 100);
  drawWalker(sc, sc.red(), RED_HAT, G, 100);
  if (sc.raining()) drawRain(sc, false);
}

// Zoomed out: a little cut-open house per board with rooms and people inside.
void drawHousesScene(Script &sc) {
  const int G = 280, L = 30, R = 142, TOP = 140, MID = 210;
  int b = sc.me;
  float t = sc.t;
  fbRect(0, 0, SCREEN_W, SCREEN_H, PAPER);
  fbRect(0, G, SCREEN_W, SCREEN_H - G, STONE);
  fbRect(0, G, SCREEN_W, 3, INK);
  // roof, chimney with smoke while someone cooks
  uint16_t tint = DOOR_TINT[(b - 1) % 6];
  for (int y = 84; y < TOP; y++) {
    int half = (y - 84) * 64 / (TOP - 84);
    fbRect(86 - half, y, half * 2, 1, tint);
  }
  fbLine(22, TOP, 86, 84, 3, INK);
  fbLine(86, 84, 150, TOP, 3, INK);
  fbRect(112, 92, 12, 24, PAPER);
  fbBox(112, 92, 12, 24, 3, INK);
  int act = (b + sc.cyc) % 3;  // 0 cooking, 1 watching TV, 2 pacing
  if (act == 0) for (int k = 0; k < 4; k++) {
    float p = fmodf(t * 0.6f + k * 0.25f, 1.0f);
    int sx = 118 + (int)(sinf((p + k) * 6) * 6), sy = 88 - (int)(p * 70);
    fbDisc(sx, sy, 3 + (int)(p * 6), STONE);
  }
  // walls and floors
  fbRect(L, TOP, R - L, G - TOP, PAPER);
  fbRect(L, TOP, 3, G - TOP, INK);
  fbRect(R - 3, TOP, 3, G - TOP - 38, INK);  // right wall has the door low down
  fbRect(L, TOP, R - L, 3, INK);
  fbRect(L, MID, R - L, 3, INK);
  fbLine(48, MID, 64, TOP + 3, 2, INK);  // stairs
  // door in the right wall
  float f = sc.door(b);
  int shake = sc.knocking(b) ? ((millis() / 70) & 1) * 2 - 1 : 0;
  if (f > 0.05f) fbLine(R - 1, G - 38, R - 1 + (int)(22 * f), G - 38 + (int)(10 * f), 3, INK);
  else fbRect(R - 3 + shake, G - 38, 4, 38, tint == PAPER ? INK : RGB565(90, 90, 90));
  // upstairs: a sleeper who sits up when the neighbours start arguing, a lamp
  bool sleeper = (b + sc.cyc) % 2 == 0;
  fbRect(70, MID - 12, 44, 10, tint);
  fbBox(70, MID - 12, 44, 10, 2, INK);
  if (sleeper) {
    if (sc.arguing() && b != sc.argA) drawFig(80, MID - 12, 40, POSE_SIT, sc.lookDir(b), 0, PAPER);
    else {
      fbDisc(76, MID - 17, 5, INK); fbDisc(76, MID - 17, 3, PAPER);
      fbLine(81, MID - 15, 108, MID - 15, 3, INK);
      int zp = (int)(fmodf(t, 2.0f) * 8);
      fbLine(84, MID - 30 - zp, 90, MID - 30 - zp, 2, INK); fbLine(90, MID - 30 - zp, 84, MID - 24 - zp, 2, INK); fbLine(84, MID - 24 - zp, 90, MID - 24 - zp, 2, INK);
    }
  }
  bool lamp = !(t >= 30 && t < 34 && ((int)(t * 4) & 1));
  fbLine(126, MID - 2, 126, MID - 26, 2, INK);
  fbRect(119, MID - 34, 14, 8, lamp ? LIT : PAPER);
  fbBox(119, MID - 34, 14, 8, 2, INK);
  // downstairs: kitchen stove or TV, and the resident
  if (act == 0) { fbBox(38, G - 24, 22, 24, 2, INK); fbDisc(44, G - 26, 3, INK); fbDisc(54, G - 26, 3, INK); }
  if (act == 1) {
    uint16_t glow = ((int)(t * 6) & 1) ? GLASS : LIT;
    fbRect(38, G - 34, 26, 18, glow); fbBox(38, G - 34, 26, 18, 2, INK); fbLine(51, G - 16, 51, G, 2, INK);
  }
  int rx = 88, rface = -1, rpose = POSE_STAND;
  float rph = t * 8;
  if (act == 2) { rx = 70 + (int)(sinf(t * 0.8f) * 22); rface = cosf(t * 0.8f) > 0 ? 1 : -1; rpose = POSE_WALK; rph = rx * 0.25f; }
  if (act == 1) { rx = 92; rpose = POSE_SIT; rface = -1; }
  if (act == 0) { rx = 72; rface = -1; }
  if (t >= 30 && t < 34) { rpose = POSE_WAVE; rph = t * 9; }  // everyone at once
  if (sc.arguing() && b != sc.argA) { rx = sc.lookDir(b) > 0 ? 126 : 46; rface = sc.lookDir(b); rpose = POSE_STAND; }
  bool residentHome = !(b == sc.blueD && t >= 26) && !(b == sc.argA && t >= 41 && t < 53);
  if (residentHome) drawFig(rx, G, 44, rpose, rface, rph, PAPER);
  // the argument happens in the front yard
  if (b == sc.argA && t >= 41 && t < 53) {
    float jump = fabsf(sinf(t * 7)) * 5;
    bool out = sc.arguing();
    drawFig(out ? 150 : 104, G - (out ? (int)jump : 0), 44, out ? POSE_FLAIL : POSE_STAND, out ? 1 : -1, t * 10, PAPER);
    drawFig(out ? 166 : 118, G - (out ? (int)(5 - jump) : 0), 44, out ? POSE_FLAIL : POSE_STAND, -1, t * 10 + 1.5f, PAPER);
  }
  drawWalker(sc, sc.blue(), BLUE_HAT, G, 44);
  drawWalker(sc, sc.red(), RED_HAT, G, 44);
  if (sc.raining()) drawRain(sc, true);
}

void runDemo(bool houses, bool fresh) {
  uint32_t now = millis();
  bool synced = !isLeader() && demoRxAt != 0 && now - demoRxAt < LINK_TIMEOUT;
  uint32_t clock = synced ? demoRxT + (now - demoRxAt) : now;
  int count = synced ? demoRxN : cfgCount;
  if (isLeader() && now - lastDemoTx > 200) {
    lastDemoTx = now;
    uint8_t p[9] = { 'P', 'M', 'D', 1, (uint8_t)now, (uint8_t)(now >> 8), (uint8_t)(now >> 16), (uint8_t)(now >> 24), (uint8_t)cfgCount };
    if (nowReady) esp_now_send(nullptr, p, sizeof(p));
    char b[40];
    snprintf(b, sizeof(b), "@D,%lu,%d", (unsigned long)now, cfgCount);
    linkSend(b);
  }
  if (!fresh && now - lastDemoDraw < 40) return;
  lastDemoDraw = now;
  setRot(0);
  fbW = SCREEN_W; fbH = SCREEN_H;
  Script sc;
  sc.setup(clock, count, cfgCol + 1, houses);
  if (houses) drawHousesScene(sc); else drawDoorsScene(sc);
  present();
}

