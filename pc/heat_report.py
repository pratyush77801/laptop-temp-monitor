"""
heat_report.py - reads the logs written by laptop_monitor.py and tells you
what makes your laptop hot.

Run, from the folder this file is in:
  py heat_report.py              all logs
  py heat_report.py --days 1     only today
  py heat_report.py --hot 75     count "hot" as 75 C and up (default 80)
  py heat_report.py --plot       also show a graph (needs: py -m pip install matplotlib)
"""

import argparse
import csv
import glob
import os
from collections import defaultdict
from datetime import datetime, timedelta

LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
MIN_APP_PCT = 5.0   # an app only "counts" in a sample if it used at least this much CPU


def num(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return None


def load_rows(days):
    files = sorted(glob.glob(os.path.join(LOG_DIR, "*.csv")))
    if days:
        cutoff = (datetime.now() - timedelta(days=days - 1)).strftime("%Y-%m-%d")
        files = [f for f in files if os.path.basename(f)[:10] >= cutoff]
    rows = []
    for path in files:
        with open(path, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                t = num(r.get("cpu_temp"))
                if t is None:
                    continue
                try:
                    r["_time"] = datetime.strptime(r["time"], "%Y-%m-%d %H:%M:%S")
                except (KeyError, ValueError):
                    continue
                r["_temp"] = t
                r["_load"] = num(r.get("cpu_load"))
                r["_apps"] = []
                for i in (1, 2, 3):
                    name, pct = r.get(f"app{i}"), num(r.get(f"app{i}_pct"))
                    if (name and pct is not None and pct >= MIN_APP_PCT
                            and name not in (a for a, _ in r["_apps"])):
                        r["_apps"].append((name, pct))
                rows.append(r)
    return rows


def bar(frac, width=20):
    n = round(frac * width)
    return "#" * n + "." * (width - n)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--days", type=int, help="only the last N days (1 = today)")
    ap.add_argument("--hot", type=float, default=80, help="hot threshold in C (default 80)")
    ap.add_argument("--plot", action="store_true", help="show a temperature graph")
    args = ap.parse_args()

    rows = load_rows(args.days)
    if not rows:
        print(f"No log data found in {LOG_DIR}. Run laptop_monitor.py for a while first.")
        return

    temps = [r["_temp"] for r in rows]
    hot_rows = [r for r in rows if r["_temp"] >= args.hot]
    hottest = max(rows, key=lambda r: r["_temp"])
    span = rows[-1]["_time"] - rows[0]["_time"]

    print("=" * 60)
    print(" LAPTOP HEAT REPORT")
    print("=" * 60)
    print(f" Data:        {len(rows)} samples, {rows[0]['_time']:%d %b %H:%M} -> {rows[-1]['_time']:%d %b %H:%M}"
          f" ({span.total_seconds() / 3600:.1f} h)")
    print(f" Average CPU: {sum(temps) / len(temps):.1f} C")
    print(f" Hottest:     {hottest['_temp']:.0f} C at {hottest['_time']:%d %b %H:%M}"
          + (f" (top app: {hottest['app1']})" if hottest.get("app1") else ""))
    print(f" Time >= {args.hot:.0f}C: {100 * len(hot_rows) / len(rows):.1f}% of the time")
    if max(temps) >= 95:
        print(" ! It reached 95 C+ - your laptop was probably slowing itself down (throttling).")

    # --- Which apps are running when it's hot ---
    print("\n WHO HEATS YOUR LAPTOP")
    print(" (how often the app was busy when HOT vs. normally - big gap = likely culprit)")
    if not hot_rows:
        print(f"  Never reached {args.hot:.0f} C. Try --hot 70 to look at warmer moments.")
    else:
        hot_count, all_count = defaultdict(int), defaultdict(int)
        for r in rows:
            for name, _ in r["_apps"]:
                all_count[name] += 1
                if r["_temp"] >= args.hot:
                    hot_count[name] += 1
        if not hot_count:
            print("  No single app stood out - heat came from many small things or the GPU.")
        else:
            print(f"  {'app':<22} {'when hot':<27} {'normally':>8}")
        scored = [(n, c / len(hot_rows), all_count[n] / len(rows)) for n, c in hot_count.items()]
        scored.sort(key=lambda x: x[1] - x[2], reverse=True)
        for name, hot_frac, all_frac in scored[:8]:
            flag = "  <- culprit" if hot_frac - all_frac >= 0.25 else ""
            print(f"  {name[:22]:<22} {bar(hot_frac)} {100 * hot_frac:5.1f}% {100 * all_frac:7.1f}%{flag}")

    # --- Average temperature while each app is busy ---
    print("\n AVERAGE CPU TEMP WHILE EACH APP IS BUSY")
    app_temps = defaultdict(list)
    app_cpu = defaultdict(list)
    for r in rows:
        for name, pct in r["_apps"]:
            app_temps[name].append(r["_temp"])
            app_cpu[name].append(pct)
    ranked = [(n, sum(t) / len(t), sum(app_cpu[n]) / len(app_cpu[n]), len(t))
              for n, t in app_temps.items() if len(t) >= 6]   # at least ~30 s of data
    ranked.sort(key=lambda x: x[1], reverse=True)
    if not ranked:
        print("  Not enough data yet.")
    print(f"  {'app':<22} {'avg temp':>8} {'avg CPU':>8} {'time':>8}")
    for n, t, c, k in ranked[:10]:
        mins = k * 5 / 60
        print(f"  {n[:22]:<22} {t:7.1f}C {c:7.1f}% {mins:6.0f}m")

    # --- Time of day ---
    print("\n AVERAGE TEMP BY HOUR OF DAY")
    by_hour = defaultdict(list)
    for r in rows:
        by_hour[r["_time"].hour].append(r["_temp"])
    lo, hi = min(temps), max(temps)
    for h in sorted(by_hour):
        avg = sum(by_hour[h]) / len(by_hour[h])
        frac = (avg - lo) / (hi - lo) if hi > lo else 0
        print(f"  {h:02d}:00  {bar(frac)} {avg:5.1f} C")

    # --- Charging vs battery ---
    on_ac = [r["_temp"] for r in rows if r.get("plugged") == "1"]
    on_bat = [r["_temp"] for r in rows if r.get("plugged") == "0"]
    if on_ac and on_bat:
        print(f"\n Plugged in: {sum(on_ac) / len(on_ac):.1f} C avg   |   On battery: {sum(on_bat) / len(on_bat):.1f} C avg")

    print("=" * 60)

    if args.plot:
        try:
            import matplotlib.pyplot as plt
        except ImportError:
            print("For --plot, run:  py -m pip install matplotlib")
            return
        times = [r["_time"] for r in rows]
        fig, ax = plt.subplots(figsize=(11, 4))
        ax.plot(times, temps, linewidth=1, label="CPU temp (C)")
        loads = [r["_load"] for r in rows]
        if any(l is not None for l in loads):
            ax2 = ax.twinx()
            ax2.plot(times, [l if l is not None else float("nan") for l in loads],
                     linewidth=0.6, alpha=0.4, color="gray", label="CPU load (%)")
            ax2.set_ylabel("CPU load %")
            ax2.set_ylim(0, 100)
        ax.axhline(args.hot, linestyle="--", linewidth=0.8, color="red")
        ax.set_ylabel("CPU temp (C)")
        ax.set_title("Laptop CPU temperature")
        fig.autofmt_xdate()
        plt.tight_layout()
        plt.show()


if __name__ == "__main__":
    main()
