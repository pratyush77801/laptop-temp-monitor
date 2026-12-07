"""
laptop_monitor.py (v3) - sends your laptop's stats to the ESP32 OLED display
over USB and/or Wi-Fi, and logs them so heat_report.py can find what heats your laptop.

Sends: CPU/GPU temperature, fan RPM, CPU load %, RAM %, battery %, charging,
       and the app using the most CPU right now.
Logs:  one line every 5 s to logs/YYYY-MM-DD.csv (next to this file).

Needs:
  1. LibreHardwareMonitor running as Administrator,
     Options -> Remote Web Server -> Run  (default port 8085)
  2. py -m pip install pyserial psutil
  3. Arduino IDE closed (it holds the COM port)

Run, from the folder this file is in:
  py laptop_monitor.py                 USB (auto-found) + Wi-Fi broadcast
  py laptop_monitor.py COM5            use COM5 for USB
  py laptop_monitor.py --no-usb        Wi-Fi only
  py laptop_monitor.py --ip 192.168.1.42   send Wi-Fi data straight to the ESP32's IP
  py laptop_monitor.py --no-log        don't write log files
"""

import argparse
import csv
import json
import os
import re
import socket
import time
import urllib.error
import urllib.request
from datetime import datetime

import psutil
import serial
from serial.tools import list_ports

LHM_URL = "http://localhost:8085/data.json"
BAUD = 115200
UDP_PORT = 4210
INTERVAL = 1.0        # seconds between updates to the ESP32
APP_EVERY = 5.0       # seconds between "top app" checks
LOG_EVERY = 5.0       # seconds between log lines
LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")

NUM = re.compile(r"[-+]?\d+(?:[.,]\d+)?")
GPU_WORDS = ("geforce", "radeon", "rtx", "gtx", "graphics", "gpu", "nvidia")
CPU_WORDS = ("ryzen", "intel core", "core i", "core ultra", "cpu", "processor")
ESP_WORDS = ("cp210", "ch340", "ch910", "silicon labs", "wch", "usb-serial", "usb serial", "usb jtag")
SKIP_APPS = {"system idle process", "idle", "system", "registry", "memory compression"}
LOG_FIELDS = ["time", "cpu_temp", "gpu_temp", "fan_rpm", "cpu_load", "ram", "battery", "plugged",
              "app1", "app1_pct", "app2", "app2_pct", "app3", "app3_pct"]


# ---------------- USB ----------------
def find_port():
    for p in list_ports.comports():
        desc = f"{p.description} {p.manufacturer or ''}".lower()
        if any(w in desc for w in ESP_WORDS):
            return p.device
    return None


def open_serial(port):
    try:
        ser = serial.Serial(port, BAUD, timeout=1, write_timeout=1)
        time.sleep(2)  # ESP32 restarts when the port opens
        return ser
    except (serial.SerialException, OSError):
        return None


# ---------------- Sensors (LibreHardwareMonitor) ----------------
def number(text):
    m = NUM.search(text or "")
    return float(m.group().replace(",", ".")) if m else None


def hardware_kind(node):
    text = (node.get("Text") or "").lower()
    img = (node.get("ImageURL") or "").lower()
    if "nvidia" in img or "ati" in img or any(w in text for w in GPU_WORDS):
        return "gpu"
    if "cpu" in img or any(w in text for w in CPU_WORDS):
        return "cpu"
    return None


def read_sensors():
    with urllib.request.urlopen(LHM_URL, timeout=2) as r:
        data = json.load(r)
    cpu, gpu, fans = [], [], []

    def walk(node, kind):
        if kind is None:
            kind = hardware_kind(node)
        children = node.get("Children") or []
        if not children:
            value = node.get("Value") or ""
            v = value.lower()
            n = number(value)
            if n is None:
                return
            if "rpm" in v:
                fans.append(n)
            elif "°c" in v or v.strip().endswith("c"):
                if kind == "cpu":
                    cpu.append(n)
                elif kind == "gpu":
                    gpu.append(n)
            return
        for child in children:
            walk(child, kind)

    walk(data, None)
    return (max(cpu) if cpu else None,
            max(gpu) if gpu else None,
            max(fans) if fans else None)


# ---------------- System (psutil) ----------------
class AppWatcher:
    """Finds the apps using the most CPU, summed over all their processes."""

    def __init__(self):
        self.procs = {}
        self.cores = psutil.cpu_count() or 1
        self.top = []
        self.last = 0.0
        self.sample()  # first call only primes the counters

    def sample(self):
        totals = {}
        seen = set()
        for p in psutil.process_iter(["name"]):
            if p.pid == 0:
                continue
            seen.add(p.pid)
            proc = self.procs.get(p.pid)
            if proc is None:
                self.procs[p.pid] = proc = p
            try:
                pct = proc.cpu_percent(None) / self.cores
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
            name = (p.info.get("name") or "").removesuffix(".exe")
            if not name or name.lower() in SKIP_APPS:
                continue
            totals[name] = totals.get(name, 0.0) + pct
        for pid in list(self.procs):
            if pid not in seen:
                del self.procs[pid]
        self.top = sorted(totals.items(), key=lambda kv: kv[1], reverse=True)[:3]
        self.last = time.time()

    def maybe_sample(self):
        if time.time() - self.last >= APP_EVERY:
            self.sample()
        return self.top


def read_system():
    load = psutil.cpu_percent(None)
    ram = psutil.virtual_memory().percent
    bat = psutil.sensors_battery()
    battery = bat.percent if bat else None
    plugged = (1 if bat.power_plugged else 0) if bat else None
    return load, ram, battery, plugged


def clean_name(name, length=12):
    name = re.sub(r"[^A-Za-z0-9 ._-]", "", name or "")
    return name[:length] if name else "-"


# ---------------- Logging ----------------
class Logger:
    def __init__(self, enabled):
        self.enabled = enabled
        self.last = 0.0
        if enabled:
            os.makedirs(LOG_DIR, exist_ok=True)

    def write(self, row):
        if not self.enabled or time.time() - self.last < LOG_EVERY:
            return
        self.last = time.time()
        path = os.path.join(LOG_DIR, datetime.now().strftime("%Y-%m-%d") + ".csv")
        new = not os.path.exists(path)
        try:
            with open(path, "a", newline="", encoding="utf-8") as f:
                w = csv.DictWriter(f, fieldnames=LOG_FIELDS)
                if new:
                    w.writeheader()
                w.writerow(row)
        except OSError:
            pass  # e.g. file open in Excel; skip this line


def fmt(x):
    return "-" if x is None else f"{x:.0f}"


# ---------------- Main ----------------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?", help="COM port of the ESP32, e.g. COM5")
    ap.add_argument("--ip", help="ESP32's IP address (instead of broadcast)")
    ap.add_argument("--no-usb", action="store_true", help="Wi-Fi only")
    ap.add_argument("--no-log", action="store_true", help="don't write log files")
    args = ap.parse_args()

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    target = (args.ip or "255.255.255.255", UDP_PORT)

    apps = AppWatcher()
    logger = Logger(not args.no_log)
    psutil.cpu_percent(None)  # prime

    ser = None
    last_usb_try = 0.0
    warned = False
    print(f"Sending over Wi-Fi to {target[0]}:{UDP_PORT}"
          + ("" if args.no_usb else " and USB when connected")
          + ("" if args.no_log else f". Logging to {LOG_DIR}") + ". Ctrl+C to stop.")

    while True:
        if not args.no_usb and ser is None and time.time() - last_usb_try > 5:
            last_usb_try = time.time()
            port = args.port or find_port()
            if port:
                ser = open_serial(port)
                if ser:
                    print(f"\nUSB connected on {port}")

        try:
            cpu, gpu, fan = read_sensors()
            warned = False
        except (urllib.error.URLError, OSError, ValueError):
            if not warned:
                print("\nCan't reach LibreHardwareMonitor at", LHM_URL)
                print("-> Open it as Administrator and enable Options > Remote Web Server > Run")
                warned = True
            time.sleep(2)
            continue

        load, ram, battery, plugged = read_system()
        top = apps.maybe_sample()
        top_name, top_pct = (top[0] if top else (None, None))

        msg = (f"C={fmt(cpu)};G={fmt(gpu)};F={fmt(fan)};U={fmt(load)};R={fmt(ram)};"
               f"B={fmt(battery)};P={fmt(plugged)};H={clean_name(top_name)};T={fmt(top_pct)}\n").encode()

        try:
            udp.sendto(msg, target)
        except OSError:
            pass
        if ser:
            try:
                ser.write(msg)
            except (serial.SerialException, OSError):
                print("\nUSB disconnected - Wi-Fi keeps going, will retry USB")
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None

        row = {"time": datetime.now().strftime("%Y-%m-%d %H:%M:%S"),
               "cpu_temp": fmt(cpu), "gpu_temp": fmt(gpu), "fan_rpm": fmt(fan),
               "cpu_load": fmt(load), "ram": fmt(ram), "battery": fmt(battery), "plugged": fmt(plugged)}
        for i in range(3):
            name, pct = top[i] if i < len(top) else ("", None)
            row[f"app{i + 1}"] = name
            row[f"app{i + 1}_pct"] = "" if pct is None else f"{pct:.1f}"
        logger.write(row)

        link = "USB+WiFi" if ser else "WiFi"
        print(f"CPU {fmt(cpu)}°C {fmt(load)}% | RAM {fmt(ram)}% | Top {clean_name(top_name)} | {link}    ",
              end="\r")
        time.sleep(INTERVAL)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nStopped.")
