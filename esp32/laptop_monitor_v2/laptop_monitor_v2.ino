// Laptop Monitor v2 - ESP32 + SSD1306 OLED
//  - Laptop CPU/GPU temp + fan (from laptop_monitor.py, over USB or Wi-Fi)
//  - Room temperature + humidity (DHT22)
//  - Rotary encoder: turn = change page, press = fan mode (AUTO / ON / OFF)
//  - Cooling fan output with automatic on/off by CPU temperature
//
// Libraries (Library Manager): Adafruit SSD1306, Adafruit GFX,
//                              DHT sensor library (Adafruit), Adafruit Unified Sensor
//
// WIRING (ESP32 pin -> part)
//   3V3 -> breadboard + rail      GND -> breadboard - rail
//   OLED:    VCC + rail, GND - rail, SCL P22, SDA P21
//   DHT22:   + to + rail, - to - rail, OUT/DATA -> P4
//   Encoder: + to + rail, GND to - rail, CLK -> P32, DT -> P33, SW -> P25
//   Fan:     P26 -> transistor / MOSFET / relay module (never power a fan from the pin itself)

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
#define FAN_ON_C   80     // AUTO mode: fan turns on at/above this CPU temp
#define FAN_OFF_C  70     // ...and off again at/below this
#define TIMEOUT_MS 5000
#define PAGES      3

Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);
DHT dht(DHT_PIN, DHT_TYPE);
WiFiUDP udp;

// Laptop data
float cpuTemp = NAN, gpuTemp = NAN;
long  fanRpm = -1;
unsigned long lastData = 0;
char  lastSource = 'U';   // 'U' = USB, 'W' = Wi-Fi
String serialLine;

// Room data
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
int  fanMode = 0;          // 0 = AUTO, 1 = ON, 2 = OFF
bool fanOn = false;
const char* FAN_MODES[] = {"AUTO", "ON", "OFF"};

// ---------------------------------------------------------------
void IRAM_ATTR onEncoder() {
  unsigned long now = millis();
  if (now - lastEncMs < 60) return;          // debounce
  lastEncMs = now;
  encSteps += digitalRead(ENC_DT) ? 1 : -1;
}

bool laptopOnline() {
  return lastData != 0 && millis() - lastData <= TIMEOUT_MS;
}

float parseFloatOrNan(const String& v) {
  if (v.length() == 0 || v == "-") return NAN;
  return v.toFloat();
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
      String key = part.substring(0, eq);
      String val = part.substring(eq + 1);
      val.trim();
      if (key == "C")      { cpuTemp = parseFloatOrNan(val); any = true; }
      else if (key == "G") { gpuTemp = parseFloatOrNan(val); any = true; }
      else if (key == "F") { fanRpm = (val == "-") ? -1 : val.toInt(); any = true; }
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
    } else if (serialLine.length() < 64) {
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
    char buf[80];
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
    if (b == LOW) {               // pressed
      fanMode = (fanMode + 1) % 3;
      page = 2;                   // jump to the fan page so you see the change
      needRedraw = true;
    }
  }
}

void readRoom() {
  if (millis() - lastDht < 2500) return;     // DHT22 needs ~2 s between reads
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

void updateFan() {
  bool want = fanOn;
  if (fanMode == 1) want = true;
  else if (fanMode == 2) want = false;
  else if (laptopOnline() && !isnan(cpuTemp)) {
    if (cpuTemp >= FAN_ON_C) want = true;
    else if (cpuTemp <= FAN_OFF_C) want = false;
  } else {
    want = false;                 // no data -> fan off in AUTO
  }
  fanOn = want;
  digitalWrite(FAN_PIN, (fanOn == FAN_ACTIVE_HIGH) ? HIGH : LOW);
}

// ---------------- Drawing ----------------
void printDegC() {
  display.write(248);
  display.print("C");
}

void drawPageDots() {
  for (int i = 0; i < PAGES; i++) {
    int x = 104 + i * 8;
    if (i == page) display.fillCircle(x, 3, 2, SSD1306_WHITE);
    else display.drawCircle(x, 3, 2, SSD1306_WHITE);
  }
}

void drawLaptopPage() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  if (!laptopOnline()) {
    display.print("LAPTOP");
    display.setCursor(0, 22);
    display.print("Waiting for PC...");
    display.setCursor(0, 36);
    display.print("Run laptop_monitor.py");
    display.setCursor(0, 52);
    display.print("(USB or WiFi)");
    return;
  }

  display.print("CPU ");
  display.print(lastSource == 'W' ? "WiFi" : "USB");
  const char* status = "OK";
  if (!isnan(cpuTemp)) {
    if (cpuTemp >= HOT_LIMIT) status = "HOT!";
    else if (cpuTemp >= WARM_LIMIT) status = "WARM";
  }
  display.setCursor(70, 0);
  display.print(status);

  display.setCursor(0, 12);
  display.setTextSize(3);
  if (isnan(cpuTemp)) display.print("--");
  else {
    display.print((int)round(cpuTemp));
    display.setTextSize(2);
    printDegC();
  }
  if (fanOn) {                      // little fan indicator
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

  display.setTextSize(2);
  display.setCursor(0, 46);
  display.print("Hum ");
  display.print((int)round(roomH));
  display.print("%");
}

void drawSystemPage() {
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
  if (page == 0) drawLaptopPage();
  else if (page == 1) drawRoomPage();
  else drawSystemPage();
  drawPageDots();
  display.display();
}

// ---------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(FAN_PIN, OUTPUT);
  digitalWrite(FAN_PIN, FAN_ACTIVE_HIGH ? LOW : HIGH);   // fan off at start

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
  updateFan();

  if (needRedraw) {
    needRedraw = false;
    drawScreen();
  }
  if (millis() - lastDraw >= 500) {
    lastDraw = millis();
    bool hot = laptopOnline() && !isnan(cpuTemp) && cpuTemp >= HOT_LIMIT;
    blinkState = hot ? !blinkState : false;     // flash on every page when hot
    display.invertDisplay(blinkState);
    drawScreen();
  }
}
