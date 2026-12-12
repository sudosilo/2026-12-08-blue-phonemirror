// 2026-12-08-blue-phonemirror v1
// Tiny phone screen mirror for the ESP32-C6 board with the 1.47 inch ST7789 display.
// The phone app streams JPEG frames over TCP; this firmware draws them.
// WiFi: the board always runs its own hotspot, and also joins a network
// if one is set through the web flasher (Improv serial).
// With a Phone Mirror pack on the microSD card the board runs a photo book or a
// scrolling wall picture whenever no phone is sending frames. Boards wired TX to RX
// in a chain keep in step: the top left board sends start and sync ticks, every
// board draws its own slice from its own card.

#include <WiFi.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>
#include <SPI.h>
#include <SD.h>
#include <esp_now.h>

#define FW_NAME "2026-12-08-blue-phonemirror"
#define FW_VERSION "8"
#define BOARD_NAME "ESP32-C6-LCD-1.47"

#define PIN_MOSI 6
#define PIN_SCLK 7
#define PIN_CS 14
#define PIN_DC 15
#define PIN_RST 21
#define PIN_BL 22
#define PIN_LED 8
#define PIN_BOOT 9

// The microSD slot shares the display SPI bus (MOSI 6, SCLK 7, MISO 5).
// At boot the card is tried once. A missing, blank or unformatted card is put
// back off the bus with its chip select held high, so it cannot scramble the
// screen. The card is only ever read, never written or formatted.
#define PIN_SD_CS 4
#define PIN_SD_MISO 5

// Sync wire between boards: TX (GPIO16) of one board to RX (GPIO17) of the next,
// plus a shared ground. These are the pins marked TX and RX on the header.
#define PIN_LINK_TX 16
#define PIN_LINK_RX 17

#define SCREEN_W 172
#define SCREEN_H 320

#define FRAME_PORT 8686
#define BEACON_PORT 8687
#define AP_PASS "bluemirror"
#define MAX_JPEG (64 * 1024)
#define WALL_PORT 8688
#define CHUNK 1400

#define BLUE565 0x1C9F
#define WHITE565 0xFFFF
#define BLACK565 0x0000
#define GREY565 0x52AA

// Made in setup: the fast private bus when the card is not used, the shared bus when it is.
Arduino_DataBus *bus = nullptr;
Arduino_ST7789 *tft = nullptr;
Arduino_GFX *gfx = nullptr;
bool sdBus = false;
bool sdActive = false;      // a picture from the SD card is on screen
bool sdWasActive = false;   // cleared whenever something else draws, so the card redraws

String cfgLine();
void applyCfg(const String &line);
void savePosition(int col, int row);
String sdSummary();

JPEGDEC jpeg;
Preferences prefs;
WiFiServer server(FRAME_PORT);
WiFiClient client;
WiFiUDP udp;

uint8_t *jpgBuf = nullptr;
uint16_t *fb = nullptr;      // off-screen frame so a whole wall of boards can flip at once
int fbW = SCREEN_W, fbH = SCREEN_H;
String boardId;
String apName;
String staSsid;
String staPass;
bool streaming = false;
bool framesShown = false;  // once a phone frame is on screen, it stays until the next one
uint32_t bootDownMs = 0;
uint8_t curRot = 0;      // 0 portrait, 1 or 3 landscape
bool flipLand = false;   // long press BOOT turns landscape the other way

void setRot(uint8_t r) {
  if (r == curRot) return;
  curRot = r;
  gfx->setRotation(r);
  gfx->fillScreen(BLACK565);
}
uint32_t lastBeacon = 0;
uint32_t lastFrameMs = 0;
uint32_t lastIdleDraw = 0;
String lastIdleKey;

// ---------- LED ----------
void led(uint8_t r, uint8_t g, uint8_t b) {
  rgbLedWrite(PIN_LED, r, g, b);
}

// ---------- screen ----------
void centerText(const String &s, int y, uint8_t size, uint16_t color) {
  gfx->setTextSize(size);
  gfx->setTextColor(color);
  int w = s.length() * 6 * size;
  int x = (SCREEN_W - w) / 2;
  if (x < 0) x = 0;
  gfx->setCursor(x, y);
  gfx->print(s);
}

void drawIdle(bool force) {
  String staIp = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("");
  String key = staIp + "|" + staSsid + "|" + String(client && client.connected());
  if (!force && key == lastIdleKey) return;
  lastIdleKey = key;
  setRot(0);

  gfx->fillScreen(WHITE565);
  gfx->fillRect(0, 0, SCREEN_W, 44, BLUE565);
  gfx->fillRect(0, 44, SCREEN_W, 3, BLACK565);
  centerText("PHONE", 6, 2, WHITE565);
  centerText("MIRROR", 24, 2, WHITE565);
  gfx->fillRect(0, SCREEN_H - 40, SCREEN_W, 34, WHITE565);

  int y = 62;
  centerText("HOTSPOT", y, 1, BLUE565); y += 12;
  centerText(apName, y, 1, BLACK565); y += 12;
  centerText("PASS " AP_PASS, y, 1, BLACK565); y += 12;
  centerText("192.168.4.1", y, 1, BLACK565); y += 22;

  centerText("WIFI", y, 1, BLUE565); y += 12;
  if (staSsid.length() == 0) {
    centerText("not set", y, 1, GREY565); y += 12;
  } else {
    centerText(staSsid.substring(0, 28), y, 1, BLACK565); y += 12;
    if (staIp.length()) centerText(staIp, y, 1, BLACK565);
    else centerText("joining...", y, 1, GREY565);
    y += 12;
  }
  y += 22;

  gfx->drawRect(10, y, SCREEN_W - 20, 70, BLACK565);
  gfx->drawRect(11, y + 1, SCREEN_W - 22, 68, BLACK565);
  centerText("Plug into phone", y + 14, 1, BLACK565);
  centerText("by USB, open app", y + 28, 1, BLACK565);
  centerText("and tap START", y + 42, 1, BLUE565);

  centerText(sdSummary(), SCREEN_H - 66, 1, GREY565);
  centerText(String(FW_NAME).substring(11) + " v" FW_VERSION, SCREEN_H - 54, 1, GREY565);
  centerText("ID " + boardId, SCREEN_H - 36, 3, BLUE565);
  gfx->fillRect(0, SCREEN_H - 6, SCREEN_W, 6, BLUE565);
  sdWasActive = false;
}

int jpegDraw(JPEGDRAW *p) {
  if (!fb) {
    gfx->draw16bitRGBBitmap(p->x, p->y, p->pPixels, p->iWidth, p->iHeight);
    return 1;
  }
  for (int row = 0; row < p->iHeight; row++) {
    int y = p->y + row;
    if (y >= fbH) break;
    int w = p->iWidth;
    if (p->x + w > fbW) w = fbW - p->x;
    if (w <= 0) continue;
    memcpy(fb + y * fbW + p->x, p->pPixels + row * p->iWidth, w * 2);
  }
  return 1;
}

void present() {
  if (!fb) return;
  if (sdBus) {  // shared bus: one window, then the whole frame in one burst
    gfx->startWrite();
    tft->writeAddrWindow(0, 0, fbW, fbH);
    SPI.writePixels(fb, (uint32_t)fbW * fbH * 2);
    gfx->endWrite();
  } else {
    gfx->draw16bitRGBBitmap(0, 0, fb, fbW, fbH);
  }
}

// One line that says which board this is and what is on it.
// Sent at boot and whenever the web flasher asks with BIDQ.
String idLine() {
  return String("BOARDID ") + boardId + " " + FW_NAME + " " + FW_VERSION + " " + BOARD_NAME;
}

String helloLine() {
  return String("PHONEMIRROR ") + FW_VERSION + " " + SCREEN_W + " " + SCREEN_H + " " +
         (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("0")) + " " + boardId;
}

// ---------- Improv serial (WiFi setup from the web flasher) ----------
enum { IMPROV_STATE = 0x01, IMPROV_ERROR = 0x02, IMPROV_RPC = 0x03, IMPROV_RESULT = 0x04 };
enum { ST_READY = 0x02, ST_PROVISIONING = 0x03, ST_PROVISIONED = 0x04 };
enum { ERR_NONE = 0x00, ERR_INVALID = 0x01, ERR_UNKNOWN_CMD = 0x02, ERR_CONNECT = 0x03 };

uint8_t impBuf[256];
size_t impLen = 0;

void improvSend(uint8_t type, const uint8_t *data, uint8_t len) {
  uint8_t pkt[300];
  size_t n = 0;
  const char *hdr = "IMPROV";
  for (int i = 0; i < 6; i++) pkt[n++] = hdr[i];
  pkt[n++] = 1;
  pkt[n++] = type;
  pkt[n++] = len;
  for (int i = 0; i < len; i++) pkt[n++] = data[i];
  uint8_t sum = 0;
  for (size_t i = 0; i < n; i++) sum += pkt[i];
  pkt[n++] = sum;
  pkt[n++] = '\n';
  Serial.write(pkt, n);
  Serial.flush();
}

void improvState(uint8_t s) { improvSend(IMPROV_STATE, &s, 1); }
void improvError(uint8_t e) { improvSend(IMPROV_ERROR, &e, 1); }

void improvResult(uint8_t cmd, const String *strs, int count) {
  uint8_t d[256];
  size_t n = 2;
  d[0] = cmd;
  for (int i = 0; i < count; i++) {
    size_t l = strs[i].length();
    if (n + 1 + l > 250) break;
    d[n++] = (uint8_t)l;
    memcpy(d + n, strs[i].c_str(), l);
    n += l;
  }
  d[1] = (uint8_t)(n - 2);
  improvSend(IMPROV_RESULT, d, (uint8_t)n);
}

bool joinWifi(uint32_t waitMs) {
  if (staSsid.length() == 0) return false;
  WiFi.begin(staSsid.c_str(), staPass.c_str());
  uint32_t t = millis();
  while (millis() - t < waitMs) {
    if (WiFi.status() == WL_CONNECTED) return true;
    delay(200);
  }
  return WiFi.status() == WL_CONNECTED;
}

void improvHandle(const uint8_t *data, uint8_t len) {
  if (len < 2) { improvError(ERR_INVALID); return; }
  uint8_t cmd = data[0];
  if (cmd == 0x01) {
    if (len < 4) { improvError(ERR_INVALID); return; }
    uint8_t sl = data[2];
    if (sl == 0 || 3 + sl >= len) { improvError(ERR_INVALID); return; }
    uint8_t pl = data[3 + sl];
    if (4 + sl + pl > len) { improvError(ERR_INVALID); return; }
    String ssid((const char *)(data + 3), sl);
    String pass((const char *)(data + 4 + sl), pl);
    improvState(ST_PROVISIONING);
    framesShown = false;
    staSsid = ssid;
    staPass = pass;
    WiFi.disconnect();
    drawIdle(true);
    if (joinWifi(20000)) {
      prefs.putString("ssid", staSsid);
      prefs.putString("pass", staPass);
      improvState(ST_PROVISIONED);
      String none[1];
      improvResult(0x01, none, 0);
    } else {
      staSsid = prefs.getString("ssid", "");
      staPass = prefs.getString("pass", "");
      improvError(ERR_CONNECT);
      improvState(ST_READY);
      if (staSsid.length()) WiFi.begin(staSsid.c_str(), staPass.c_str());
    }
    drawIdle(true);
  } else if (cmd == 0x02) {
    if (WiFi.status() == WL_CONNECTED) {
      improvState(ST_PROVISIONED);
      String none[1];
      improvResult(0x02, none, 0);
    } else {
      improvState(ST_READY);
    }
  } else if (cmd == 0x03) {
    String info[4] = { FW_NAME, FW_VERSION, "ESP32-C6", String("Phone Mirror ") + boardId };
    improvResult(0x03, info, 4);
  } else if (cmd == 0x04) {
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n && i < 20; i++) {
      String row[3] = { WiFi.SSID(i), String(WiFi.RSSI(i)),
                        WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "NO" : "YES" };
      if (row[0].length() == 0) continue;
      improvResult(0x04, row, 3);
    }
    String none[1];
    improvResult(0x04, none, 0);
    WiFi.scanDelete();
  } else {
    improvError(ERR_UNKNOWN_CMD);
  }
}

void improvFeed(uint8_t c) {
  if (impLen < 6) {
    const char *hdr = "IMPROV";
    if (c == (uint8_t)hdr[impLen]) {
      impBuf[impLen++] = c;
    } else if (c == 'I') {
      impBuf[0] = 'I';
      impLen = 1;
    } else {
      impLen = 0;
    }
    return;
  }
  impBuf[impLen++] = c;
  if (impLen >= 9) {
    uint8_t len = impBuf[8];
    if (impLen == (size_t)(9 + len + 1)) {
      uint8_t sum = 0;
      for (size_t i = 0; i < impLen - 1; i++) sum += impBuf[i];
      if (sum == impBuf[impLen - 1] && impBuf[6] == 1 && impBuf[7] == IMPROV_RPC) {
        improvHandle(impBuf + 9, len);
      }
      impLen = 0;
    }
  }
  if (impLen >= sizeof(impBuf)) impLen = 0;
}

// ---------- USB stream (phone app over the USB cable) ----------
bool usbActive = false;
uint32_t lastUsbFrame = 0;

bool rainbowActive = false;
uint32_t lastPhoneMs = 0;  // last time a phone frame was drawn

// Decodes a frame into the off-screen buffer; shows it right away unless hold is set.
void drawJpeg(uint32_t len, bool show) {
  framesShown = true;
  lastPhoneMs = millis();
  rainbowActive = false;
  if (jpeg.openRAM(jpgBuf, len, jpegDraw)) {
    bool land = jpeg.getWidth() > jpeg.getHeight();
    setRot(land ? (flipLand ? 3 : 1) : 0);
    fbW = land ? SCREEN_H : SCREEN_W;
    fbH = land ? SCREEN_W : SCREEN_H;
    jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
    jpeg.decode(0, 0, 0);
    jpeg.close();
    if (show) present();
  }
}

void handleUsbPacket() {
  uint8_t h[4];
  if (Serial.readBytes(h, 4) != 4) return;
  if (h[0] != 'B') return;
  if (h[1] == 'H' && h[2] == 'E' && h[3] == 'L') {
    Serial.print(helloLine());
    Serial.print("\n");
    Serial.flush();
    return;
  }
  if (h[1] == 'I' && h[2] == 'D' && h[3] == 'Q') {
    Serial.print(idLine());
    Serial.print("\n");
    Serial.flush();
    return;
  }
  if (h[1] == 'C' && h[2] == 'F' && h[3] == 'Q') {
    Serial.print(cfgLine());
    Serial.print("\n");
    Serial.flush();
    return;
  }
  if (h[1] == 'C' && h[2] == 'F' && h[3] == 'G') {
    String line = Serial.readStringUntil('\n');
    applyCfg(line);
    Serial.print(cfgLine());
    Serial.print("\n");
    Serial.flush();
    return;
  }
  if (h[1] == 'M' && h[2] == 'I' && h[3] == 'R') {
    uint8_t l[4];
    if (Serial.readBytes(l, 4) != 4) return;
    uint32_t len = l[0] | (l[1] << 8) | (l[2] << 16) | ((uint32_t)l[3] << 24);
    if (len == 0 || len > MAX_JPEG) return;
    if (Serial.readBytes(jpgBuf, len) != len) return;
    if (streaming) endStream();
    if (!usbActive) {
      usbActive = true;
      led(0, 0, 40);
    }
    drawJpeg(len, true);
    Serial.write((uint8_t)'K');
    Serial.flush();
    lastUsbFrame = millis();
  }
}

void serialPoll() {
  while (Serial.available()) {
    int c = Serial.peek();
    if (impLen == 0 && c == 'B') {
      handleUsbPacket();
      continue;
    }
    Serial.read();
    improvFeed((uint8_t)c);
  }
  if (usbActive && millis() - lastUsbFrame > 3000) {
    usbActive = false;
    led(0, 0, 0);
    if (!framesShown) drawIdle(true);
  }
}

// ---------- discovery beacon ----------
void sendBeacon() {
  String msg = String("PHONEMIRROR ") + FW_VERSION + " " + SCREEN_W + " " + SCREEN_H + " ";
  IPAddress ap = WiFi.softAPIP();
  String apMsg = msg + ap.toString() + " " + boardId;
  udp.beginPacket(IPAddress(ap[0], ap[1], ap[2], 255), BEACON_PORT);
  udp.print(apMsg);
  udp.endPacket();
  if (WiFi.status() == WL_CONNECTED) {
    String staMsg = msg + WiFi.localIP().toString() + " " + boardId;
    udp.beginPacket(WiFi.broadcastIP(), BEACON_PORT);
    udp.print(staMsg);
    udp.endPacket();
  }
}

// ---------- frame stream ----------
bool readExact(uint8_t *dst, size_t n, uint32_t timeoutMs) {
  size_t got = 0;
  uint32_t t = millis();
  while (got < n) {
    int a = client.available();
    if (a > 0) {
      int r = client.read(dst + got, min((size_t)a, n - got));
      if (r > 0) { got += r; t = millis(); }
    } else {
      if (!client.connected()) return false;
      if (millis() - t > timeoutMs) return false;
      delay(1);
    }
  }
  return true;
}

void drawIdle(bool force);
void endStream() {
  if (client) client.stop();
  streaming = false;
  led(0, 0, 0);
  if (!framesShown) drawIdle(true);
}

void serviceClient() {
  if (!client || !client.connected()) {
    if (streaming) endStream();
    WiFiClient c = server.accept();
    if (c) {
      client = c;
      client.setNoDelay(true);
      streaming = true;
      lastFrameMs = millis();
      led(0, 0, 40);
    }
    return;
  }
  if (client.available() >= 4) {
    uint8_t h[4];
    if (!readExact(h, 4, 3000)) { endStream(); return; }
    if (h[0] == 'B' && h[1] == 'H' && h[2] == 'E' && h[3] == 'L') {
      client.print(helloLine());
      client.print("\n");
      lastFrameMs = millis();
      return;
    }
    uint32_t len = h[0] | (h[1] << 8) | (h[2] << 16) | ((uint32_t)h[3] << 24);
    if (len == 0xFFFFFFFF) {  // wall flip: show the held frame now
      present();
      client.write((uint8_t)'K');
      lastFrameMs = millis();
      return;
    }
    bool hold = (len & 0x80000000) != 0;
    len &= 0x7FFFFFFF;
    if (len == 0 || len > MAX_JPEG) { endStream(); return; }
    if (!readExact(jpgBuf, len, 3000)) { endStream(); return; }
    drawJpeg(len, !hold);
    client.write((uint8_t)'K');
    lastFrameMs = millis();
  } else if (millis() - lastFrameMs > 8000) {
    endStream();
  }
}

// ---------- broadcast frames and Rainbow Run (many boards on one network) ----------
uint16_t udpFid = 0xFFFF;
uint64_t udpGot = 0;
uint8_t udpCnt = 0;
uint32_t udpLen = 0;
uint8_t pkt[CHUNK + 16];

// this board's spot on the wall
int cellCol = 0, cellRow = 0, wallCols = 1, wallRows = 1, bezel = 0;
bool wallWide = false, cellFlip = false;
int32_t tickOffset = 0;
uint32_t lastTick = 0, lastRainbowDraw = 0;

static inline void fbRect(int x, int y, int w, int h, uint16_t c) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > fbW) w = fbW - x;
  if (y + h > fbH) h = fbH - y;
  if (w <= 0 || h <= 0) return;
  for (int j = 0; j < h; j++) {
    uint16_t *row = fb + (y + j) * fbW + x;
    for (int i = 0; i < w; i++) row[i] = c;
  }
}

// Draws this board's slice of one shared animation, placed by the shared clock.
void drawRainbow() {
  if (!fb) return;
  int tw = wallWide ? SCREEN_H : SCREEN_W;
  int th = wallWide ? SCREEN_W : SCREEN_H;
  setRot(wallWide ? (flipLand ? 3 : 1) : 0);
  fbW = tw; fbH = th;
  int worldW = wallCols * tw + (wallCols - 1) * bezel;
  int worldH = wallRows * th + (wallRows - 1) * bezel;
  int ox = cellCol * (tw + bezel);
  int oy = cellRow * (th + bezel);
  uint32_t t = millis() + tickOffset;
  int unit = th / 10; if (unit < 8) unit = 8;
  int trail = worldW / 2 + unit * 8;
  int span = worldW + trail + unit * 6;
  int headX = (int)((t / 6) % span) - unit * 4;
  int baseY = worldH / 2;
  const uint16_t bands[6] = { 0xF800, 0xFC00, 0xFFE0, 0x07E0, 0x1C9F, 0x801F };
  fbRect(0, 0, fbW, fbH, 0xE73F);  // pale sky
  for (int sx = 0; sx < 40; sx++) {  // twinkles fixed in world space
    int wx = (sx * 977 + 131) % (worldW + 1), wy = (sx * 571 + 37) % (worldH + 1);
    if (((t / 300) + sx) % 3 == 0) fbRect(wx - ox, wy - oy, 3, 3, 0xFFFF);
  }
  int bandH = unit / 2 + 1;
  for (int x = headX - trail; x < headX; x += 4) {
    int wave = ((x / (unit * 2)) & 1) ? bandH / 2 : 0;
    for (int b = 0; b < 6; b++) {
      int y = baseY - 3 * bandH + b * bandH + wave;
      fbRect(x - ox, y - oy, 4, bandH, bands[b]);
    }
  }
  // the runner: a blue block with a black outline and eyes
  int bx = headX - ox, by = baseY - unit * 2 - oy;
  fbRect(bx - 2, by - 2, unit * 3 + 4, unit * 3 + 4, 0x0000);
  fbRect(bx, by, unit * 3, unit * 3, 0x1C9F);
  fbRect(bx + unit * 2, by + unit / 2, unit / 2, unit / 2, 0xFFFF);
  fbRect(bx + unit * 2, by + unit * 3 / 2, unit / 2, unit / 2, 0xFFFF);
  int leg = ((t / 120) & 1) ? unit / 2 : 0;
  fbRect(bx + leg, by + unit * 3, unit / 2, unit / 2, 0x0000);
  fbRect(bx + unit * 2 - leg, by + unit * 3, unit / 2, unit / 2, 0x0000);
  if (cellFlip) {  // board mounted upside down: turn the slice around
    int n = fbW * fbH;
    for (int i = 0; i < n / 2; i++) { uint16_t a = fb[i]; fb[i] = fb[n - 1 - i]; fb[n - 1 - i] = a; }
  }
  present();
}

void udpPoll() {
  int n;
  while ((n = udp.parsePacket()) > 0) {
    if (n > (int)sizeof(pkt)) { udp.flush(); continue; }
    udp.read(pkt, n);
    if (n >= 8 && pkt[0] == 'B' && pkt[1] == 'M' && pkt[2] == 'F') {
      uint16_t fid = pkt[3] | (pkt[4] << 8);
      uint8_t idx = pkt[5], cnt = pkt[6];
      int dl = n - 8;
      if (cnt == 0 || cnt > 46 || idx >= cnt) continue;
      if (fid != udpFid) { udpFid = fid; udpGot = 0; udpCnt = cnt; udpLen = 0; }
      memcpy(jpgBuf + idx * CHUNK, pkt + 8, dl);
      udpGot |= (1ULL << idx);
      if (idx == cnt - 1) udpLen = idx * CHUNK + dl;
      if (udpLen && udpGot == ((cnt == 64) ? ~0ULL : ((1ULL << cnt) - 1))) {
        if (!streaming && !usbActive) {
          drawJpeg(udpLen, true);
          lastFrameMs = millis();
        }
        udpFid = 0xFFFF;
      }
    } else if (n >= 12 && pkt[0] == 'B' && pkt[1] == 'C' && pkt[2] == 'F') {
      // config for one board: id(4) col row cols rows wide flip bezel
      char idc[5] = { (char)pkt[3], (char)pkt[4], (char)pkt[5], (char)pkt[6], 0 };
      String id(idc);
      if (id == boardId) {
        cellCol = pkt[7]; cellRow = pkt[8]; wallCols = max(1, (int)pkt[9]); wallRows = max(1, (int)pkt[10]);
        wallWide = pkt[11] & 1; cellFlip = (pkt[11] >> 1) & 1; bezel = n > 12 ? pkt[12] : 0;
        savePosition(cellCol, cellRow);  // the app's wall spot is also the SD wall spot
      }
    } else if (n >= 7 && pkt[0] == 'B' && pkt[1] == 'T' && pkt[2] == 'K') {
      uint32_t t = pkt[3] | (pkt[4] << 8) | (pkt[5] << 16) | ((uint32_t)pkt[6] << 24);
      tickOffset = (int32_t)(t - millis());
      lastTick = millis();
      if (!rainbowActive && !streaming && !usbActive) { rainbowActive = true; led(0, 0, 40); }
    }
  }
  if (rainbowActive) {
    if (millis() - lastTick > 3000) { rainbowActive = false; led(0, 0, 0); }
    else if (millis() - lastRainbowDraw > 33) { lastRainbowDraw = millis(); drawRainbow(); framesShown = true; }
  }
}

// ---------- microSD photo book and wall ----------
// Card layout, made by the SD card packer page:
//   /pm/tall/000/000000.jpg ...    172x320 JPEG photos for tall framed boards
//   /pm/square/000/000000.jpg ...  172x172 JPEG photos for square framed boards
//   /pm/wall.txt                   "cols rows gap" of the wall the pictures were cut for
//   /pm/wall/00000_r0.raw ...      one wide picture per row of boards, stored column by
//                                  column (320 pixels each, RGB565 little endian)
// Numbers run with no gaps, 1000 files per folder.

#define LINK_TIMEOUT 3000

enum { MODE_OFF = 0, MODE_BOOK = 1, MODE_WALL = 2, MODE_DOORS = 3, MODE_HOUSES = 4 };

bool sdReady = false;
int nTall = 0, nSquare = 0, nWall = 0;
int gridCols = 1, gridRows = 1, gridGap = 0;
int cfgCol = 0, cfgRow = 0, cfgMode = MODE_BOOK, cfgSecs = 8, cfgSpeed = 60;
int cfgCount = 6;  // boards in a demo scene
void demoHeard(uint32_t t, int n);
bool cfgSquare = false;
uint8_t *sdBuf = nullptr;  // read buffer for wall columns
#define SD_BUF_COLS 32

uint32_t sdHoldUntil = 0;   // info screen shown on demand pauses the card

// Keeps the card deselected so it never answers display traffic.
void sdRelease() {
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);
  pinMode(PIN_SD_MISO, INPUT_PULLUP);
}

String sdPath(char kind, int i, int row) {
  char p[40];
  if (kind == 't') snprintf(p, sizeof(p), "/pm/tall/%03d/%06d.jpg", i / 1000, i);
  else if (kind == 's') snprintf(p, sizeof(p), "/pm/square/%03d/%06d.jpg", i / 1000, i);
  else snprintf(p, sizeof(p), "/pm/wall/%05d_r%d.raw", i, row);
  return String(p);
}

// Counts numbered files without listing big folders: doubles, then halves.
int sdCount(char kind) {
  if (!SD.exists(sdPath(kind, 0, 0))) return 0;
  int lo = 1, hi = 2;  // file lo-1 exists
  while (hi <= (1 << 20) && SD.exists(sdPath(kind, hi - 1, 0))) { lo = hi; hi *= 2; }
  while (hi - lo > 1) {  // file lo-1 exists, file hi-1 does not
    int mid = (lo + hi) / 2;
    if (SD.exists(sdPath(kind, mid - 1, 0))) lo = mid; else hi = mid;
  }
  return lo;
}

// Tries the card once at boot, before the screen starts.
bool sdProbe() {
  pinMode(PIN_CS, OUTPUT);
  digitalWrite(PIN_CS, HIGH);  // screen off the bus while the card is tried
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);
  SPI.begin(PIN_SCLK, PIN_SD_MISO, PIN_MOSI, -1);
  bool ok = SD.begin(PIN_SD_CS, SPI, 20000000, "/sd", 3, false);
  if (!ok) ok = SD.begin(PIN_SD_CS, SPI, 4000000, "/sd", 3, false);
  if (ok) {
    nTall = sdCount('t');
    nSquare = sdCount('s');
    nWall = 0;
    File f = SD.open("/pm/wall.txt");
    if (f) {
      String t = f.readString();
      f.close();
      int c = 0, r = 0, g = 0;
      if (sscanf(t.c_str(), "%d %d %d", &c, &r, &g) == 3 && c > 0 && r > 0 && c <= 40 && r <= 40) {
        gridCols = c; gridRows = r; gridGap = max(0, g);
        nWall = sdCount('w');
      }
    }
    if (nTall + nSquare + nWall > 0) return true;
    SD.end();
  }
  SPI.end();
  sdRelease();
  return false;
}

void loadCfg() {
  cfgCol = prefs.getInt("col", 0);
  cfgRow = prefs.getInt("row", 0);
  cfgMode = prefs.getInt("mode", MODE_BOOK);
  cfgSquare = prefs.getBool("square", false);
  cfgSecs = prefs.getInt("secs", 8);
  cfgSpeed = prefs.getInt("speed", 60);
  cfgCount = prefs.getInt("count", 6);
}

void savePosition(int col, int row) {
  col = constrain(col, 0, 39); row = constrain(row, 0, 39);
  if (col == cfgCol && row == cfgRow) return;
  cfgCol = col; cfgRow = row;
  prefs.putInt("col", cfgCol);
  prefs.putInt("row", cfgRow);
}

bool isLeader() { return cfgCol == 0 && cfgRow == 0; }

String cfgLine() {
  const char *m = cfgMode == MODE_WALL ? "wall" : cfgMode == MODE_OFF ? "off" : cfgMode == MODE_DOORS ? "doors" : cfgMode == MODE_HOUSES ? "houses" : "book";
  return String("BOARDCFG id=") + boardId + " col=" + (cfgCol + 1) + " row=" + (cfgRow + 1) +
         " mode=" + m + " frame=" + (cfgSquare ? "square" : "tall") + " secs=" + cfgSecs +
         " speed=" + cfgSpeed + " sd=" + (sdReady ? "yes" : "no") + " tall=" + nTall +
         " square=" + nSquare + " wall=" + nWall + " grid=" + gridCols + "x" + gridRows +
         " gap=" + gridGap + " count=" + cfgCount + " ver=" FW_VERSION;
}

// "col=2 row=1 mode=wall frame=square secs=8 speed=60", any subset, positions count from 1.
void applyCfg(const String &line) {
  int i = 0;
  while (i < (int)line.length()) {
    int sp = line.indexOf(' ', i);
    if (sp < 0) sp = line.length();
    String kv = line.substring(i, sp);
    i = sp + 1;
    int eq = kv.indexOf('=');
    if (eq <= 0) continue;
    String k = kv.substring(0, eq), v = kv.substring(eq + 1);
    v.trim();
    if (k == "col") savePosition(v.toInt() - 1, cfgRow);
    else if (k == "row") savePosition(cfgCol, v.toInt() - 1);
    else if (k == "mode") {
      cfgMode = v == "wall" ? MODE_WALL : v == "off" ? MODE_OFF : v == "doors" ? MODE_DOORS : v == "houses" ? MODE_HOUSES : MODE_BOOK;
      prefs.putInt("mode", cfgMode);
    } else if (k == "frame") {
      cfgSquare = v == "square";
      prefs.putBool("square", cfgSquare);
    } else if (k == "secs") {
      cfgSecs = constrain(v.toInt(), 2, 3600);
      prefs.putInt("secs", cfgSecs);
    } else if (k == "speed") {
      cfgSpeed = constrain(v.toInt(), 5, 600);
      prefs.putInt("speed", cfgSpeed);
    } else if (k == "count") {
      cfgCount = constrain(v.toInt(), 1, 40);
      prefs.putInt("count", cfgCount);
    }
  }
  sdWasActive = false;  // redraw from scratch with the new settings
}

// ---------- sync wire ----------
// Lines look like "@W,img,pos10,speed*CK" or "@P,n,secs*CK", CK is a hex byte sum.
// The leader (top left board) sends them; every other board acts on them and
// passes them on through its own TX, so boards can be chained in any order.
char lnBuf[72];
int lnLen = 0;
uint32_t lastLinkRx = 0;
char linkKind = 0;
int linkImg = 0, linkSpeed = 60;
int32_t linkPos10 = 0;
uint32_t linkAt = 0, linkN = 0;
uint32_t lastLinkTx = 0;

void linkSend(const char *body) {
  uint8_t ck = 0;
  for (const char *c = body; *c; c++) ck += (uint8_t)*c;
  char line[80];
  snprintf(line, sizeof(line), "%s*%02X\n", body, ck);
  Serial1.print(line);
}

void linkLine() {
  lnBuf[lnLen] = 0;
  char *star = strrchr(lnBuf, '*');
  if (lnBuf[0] != '@' || !star) return;
  *star = 0;
  uint8_t ck = 0;
  for (char *c = lnBuf; *c; c++) ck += (uint8_t)*c;
  if (strtoul(star + 1, nullptr, 16) != ck) return;
  if (isLeader()) return;  // the leader keeps its own time
  int a = 0, b = 0, c = 0;
  if (lnBuf[1] == 'W' && sscanf(lnBuf + 2, ",%d,%d,%d", &a, &b, &c) == 3) {
    linkKind = 'W'; linkImg = a; linkPos10 = b; linkSpeed = c; linkAt = millis();
  } else if (lnBuf[1] == 'P' && sscanf(lnBuf + 2, ",%d,%d", &a, &b) == 2) {
    linkKind = 'P'; linkN = (uint32_t)a; linkAt = millis();
  } else if (lnBuf[1] == 'D') {
    unsigned long t = 0;
    if (sscanf(lnBuf + 2, ",%lu,%d", &t, &a) != 2) return;
    linkKind = 'D';
    demoHeard((uint32_t)t, a);
  } else {
    return;
  }
  lastLinkRx = millis();
  *star = '*';
  Serial1.print(lnBuf);  // pass it down the chain
  Serial1.print('\n');
}

void linkPoll() {
  while (Serial1.available()) {
    char c = (char)Serial1.read();
    if (c == '\n' || c == '\r') {
      if (lnLen > 0) linkLine();
      lnLen = 0;
    } else if (lnLen < (int)sizeof(lnBuf) - 1) {
      if (c == '@') lnLen = 0;  // boot noise before a line is dropped
      lnBuf[lnLen++] = c;
    } else {
      lnLen = 0;
    }
  }
}

// ---------- photo book ----------
uint32_t bookN = 0, bookShownN = 0xFFFFFFFF, bookStart = 0;

bool showPhoto(char kind, int idx) {
  File f = SD.open(sdPath(kind, idx, 0));
  if (!f) return false;
  size_t len = f.size();
  bool ok = len > 0 && len <= MAX_JPEG && f.read(jpgBuf, len) == len;
  f.close();
  if (!ok || !jpeg.openRAM(jpgBuf, len, jpegDraw)) return false;
  setRot(0);
  fbW = SCREEN_W; fbH = SCREEN_H;
  int w = jpeg.getWidth(), h = jpeg.getHeight();
  int x = w < SCREEN_W ? (SCREEN_W - w) / 2 : 0;
  int y = h < SCREEN_H ? (SCREEN_H - h) / 2 : 0;
  if (w < SCREEN_W || h < SCREEN_H) memset(fb, 0, SCREEN_W * SCREEN_H * 2);
  jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
  jpeg.decode(x, y, 0);
  jpeg.close();
  present();
  return true;
}

void runBook(bool synced, bool fresh) {
  uint32_t now = millis();
  uint32_t n;
  if (synced) {
    n = linkN;
  } else {
    if (fresh) bookStart = now - bookN * cfgSecs * 1000UL;
    n = (now - bookStart) / (cfgSecs * 1000UL);
    bookN = n;
    if (isLeader() && now - lastLinkTx > 1000) {  // followers change with the leader
      lastLinkTx = now;
      char b[32];
      snprintf(b, sizeof(b), "@P,%lu,%d", (unsigned long)n, cfgSecs);
      linkSend(b);
    }
  }
  if (!fresh && n == bookShownN) return;
  bookShownN = n;
  char kind = 't';
  int count = nTall;
  if ((cfgSquare && nSquare > 0) || nTall == 0) { kind = 's'; count = nSquare; }
  if (count == 0) return;
  // each board shows a different photo, all change together
  uint32_t slot = cfgRow * 40 + cfgCol;
  uint32_t pick = (n * 2654435761UL + slot * 40503UL) % (uint32_t)count;
  for (int tries = 0; tries < 3 && !showPhoto(kind, (pick + tries) % count); tries++) {}
}

// ---------- wall picture scrolling across all boards ----------
File wallFile;
int wallOpen = -1, wallW = 0;
int wallLastIc = 0;
bool wallDrawn = false;
int wallImg = 0;
uint32_t wallStart = 0;
uint32_t lastWallDraw = 0;

int canvasW() { return gridCols * SCREEN_W + (gridCols - 1) * gridGap; }

bool wallOpenImg(int img) {
  if (img == wallOpen) return wallW > 0;
  if (wallFile) wallFile.close();
  wallOpen = img;
  wallW = 0;
  int row = min(cfgRow, gridRows - 1);
  wallFile = SD.open(sdPath('w', img, row));
  if (wallFile) wallW = wallFile.size() / (SCREEN_H * 2);
  wallDrawn = false;
  return wallW > 0;
}

// Fills screen columns sx..sx+n-1 with picture columns ic..ic+n-1, black outside the picture.
void wallColumns(int sx, int n, int ic) {
  int x = 0;
  while (x < n) {
    int c = ic + x;
    if (c < 0 || c >= wallW) {
      for (int y = 0; y < SCREEN_H; y++) fb[y * SCREEN_W + sx + x] = 0;
      x++;
      continue;
    }
    int k = min(n - x, wallW - c);
    if (k > SD_BUF_COLS) k = SD_BUF_COLS;
    wallFile.seek((uint32_t)c * SCREEN_H * 2);
    size_t want = (size_t)k * SCREEN_H * 2;
    if (wallFile.read(sdBuf, want) != want) memset(sdBuf, 0, want);
    const uint16_t *col = (const uint16_t *)sdBuf;
    for (int j = 0; j < k; j++) {
      uint16_t *dst = fb + sx + x + j;
      const uint16_t *src = col + j * SCREEN_H;
      for (int y = 0; y < SCREEN_H; y++) dst[y * SCREEN_W] = src[y];
    }
    x += k;
  }
}

// pos is how far the picture has travelled in from the right edge of the whole wall.
void wallDraw(int img, int pos, bool fresh) {
  setRot(0);
  fbW = SCREEN_W; fbH = SCREEN_H;
  if (!wallOpenImg(img)) {
    if (!wallDrawn || fresh) { memset(fb, 0, SCREEN_W * SCREEN_H * 2); present(); wallDrawn = true; }
    return;
  }
  int gx0 = min(cfgCol, gridCols - 1) * (SCREEN_W + gridGap);
  int ic = gx0 - (canvasW() - pos);  // picture column under screen column 0
  if (wallDrawn && !fresh && ic == wallLastIc) return;
  int d = ic - wallLastIc;
  if (!wallDrawn || fresh || d < 0 || d >= SCREEN_W) {
    if (wallDrawn && !fresh && d < 0 && d > -4) return;  // tiny step back from a sync tick: wait
    wallColumns(0, SCREEN_W, ic);
  } else {
    for (int y = 0; y < SCREEN_H; y++) {
      uint16_t *row = fb + y * SCREEN_W;
      memmove(row, row + d, (SCREEN_W - d) * 2);
    }
    wallColumns(SCREEN_W - d, d, ic + SCREEN_W - d);
  }
  wallLastIc = ic;
  wallDrawn = true;
  present();
}

void runWall(bool synced, bool fresh) {
  uint32_t now = millis();
  int img, pos;
  if (synced) {
    img = linkImg;
    pos = (int)((linkPos10 + (int32_t)((now - linkAt) * linkSpeed / 100)) / 10);
  } else {
    if (fresh) wallStart = now;
    if (!wallOpenImg(wallImg)) {  // missing picture: go on to the next one
      wallImg = (wallImg + 1) % max(1, nWall);
      wallStart = now;
      wallOpenImg(wallImg);
    }
    int len = canvasW() + max(wallW, 1);
    pos = (int)((now - wallStart) * (uint32_t)cfgSpeed / 1000);
    if (pos >= len) {  // picture has left the wall, start the next one
      wallImg = (wallImg + 1) % max(1, nWall);
      wallStart = now;
      pos = 0;
    }
    img = wallImg;
    if (isLeader() && now - lastLinkTx > 100) {
      lastLinkTx = now;
      char b[40];
      snprintf(b, sizeof(b), "@W,%d,%ld,%d", img, (long)((now - wallStart) * (uint32_t)cfgSpeed / 100), cfgSpeed);
      linkSend(b);
    }
  }
  if (!fresh && now - lastWallDraw < 15) return;
  lastWallDraw = now;
  wallDraw(img, pos, fresh);
}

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

// Runs the card whenever no phone is sending. Returns true while it owns the screen.
bool sdRun(bool phoneBusy) {
  uint32_t now = millis();
  bool demo = cfgMode == MODE_DOORS || cfgMode == MODE_HOUSES;
  bool want = (sdReady || demo) && cfgMode != MODE_OFF && !phoneBusy && now > sdHoldUntil;
  if (!want) {
    sdActive = false;
    sdWasActive = false;
    return false;
  }
  bool fresh = !sdWasActive;
  sdWasActive = true;
  sdActive = true;
  if (demo) {
    static int lastDemo = -1;
    if (cfgMode != lastDemo) { fresh = true; lastDemo = cfgMode; }
    runDemo(cfgMode == MODE_HOUSES, fresh);
    return true;
  }
  bool synced = !isLeader() && lastLinkRx != 0 && now - lastLinkRx < LINK_TIMEOUT;
  int mode = cfgMode;
  if (synced) mode = linkKind == 'W' ? MODE_WALL : MODE_BOOK;
  if (mode == MODE_WALL && nWall == 0) mode = MODE_BOOK;
  if (mode == MODE_BOOK && nTall + nSquare == 0) mode = MODE_WALL;
  static int lastMode = -1;
  static bool lastSynced = false;
  if (mode != lastMode || synced != lastSynced) { fresh = true; lastMode = mode; lastSynced = synced; }
  if (fresh) { bookShownN = 0xFFFFFFFF; wallDrawn = false; }
  if (mode == MODE_WALL) runWall(synced, fresh);
  else runBook(synced, fresh);
  return true;
}

String sdSummary() {
  if (cfgMode == MODE_DOORS || cfgMode == MODE_HOUSES)
    return String(cfgMode == MODE_DOORS ? "Doors" : "Houses") + " demo " + String(cfgCol + 1) + " of " + String(cfgCount);
  if (!sdReady) return String("SD none");
  String s = "SD " + String(nTall + nSquare) + " pics";
  if (nWall) s += " " + String(nWall) + " wall";
  s += " @" + String(cfgCol + 1) + "," + String(cfgRow + 1);
  return s;
}

// ---------- setup / loop ----------
void setup() {
  Serial.setRxBufferSize(16384);
  Serial.setTimeout(1500);
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  Serial1.begin(115200, SERIAL_8N1, PIN_LINK_RX, PIN_LINK_TX);
  sdReady = sdProbe();
  if (sdReady) {  // card in use: the screen shares the SPI bus with it
    bus = new Arduino_HWSPI(PIN_DC, PIN_CS, PIN_SCLK, PIN_MOSI, PIN_SD_MISO, &SPI, true);
    sdBus = true;
  } else {
    bus = new Arduino_ESP32SPI(PIN_DC, PIN_CS, PIN_SCLK, PIN_MOSI, GFX_NOT_DEFINED);
  }
  tft = new Arduino_ST7789(bus, PIN_RST, 0, true, SCREEN_W, SCREEN_H, 34, 0, 34, 0);
  gfx = tft;
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, HIGH);
  gfx->begin(40000000);
  gfx->fillScreen(WHITE565);
  led(0, 0, 20);

  jpgBuf = (uint8_t *)malloc(MAX_JPEG);
  fb = (uint16_t *)malloc(SCREEN_W * SCREEN_H * 2);
  if (sdReady) sdBuf = (uint8_t *)malloc(SD_BUF_COLS * SCREEN_H * 2);
  if (!sdBuf) sdReady = false;

  prefs.begin("phonemirror", false);
  staSsid = prefs.getString("ssid", "");
  staPass = prefs.getString("pass", "");
  flipLand = prefs.getBool("flip", false);
  loadCfg();

  uint64_t mac = ESP.getEfuseMac();
  char suffix[8];
  snprintf(suffix, sizeof(suffix), "%04X", (uint16_t)((mac >> 32) & 0xFFFF));
  apName = String("BLUE-MIRROR-") + suffix;
  boardId = String(suffix);

  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.softAP(apName.c_str(), AP_PASS, 6);
  nowBegin();  // demo clock between boards, no setup needed
  if (staSsid.length()) WiFi.begin(staSsid.c_str(), staPass.c_str());

  server.begin();
  udp.begin(WALL_PORT);
  led(0, 0, 0);
  drawIdle(true);
  sdHoldUntil = millis() + 6000;  // board ID stays up for a moment before the card starts
  Serial.print(idLine());
  Serial.print("\n");
}

void loop() {
  serialPoll();
  serviceClient();
  udpPoll();
  linkPoll();
  uint32_t now = millis();
  bool phoneBusy = streaming || usbActive || rainbowActive || (lastPhoneMs != 0 && now - lastPhoneMs < 10000);
  sdRun(phoneBusy);
  if (now - lastBeacon > 1000) {
    lastBeacon = now;
    sendBeacon();
  }
  // BOOT button shows the info screen on demand
  if (digitalRead(PIN_BOOT) == LOW) {
    if (bootDownMs == 0) bootDownMs = now;
  } else if (bootDownMs != 0) {
    uint32_t held = now - bootDownMs;
    if (held > 1000) {
      flipLand = !flipLand;
      prefs.putBool("flip", flipLand);
      if (curRot != 0) setRot(flipLand ? 3 : 1);
    } else if (held > 40) {
      framesShown = false;
      lastPhoneMs = 0;
      sdHoldUntil = now + 15000;  // info screen for a while, then the card again
      sdActive = false;
      drawIdle(true);
    }
    bootDownMs = 0;
  }
  if (!streaming && !usbActive && !rainbowActive && !framesShown && !sdActive && now - lastIdleDraw > 1000) {
    lastIdleDraw = now;
    drawIdle(false);
  }
  if (!streaming && !usbActive && !rainbowActive) delay(2);
}
