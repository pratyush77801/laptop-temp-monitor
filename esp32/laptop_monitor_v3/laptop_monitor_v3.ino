// Laptop Monitor v3 - ESP32 + SSD1306 OLED
//  Pages (turn the knob):
//   1. Laptop   - CPU/GPU temp, fan, heat bar
//   2. Graph    - CPU temperature over the last hour
//   3. System   - CPU load, RAM, battery, hottest app right now
//   4. Room     - DHT22 temperature + humidity
//   5. Fan+WiFi - fan mode (press knob = AUTO/ON/OFF), Wi-Fi status + IP
//
// Data comes from laptop_monitor.py over USB serial or Wi-Fi (UDP port 4210), as lines like:
//   C=72;G=60;F=3200;U=37;R=62;B=85;P=1;H=chrome;T=22
//   C cpu temp, G gpu temp, F fan rpm, U cpu load %, R ram %, B battery %, P plugged in (1/0),
//   H top app name, T top app cpu %      ("-" = not available)
//
// Libraries: Adafruit SSD1306, Adafruit GFX, DHT sensor library (Adafruit), Adafruit Unified Sensor
//
// WIRING:  OLED SCL->22 SDA->21 | DHT22 DATA->4 | Encoder CLK->32 DT->33 SW->25 | Fan driver->26
//          everything else on the 3V3 (+) and GND (-) rails

#include <WiFi.h>
#include <WiFiUdp.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>

// ---------- Wi-Fi: put your Wi-Fi name and password here ----------
const char* WIFI_SSID = "YOUR_WIFI_NAME";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
#define UDP_PORT 4210

// ---------- Pins ----------
#define DHT_PIN   4
#define DHT_TYPE  DHT22
#define ENC_CLK   32
#define ENC_DT    33
#define ENC_SW    25
#define FAN_PIN   26
#define FAN_ACTIVE_HIGH true   // set false if your relay module turns on with LOW

// ---------- Settings ----------
#define SCREEN_W   128
#define SCREEN_H   64
#define OLED_ADDR  0x3C
#define WARM_LIMIT 75
#define HOT_LIMIT  85
#define FAN_ON_C   80
#define FAN_OFF_C  70
#define TIMEOUT_MS 5000
#define PAGES      5
#define FAN_PAGE   4
#define HIST_LEN   120          // graph points (one per HIST_MS)
#define HIST_MS    30000UL      // 30 s per point -> 120 points = 1 hour

Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);
DHT dht(DHT_PIN, DHT_TYPE);
WiFiUDP udp;

// Laptop data
float cpuTemp = NAN, gpuTemp = NAN;
long  fanRpm = -1;
int   cpuLoad = -1, ramUse = -1, battery = -1, plugged = -1, topPct = -1;
String topApp = "";
unsigned long lastData = 0;
char  lastSource = 'U';
String serialLine;

// Temperature history (ring buffer)
uint8_t hist[HIST_LEN];
int histCount = 0, histHead = 0;
unsigned long lastHist = 0;

// Room
float roomT = NAN, roomH = NAN;
int dhtFails = 0;
unsigned long lastDht = 0;

// Wi-Fi
bool wifiEnabled = false, udpStarted = false;

// UI
int  page = 0;
bool needRedraw = true, blinkState = false;
unsigned long lastDraw = 0;
volatile int encSteps = 0;
volatile unsigned long lastEncMs = 0;
int  lastBtn = HIGH;
unsigned long btnMs = 0;

// Fan
int  fanMode = 0;          // 0 AUTO, 1 ON, 2 OFF
bool fanOn = false;
const char* FAN_MODES[] = {"AUTO", "ON", "OFF"};

// ---------------------------------------------------------------
void IRAM_ATTR onEncoder() {
  unsigned long now = millis();
  if (now - lastEncMs < 60) return;
  lastEncMs = now;
  encSteps += digitalRead(ENC_DT) ? 1 : -1;
}

bool laptopOnline() {
  return lastData != 0 && millis() - lastData <= TIMEOUT_MS;
}

float toFloat(const String& v) {
  if (v.length() == 0 || v == "-") return NAN;
  return v.toFloat();
}
int toInt(const String& v) {
  if (v.length() == 0 || v == "-") return -1;
  return v.toInt();
}

void parseLine(const String& s, char source) {
  int start = 0;
  bool any = false;
  while (start < (int)s.length()) {
    int end = s.indexOf(';', start);
    if (end < 0) end = s.length();
    String part = s.substring(start, end);
    int eq = part.indexOf('=');
    if (eq > 0) {
      String k = part.substring(0, eq);
      String v = part.substring(eq + 1);
      v.trim();
      any = true;
      if (k == "C") cpuTemp = toFloat(v);
      else if (k == "G") gpuTemp = toFloat(v);
      else if (k == "F") fanRpm = toInt(v);
      else if (k == "U") cpuLoad = toInt(v);
      else if (k == "R") ramUse = toInt(v);
      else if (k == "B") battery = toInt(v);
      else if (k == "P") plugged = toInt(v);
      else if (k == "H") topApp = (v == "-") ? "" : v;
      else if (k == "T") topPct = toInt(v);
      else any = false;
    }
    start = end + 1;
  }
  if (any) { lastData = millis(); lastSource = source; }
}

// ---------------- Inputs ----------------
void readSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      serialLine.trim();
      if (serialLine.length()) parseLine(serialLine, 'U');
      serialLine = "";
    } else if (serialLine.length() < 160) {
      serialLine += c;
    }
  }
}

void handleWifi() {
  if (!wifiEnabled) return;
  if (WiFi.status() == WL_CONNECTED && !udpStarted) {
    udp.begin(UDP_PORT);
    udpStarted = true;
    Serial.print("WiFi connected, IP: ");
    Serial.println(WiFi.localIP());
  }
  if (!udpStarted) return;
  int n = udp.parsePacket();
  if (n > 0) {
    char buf[180];
    int len = udp.read(buf, sizeof(buf) - 1);
    if (len > 0) {
      buf[len] = 0;
      String s(buf);
      s.trim();
      parseLine(s, 'W');
    }
  }
}

void handleControls() {
  noInterrupts();
  int steps = encSteps;
  encSteps = 0;
  interrupts();
  if (steps != 0) {
    page = ((page + steps) % PAGES + PAGES) % PAGES;
    needRedraw = true;
  }
  int b = digitalRead(ENC_SW);
  if (b != lastBtn && millis() - btnMs > 50) {
    btnMs = millis();
    lastBtn = b;
    if (b == LOW) {
      fanMode = (fanMode + 1) % 3;
      page = FAN_PAGE;
      needRedraw = true;
    }
  }
}

void readRoom() {
  if (millis() - lastDht < 2500) return;
  lastDht = millis();
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) {
    if (++dhtFails >= 3) { roomT = NAN; roomH = NAN; }
  } else {
    dhtFails = 0;
    roomT = t;
    roomH = h;
  }
}

void recordHistory() {
  if (!laptopOnline() || isnan(cpuTemp)) return;
  if (histCount > 0 && millis() - lastHist < HIST_MS) return;
  lastHist = millis();
  hist[histHead] = (uint8_t)constrain((int)round(cpuTemp), 0, 255);
  histHead = (histHead + 1) % HIST_LEN;
  if (histCount < HIST_LEN) histCount++;
}

void updateFan() {
  bool want = fanOn;
  if (fanMode == 1) want = true;
  else if (fanMode == 2) want = false;
  else if (laptopOnline() && !isnan(cpuTemp)) {
    if (cpuTemp >= FAN_ON_C) want = true;
    else if (cpuTemp <= FAN_OFF_C) want = false;
  } else {
    want = false;
  }
  fanOn = want;
  digitalWrite(FAN_PIN, (fanOn == FAN_ACTIVE_HIGH) ? HIGH : LOW);
}

// ---------------- Drawing helpers ----------------
void printDegC() {
  display.write(248);
  display.print("C");
}

void drawPageDots() {
  for (int i = 0; i < PAGES; i++) {
    int x = 96 + i * 7;
    if (i == page) display.fillCircle(x, 3, 2, SSD1306_WHITE);
    else display.drawCircle(x, 3, 2, SSD1306_WHITE);
  }
}

void drawBar(int x, int y, int w, int h, int pct) {
  display.drawRect(x, y, w, h, SSD1306_WHITE);
  if (pct > 0) display.fillRect(x + 1, y + 1, (w - 2) * constrain(pct, 0, 100) / 100, h - 2, SSD1306_WHITE);
}

bool drawWaiting(const char* title) {
  if (laptopOnline()) return false;
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(title);
  display.setCursor(0, 22);
  display.print("Waiting for PC...");
  display.setCursor(0, 36);
  display.print("Run laptop_monitor.py");
  return true;
}

// ---------------- Pages ----------------
void drawLaptopPage() {
  if (drawWaiting("LAPTOP")) return;
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("CPU ");
  display.print(lastSource == 'W' ? "WiFi" : "USB");
  const char* status = "OK";
  if (!isnan(cpuTemp)) {
    if (cpuTemp >= HOT_LIMIT) status = "HOT!";
    else if (cpuTemp >= WARM_LIMIT) status = "WARM";
  }
  display.setCursor(62, 0);
  display.print(status);

  display.setCursor(0, 12);
  display.setTextSize(3);
  if (isnan(cpuTemp)) display.print("--");
  else {
    display.print((int)round(cpuTemp));
    display.setTextSize(2);
    printDegC();
  }
  if (fanOn) {
    display.setTextSize(1);
    display.setCursor(98, 20);
    display.print("FAN");
  }

  display.drawRect(0, 38, SCREEN_W, 6, SSD1306_WHITE);
  if (!isnan(cpuTemp)) {
    int w = map(constrain((int)cpuTemp, 30, 100), 30, 100, 0, SCREEN_W - 4);
    display.fillRect(2, 40, w, 2, SSD1306_WHITE);
  }

  display.setTextSize(1);
  display.setCursor(0, 47);
  display.print("GPU ");
  if (isnan(gpuTemp)) display.print("--");
  else { display.print((int)round(gpuTemp)); printDegC(); }

  display.setCursor(0, 56);
  display.print("FAN ");
  if (fanRpm < 0) display.print("not reported");
  else if (fanRpm == 0) display.print("STOPPED");
  else { display.print(fanRpm); display.print(" RPM"); }
}

void drawGraphPage() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("CPU 1h");
  if (histCount < 2) {
    display.setCursor(0, 24);
    display.print("Collecting data...");
    display.setCursor(0, 38);
    display.print("1 point every 30 s");
    return;
  }

  // oldest -> newest
  int lo = 255, hi = 0;
  for (int i = 0; i < histCount; i++) {
    int v = hist[(histHead - histCount + i + HIST_LEN) % HIST_LEN];
    lo = min(lo, v);
    hi = max(hi, v);
  }
  display.setCursor(40, 0);
  display.print(lo);
  display.print("-");
  display.print(hi);

  int gLo = lo - 2, gHi = hi + 2;
  if (gHi - gLo < 10) { int mid = (gHi + gLo) / 2; gLo = mid - 5; gHi = mid + 5; }
  const int top = 10, bottom = 63, left = 8;   // graph area
  int prevX = -1, prevY = -1;
  for (int i = 0; i < histCount; i++) {
    int v = hist[(histHead - histCount + i + HIST_LEN) % HIST_LEN];
    int x = left + i;                          // newest point at the right end when full
    if (histCount < HIST_LEN) x = left + (HIST_LEN - histCount) + i;
    int y = map(v, gLo, gHi, bottom, top);
    if (prevX >= 0) display.drawLine(prevX, prevY, x, y, SSD1306_WHITE);
    else display.drawPixel(x, y, SSD1306_WHITE);
    prevX = x; prevY = y;
  }
  // dotted line at the HOT limit, if it's on screen
  if (HOT_LIMIT > gLo && HOT_LIMIT < gHi) {
    int y = map(HOT_LIMIT, gLo, gHi, bottom, top);
    for (int x = left; x < SCREEN_W; x += 4) display.drawPixel(x, y, SSD1306_WHITE);
  }
  // left axis tick labels: just markers for top/bottom
  display.drawFastVLine(left - 2, top, bottom - top, SSD1306_WHITE);
}

void drawSystemPage() {
  if (drawWaiting("SYSTEM")) return;
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("SYSTEM");

  display.setCursor(0, 13);
  display.print("CPU ");
  if (cpuLoad < 0) display.print("--");
  else { display.print(cpuLoad); display.print("%"); }
  drawBar(62, 13, 66, 7, cpuLoad);

  display.setCursor(0, 25);
  display.print("RAM ");
  if (ramUse < 0) display.print("--");
  else { display.print(ramUse); display.print("%"); }
  drawBar(62, 25, 66, 7, ramUse);

  display.setCursor(0, 37);
  display.print("BAT ");
  if (battery < 0) display.print("none");
  else {
    display.print(battery);
    display.print("%");
    display.print(plugged == 1 ? " charging" : " on batt");
  }

  display.setCursor(0, 51);
  display.print("Top: ");
  if (topApp.length() == 0) display.print("--");
  else {
    display.print(topApp);
    if (topPct >= 0) { display.print(" "); display.print(topPct); display.print("%"); }
  }
}

void drawRoomPage() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("ROOM");
  display.setCursor(0, 14);
  display.setTextSize(3);
  if (isnan(roomT)) {
    display.print("--");
    display.setTextSize(1);
    display.setCursor(0, 46);
    display.print("Check DHT22 on P4");
    return;
  }
  display.print(roomT, 1);
  display.setTextSize(2);
  printDegC();
  display.setCursor(0, 46);
  display.print("Hum ");
  display.print((int)round(roomH));
  display.print("%");
}

void drawFanPage() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("FAN + WIFI");

  display.setCursor(0, 14);
  display.print("Fan: ");
  display.print(FAN_MODES[fanMode]);
  display.print(fanOn ? "  (ON)" : "  (OFF)");
  display.setCursor(0, 24);
  display.print("Auto: on>");
  display.print(FAN_ON_C);
  display.print(" off<");
  display.print(FAN_OFF_C);
  display.setCursor(0, 34);
  display.print("Press knob = mode");

  display.setCursor(0, 46);
  display.print("WiFi: ");
  if (!wifiEnabled) {
    display.print("not set");
    display.setCursor(0, 56);
    display.print("(edit name/password)");
  } else if (WiFi.status() == WL_CONNECTED) {
    display.print(WiFi.RSSI());
    display.print(" dBm");
    display.setCursor(0, 56);
    display.print(WiFi.localIP());
  } else {
    display.print("connecting...");
  }
}

void drawScreen() {
  display.clearDisplay();
  switch (page) {
    case 0: drawLaptopPage(); break;
    case 1: drawGraphPage(); break;
    case 2: drawSystemPage(); break;
    case 3: drawRoomPage(); break;
    default: drawFanPage(); break;
  }
  drawPageDots();
  display.display();
}

// ---------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(FAN_PIN, OUTPUT);
  digitalWrite(FAN_PIN, FAN_ACTIVE_HIGH ? LOW : HIGH);

  pinMode(ENC_CLK, INPUT_PULLUP);
  pinMode(ENC_DT, INPUT_PULLUP);
  pinMode(ENC_SW, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(ENC_CLK), onEncoder, FALLING);

  Wire.begin(21, 22);
  Wire.setClock(400000);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("OLED not found - check wiring/address");
    while (true) delay(1000);
  }
  display.cp437(true);
  display.setTextColor(SSD1306_WHITE);

  dht.begin();

  wifiEnabled = strcmp(WIFI_SSID, "YOUR_WIFI_NAME") != 0;
  if (wifiEnabled) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
  drawScreen();
}

void loop() {
  readSerial();
  handleWifi();
  handleControls();
  readRoom();
  recordHistory();
  updateFan();

  if (needRedraw) {
    needRedraw = false;
    drawScreen();
  }
  if (millis() - lastDraw >= 500) {
    lastDraw = millis();
    bool hot = laptopOnline() && !isnan(cpuTemp) && cpuTemp >= HOT_LIMIT;
    blinkState = hot ? !blinkState : false;
    display.invertDisplay(blinkState);
    drawScreen();
  }
}
