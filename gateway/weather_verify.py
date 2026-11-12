#!/usr/bin/env python3
"""
JC-APEX WEATHER VERIFICATION HARNESS
====================================
Logs forecast-vs-observed pairs so model accuracy is MEASURED, not assumed.

Usage (from gateway/):
    python weather_verify.py record [--csv weather_verify.csv] [--cycles 24]
    python weather_verify.py report [--csv weather_verify.csv]
    python weather_verify.py report --backtest   # 7-day window if history exists

`record` refreshes the engine each cycle and appends rows:
    ts_utc, venue, model|consensus, variable, forecast, observed, lead_min
`report` prints MAE and bias per venue/model/variable.

Observed = freshest station obs (trackside PWS if WEATHER_STATION set,
else nearest fresh NWS ASOS <=30 min). Stale/missing obs are skipped —
never compared against old data.
"""
import argparse
import csv
import os
import sys
import time
from collections import defaultdict
from datetime import datetime, timezone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from weather_engine import WeatherEngine  # noqa: E402

CSV_FIELDS = ["ts_utc", "venue", "source", "variable", "forecast",
              "observed", "lead_min"]
VARS = ["temp_c", "wind_kmh", "rh_pct", "pressure_hpa", "dewpoint_c"]


def _obs_value(obs, var):
    return (obs or {}).get(var)


def record(csv_path, cycles, interval=300):
    e = WeatherEngine()
    new = not os.path.exists(csv_path)
    f = open(csv_path, "a", newline="", encoding="utf-8")
    w = csv.DictWriter(f, fieldnames=CSV_FIELDS)
    if new:
        w.writeheader()
    venues = e.venues()
    for i in range(cycles):
        for v in venues:
            try:
                p = e.refresh_venue(v)
            except Exception as exc:
                print(f"[verify] {v['slug']} refresh failed: {exc}")
                continue
            obs = p.get("obs") or p.get("station_obs") or p.get("nws_obs")
            if not obs:
                continue
            models = p.get("models") or {}
            cons = p.get("consensus") or {}
            rows = [("consensus", cons)]
            rows += [(m, s) for m, s in models.items()]
            for source, snap in rows:
                for var in VARS:
                    fc = snap.get(var)
                    ob = _obs_value(obs, var)
                    if fc is None or ob is None:
                        continue
                    try:
                        lead = (time.time() - e._parse_ts(
                            p.get("fetched_at") or "") or time.time())
                    except Exception:
                        lead = 0
                    w.writerow({
                        "ts_utc": datetime.now(timezone.utc).isoformat(),
                        "venue": v["slug"], "source": source,
                        "variable": var, "forecast": fc,
                        "observed": ob, "lead_min": round(lead / 60, 1)})
            f.flush()
            print(f"[verify] {v['slug']} cycle {i+1}/{cycles} "
                  f"obs={obs.get('station')}")
        if i < cycles - 1:
            time.sleep(interval)
    f.close()
    print(f"[verify] wrote {csv_path}")


def report(csv_path, days=None):
    if not os.path.exists(csv_path):
        print(f"No data at {csv_path} — run `record` first.")
        return 1
    cutoff = None
    if days:
        from datetime import timedelta
        cutoff = datetime.now(timezone.utc) - timedelta(days=days)
    # stats[venue][source][variable] = [abs_errs..., signed_errs...]
    stats = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))
    n = 0
    with open(csv_path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if cutoff:
                try:
                    ts = datetime.fromisoformat(row["ts_utc"])
                    if ts < cutoff:
                        continue
                except ValueError:
                    continue
            try:
                fc, ob = float(row["forecast"]), float(row["observed"])
            except (TypeError, ValueError):
                continue
            key = (row["venue"], row["source"], row["variable"])
            stats[row["venue"]][row["source"]][row["variable"]].append(
                (fc - ob, abs(fc - ob)))
            n += 1
    if not n:
        print("No usable rows.")
        return 1
    print(f"=== MAE / BIAS per venue · source · variable "
          f"({n} pairs{'', 'last '+str(days)+'d' if days else ''}) ===")
    for venue in sorted(stats):
        print(f"\n{venue}")
        for source in sorted(stats[venue]):
            parts = []
            for var in VARS:
                errs = stats[venue][source].get(var)
                if not errs:
                    continue
                mae = sum(e[1] for e in errs) / len(errs)
                bias = sum(e[0] for e in errs) / len(errs)
                parts.append(f"{var}: MAE={mae:.2f} bias={bias:+.2f} (n={len(errs)})")
            if parts:
                print(f"  {source:16s} " + " | ".join(parts))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("--csv", default="weather_verify.csv")
    r.add_argument("--cycles", type=int, default=24)
    r.add_argument("--interval", type=int, default=300)
    p = sub.add_parser("report")
    p.add_argument("--csv", default="weather_verify.csv")
    p.add_argument("--backtest", action="store_true",
                   help="report on last 7 days")
    args = ap.parse_args()
    if args.cmd == "record":
        record(args.csv, args.cycles, args.interval)
        return 0
    return report(args.csv, days=7 if args.backtest else None)


if __name__ == "__main__":
    sys.exit(main())
