# Laptop Temp Monitor (ESP32 + OLED)

A small desk display that shows my laptop's CPU/GPU temperature and fan speed live,
plus the room temperature, on a 0.96" OLED driven by an ESP32. The laptop sends the
data over USB or Wi-Fi, and the ESP32 can switch on a cooling fan when the CPU runs hot.

## Photos

<img src="docs/IMG_8782.jpeg" width="32%"> <img src="docs/IMG_8783.jpeg" width="32%"> <img src="docs/IMG_8784.jpeg" width="32%">
<img src="docs/IMG_8785.jpeg" width="32%"> <img src="docs/IMG_8786.jpeg" width="32%">

Laptop page · 1-hour CPU graph · System stats · Room temperature · Fan + Wi-Fi

## Features
- Live CPU temperature with a heat bar and OK / WARM / HOT! status (screen flashes above 85 °C)
- GPU temperature and fan RPM (when the laptop reports them)
- Room temperature and humidity from a DHT22
- Rotary encoder: turn to switch pages, press to change fan mode (AUTO / ON / OFF)
- Data over USB serial or Wi-Fi (UDP)
- Auto cooling fan output: on at 80 °C, off at 70 °C
- 1-hour CPU temperature graph on the OLED
- System page: CPU load, RAM, battery, and the app using the most CPU
- Logs every 5 s to CSV; `heat_report.py` finds which apps heat the laptop
- Starts automatically with Windows (hidden)

## Hardware
- ESP32 dev board (38-pin, USB-C)
- 0.96" I2C OLED (SSD1306, 128x64)
- DHT22 temperature/humidity sensor
- KY-040 rotary encoder
- Breadboard + jumper wires
- For the fan: 5V relay module or logic-level MOSFET + 5V fan (not wired yet)

## Wiring

| Part | Pin | ESP32 |
|---|---|---|
| Power | + rail | 3V3 |
| | − rail | GND |
| OLED | VCC / GND | + / − rail |
| | SCL | GPIO 22 |
| | SDA | GPIO 21 |
| DHT22 | + / − | + / − rail |
| | DATA | GPIO 4 |
| Encoder | + / GND | + / − rail |
| | CLK | GPIO 32 |
| | DT | GPIO 33 |
| | SW | GPIO 25 |
| Fan driver | signal | GPIO 26 |

Never power a fan straight from a GPIO pin; use a relay module or MOSFET.

## How it works
1. [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor) reads the laptop's sensors and serves them at `http://localhost:8085/data.json`.
2. `pc/laptop_monitor.py` reads that every second and sends a line like `C=72;G=60;F=3200` to the ESP32 over USB serial and as a Wi-Fi UDP broadcast (port 4210).
3. The ESP32 parses it and draws the pages on the OLED.

## Setup

### ESP32
1. Arduino IDE → add ESP32 boards (Espressif).
2. Install libraries: **Adafruit SSD1306**, **Adafruit GFX**, **DHT sensor library** (Adafruit), **Adafruit Unified Sensor**.
3. Open `esp32/laptop_monitor_v3/laptop_monitor_v3.ino`, set `WIFI_SSID` / `WIFI_PASS`, board = ESP32 Dev Module, upload.

### Laptop (Windows)
1. Run LibreHardwareMonitor as Administrator → Options → Remote Web Server → Run.
2. `py -m pip install pyserial psutil`
3. Close Arduino IDE, then:
   ```
   py pc/laptop_monitor.py COM5          # USB + Wi-Fi
   py pc/laptop_monitor.py --no-usb      # Wi-Fi only
   py pc/laptop_monitor.py --ip 192.168.1.42   # send straight to the ESP32's IP
   ```

### Start with Windows
- LibreHardwareMonitor: Options → Run On Windows Startup (and Start Minimized).
- Double-click `pc/install_autostart.bat` once. Undo with `remove_autostart.bat`; stop it with `stop_monitor.bat`.

### Heat report
```
py pc/heat_report.py            # all logs
py pc/heat_report.py --days 1   # today only
py pc/heat_report.py --plot     # graph (py -m pip install matplotlib)
```

## Files
- `esp32/laptop_monitor_v3/` — current firmware (5 pages: laptop, graph, system, room, fan/Wi-Fi)
- `esp32/laptop_monitor_v2/` — v2 (DHT22, encoder, Wi-Fi, fan)
- `esp32/laptop_temp_display_v1/` — first version (USB only, single screen)
- `pc/laptop_monitor.py` — laptop-side sender + logger
- `pc/heat_report.py` — analyses the logs
- `pc/*.bat` — autostart install/remove, stop

## Notes
- Logs are kept in `pc/logs/` (ignored by git).
- Many laptops don't report fan speed to Windows; the screen then shows "not reported".
- Campus/hostel Wi-Fi often blocks device-to-device traffic. A phone hotspot works.
- Don't commit your real Wi-Fi password.
