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
#include <esp_mac.h>

#define FW_NAME "2026-12-08-blue-phonemirror"
#define FW_VERSION "14"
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

// WiFi baked into the image by the Phone Mirror app right before it flashes.
// Layout: 8 byte tag, 8 byte stamp, 33 byte network name, 65 byte password.
__attribute__((used)) const volatile uint8_t BAKED_WIFI[128] = {
  0xB7, 0x50, 0x4D, 0x57, 0x49, 0x46, 0x49, 0x9E
};

String bakedField(int at, int maxLen) {
  String out;
  for (int i = 0; i < maxLen; i++) {
    char c = (char)BAKED_WIFI[at + i];
    if (c == 0) break;
    out += c;
  }
  return out;
}

void applyBakedWifi() {
  String ssid = bakedField(16, 32);
  if (ssid.length() == 0) return;
  char stamp[17];
  for (int i = 0; i < 8; i++) snprintf(stamp + i * 2, 3, "%02X", BAKED_WIFI[8 + i]);
  if (prefs.getString("baked", "") == String(stamp)) return;
  staSsid = ssid;
  staPass = bakedField(49, 64);
  prefs.putString("ssid", staSsid);
  prefs.putString("pass", staPass);
  prefs.putString("baked", String(stamp));
}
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
  if (h[1] == 'W' && h[2] == 'I' && h[3] == 'F') {
    // "ssid<TAB>password" from the flasher; kept even when the network is out of reach right now
    String line = Serial.readStringUntil('\n');
    int tab = line.indexOf('\t');
    if (tab > 0) {
      staSsid = line.substring(0, tab);
      staPass = line.substring(tab + 1);
      staPass.trim();
      prefs.putString("ssid", staSsid);
      prefs.putString("pass", staPass);
      WiFi.disconnect();
      WiFi.begin(staSsid.c_str(), staPass.c_str());
      framesShown = false;
      drawIdle(true);
    }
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
    // straight to the phone too when the phone is the hotspot
    udp.beginPacket(WiFi.gatewayIP(), BEACON_PORT);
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
      // the app sends this packet straight to this board's own address, so it is always for this board
      {
        cellCol = pkt[7]; cellRow = pkt[8]; wallCols = max(1, (int)pkt[9]); wallRows = max(1, (int)pkt[10]);
        wallWide = pkt[11] & 1; cellFlip = (pkt[11] >> 1) & 1; bezel = n > 12 ? pkt[12] : 0;
        savePosition(cellCol, cellRow);  // the app's wall spot is also the SD wall spot
      }
    } else if (n >= 7 && pkt[0] == 'B' && pkt[1] == 'T' && pkt[2] == 'K') {
      uint32_t t = pkt[3] | (pkt[4] << 8) | (pkt[5] << 16) | ((uint32_t)pkt[6] << 24);
      tickOffset = (int32_t)(t - millis());
      if (n >= 11) {  // the wall shape rides along with every tick, so a board needs only its own spot
        wallCols = max(1, (int)pkt[7]); wallRows = max(1, (int)pkt[8]);
        wallWide = pkt[9] & 1; bezel = pkt[10];
        if (cellCol >= wallCols) cellCol = wallCols - 1;
        if (cellRow >= wallRows) cellRow = wallRows - 1;
      }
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
  cellCol = col; cellRow = row;  // the saved spot is also this board's spot in Rainbow Run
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
         " gap=" + gridGap + " count=" + cfgCount + " wifi=" + (WiFi.status() == WL_CONNECTED ? "joined" : staSsid.length() ? "set" : "none") + " ver=" FW_VERSION;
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

#include "demo_scenes.h"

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
  applyBakedWifi();
  flipLand = prefs.getBool("flip", false);
  loadCfg();
  cellCol = cfgCol; cellRow = cfgRow;

  // last three bytes of this board's own WiFi MAC, different on every board
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char suffix[8];
  snprintf(suffix, sizeof(suffix), "%02X%02X%02X", mac[3], mac[4], mac[5]);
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
