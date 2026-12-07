// Laptop Temp Display - ESP32 + 0.96" I2C OLED (SSD1306, 128x64)
// Receives lines from the PC over USB serial like:  C=72;G=60;F=3200
//   C = CPU temp (deg C), G = GPU temp, F = fan RPM   ("-" means not available)
//
// Wiring: OLED VCC -> 3V3, GND -> GND, SDA -> GPIO21, SCL -> GPIO22
// Libraries (Arduino Library Manager): "Adafruit SSD1306" and "Adafruit GFX Library"

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define SCREEN_W   128
#define SCREEN_H   64
#define OLED_ADDR  0x3C   // try 0x3D if the screen stays blank
#define WARM_LIMIT 75     // deg C -> "WARM"
#define HOT_LIMIT  85     // deg C -> "HOT!" and the screen flashes
#define TIMEOUT_MS 5000   // no data for this long -> "Waiting for PC"

Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);

float cpuTemp = NAN;
float gpuTemp = NAN;
long  fanRpm  = -1;
unsigned long lastData = 0;
unsigned long lastDraw = 0;
bool blinkState = false;
String line;

float parseFloatOrNan(const String& v) {
  if (v.length() == 0 || v == "-") return NAN;
  return v.toFloat();
}

void parseLine(const String& s) {
  int start = 0;
  while (start < (int)s.length()) {
    int end = s.indexOf(';', start);
    if (end < 0) end = s.length();
    String part = s.substring(start, end);
    int eq = part.indexOf('=');
    if (eq > 0) {
      String key = part.substring(0, eq);
      String val = part.substring(eq + 1);
      val.trim();
      if (key == "C") cpuTemp = parseFloatOrNan(val);
      else if (key == "G") gpuTemp = parseFloatOrNan(val);
      else if (key == "F") fanRpm = (val == "-") ? -1 : val.toInt();
    }
    start = end + 1;
  }
  lastData = millis();
}

void printDegC() {
  display.write(248);  // degree symbol (cp437)
  display.print("C");
}

void showWaiting() {
  display.invertDisplay(false);
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("LAPTOP MONITOR");
  display.setCursor(0, 24);
  display.print("Waiting for PC...");
  display.setCursor(0, 40);
  display.print("Run laptop_monitor.py");
  display.display();
}

void drawStats() {
  display.clearDisplay();

  // Header + status
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("CPU");
  const char* status = "OK";
  if (!isnan(cpuTemp)) {
    if (cpuTemp >= HOT_LIMIT) status = "HOT!";
    else if (cpuTemp >= WARM_LIMIT) status = "WARM";
  }
  display.setCursor(SCREEN_W - 6 * strlen(status), 0);
  display.print(status);

  // Big CPU temperature
  display.setCursor(0, 12);
  if (isnan(cpuTemp)) {
    display.setTextSize(3);
    display.print("--");
  } else {
    display.setTextSize(3);
    display.print((int)round(cpuTemp));
    display.setTextSize(2);
    printDegC();
  }

  // Heat bar: 30C (empty) to 100C (full)
  display.drawRect(0, 38, SCREEN_W, 6, SSD1306_WHITE);
  if (!isnan(cpuTemp)) {
    int w = map(constrain((int)cpuTemp, 30, 100), 30, 100, 0, SCREEN_W - 4);
    display.fillRect(2, 40, w, 2, SSD1306_WHITE);
  }

  // GPU and fan lines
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

  display.display();

  // Flash the whole screen when it's too hot
  bool hot = !isnan(cpuTemp) && cpuTemp >= HOT_LIMIT;
  blinkState = hot ? !blinkState : false;
  display.invertDisplay(blinkState);
}

void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("OLED not found - check wiring/address");
    while (true) delay(1000);
  }
  display.cp437(true);
  display.setTextColor(SSD1306_WHITE);
  showWaiting();
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      line.trim();
      if (line.length()) parseLine(line);
      line = "";
    } else if (line.length() < 64) {
      line += c;
    }
  }

  if (millis() - lastDraw >= 500) {
    lastDraw = millis();
    if (lastData == 0 || millis() - lastData > TIMEOUT_MS) showWaiting();
    else drawStats();
  }
}
