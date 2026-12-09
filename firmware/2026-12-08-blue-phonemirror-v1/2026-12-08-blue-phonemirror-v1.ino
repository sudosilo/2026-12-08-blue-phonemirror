// 2026-12-08-blue-phonemirror v1
// Tiny phone screen mirror for the ESP32-C6 board with the 1.47 inch ST7789 display.
// The phone app streams JPEG frames over TCP; this firmware draws them.
// WiFi: the board always runs its own hotspot, and also joins a network
// if one is set through the web flasher (Improv serial).

#include <WiFi.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>

#define FW_NAME "2026-12-08-blue-phonemirror"
#define FW_VERSION "4"

#define PIN_MOSI 6
#define PIN_SCLK 7
#define PIN_CS 14
#define PIN_DC 15
#define PIN_RST 21
#define PIN_BL 22
#define PIN_LED 8
#define PIN_BOOT 9

#define SCREEN_W 172
#define SCREEN_H 320

#define FRAME_PORT 8686
#define BEACON_PORT 8687
#define AP_PASS "bluemirror"
#define MAX_JPEG (96 * 1024)

#define BLUE565 0x1C9F
#define WHITE565 0xFFFF
#define BLACK565 0x0000
#define GREY565 0x52AA

Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_DC, PIN_CS, PIN_SCLK, PIN_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_ST7789(bus, PIN_RST, 0, true, SCREEN_W, SCREEN_H, 34, 0, 34, 0);

JPEGDEC jpeg;
Preferences prefs;
WiFiServer server(FRAME_PORT);
WiFiClient client;
WiFiUDP udp;

uint8_t *jpgBuf = nullptr;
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

  gfx->fillRect(0, SCREEN_H - 6, SCREEN_W, 6, BLUE565);
}

int jpegDraw(JPEGDRAW *p) {
  gfx->draw16bitBeRGBBitmap(p->x, p->y, p->pPixels, p->iWidth, p->iHeight);
  return 1;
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
    String info[4] = { FW_NAME, FW_VERSION, "ESP32-C6", "Phone Mirror" };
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

void drawJpeg(uint32_t len) {
  framesShown = true;
  if (jpeg.openRAM(jpgBuf, len, jpegDraw)) {
    bool land = jpeg.getWidth() > jpeg.getHeight();
    setRot(land ? (flipLand ? 3 : 1) : 0);
    jpeg.setPixelType(RGB565_BIG_ENDIAN);
    jpeg.decode(0, 0, 0);
    jpeg.close();
  }
}

void handleUsbPacket() {
  uint8_t h[4];
  if (Serial.readBytes(h, 4) != 4) return;
  if (h[0] != 'B') return;
  if (h[1] == 'H' && h[2] == 'E' && h[3] == 'L') {
    Serial.print("PHONEMIRROR " FW_VERSION " ");
    Serial.print(SCREEN_W);
    Serial.print(" ");
    Serial.print(SCREEN_H);
    Serial.print(" ");
    Serial.print(WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("0"));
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
    drawJpeg(len);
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
  String apMsg = msg + ap.toString();
  udp.beginPacket(IPAddress(ap[0], ap[1], ap[2], 255), BEACON_PORT);
  udp.print(apMsg);
  udp.endPacket();
  if (WiFi.status() == WL_CONNECTED) {
    String staMsg = msg + WiFi.localIP().toString();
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
    uint32_t len = h[0] | (h[1] << 8) | (h[2] << 16) | ((uint32_t)h[3] << 24);
    if (len == 0 || len > MAX_JPEG) { endStream(); return; }
    if (!readExact(jpgBuf, len, 3000)) { endStream(); return; }
    drawJpeg(len);
    client.write((uint8_t)'K');
    lastFrameMs = millis();
  } else if (millis() - lastFrameMs > 8000) {
    endStream();
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.setRxBufferSize(16384);
  Serial.setTimeout(1500);
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, HIGH);
  gfx->begin(40000000);
  gfx->fillScreen(WHITE565);
  led(0, 0, 20);

  jpgBuf = (uint8_t *)malloc(MAX_JPEG);

  prefs.begin("phonemirror", false);
  staSsid = prefs.getString("ssid", "");
  staPass = prefs.getString("pass", "");
  flipLand = prefs.getBool("flip", false);

  uint64_t mac = ESP.getEfuseMac();
  char suffix[8];
  snprintf(suffix, sizeof(suffix), "%04X", (uint16_t)((mac >> 32) & 0xFFFF));
  apName = String("BLUE-MIRROR-") + suffix;

  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.softAP(apName.c_str(), AP_PASS, 6);
  if (staSsid.length()) WiFi.begin(staSsid.c_str(), staPass.c_str());

  server.begin();
  udp.begin(BEACON_PORT + 1);
  led(0, 0, 0);
  drawIdle(true);
}

void loop() {
  serialPoll();
  serviceClient();
  uint32_t now = millis();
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
      drawIdle(true);
    }
    bootDownMs = 0;
  }
  if (!streaming && !usbActive && !framesShown && now - lastIdleDraw > 1000) {
    lastIdleDraw = now;
    drawIdle(false);
  }
  if (!streaming && !usbActive) delay(2);
}
