#!/usr/bin/env python3
"""
JC-APEX WEATHER SELF-CHECK — run on race morning for BOTH venues.

Checks: provider reachability, per-model current conditions, model agreement,
radar status, active NWS alerts, nearest-station obs deltas, staleness.

Usage:  python weather_selfcheck.py
Exit code 0 = all venues fresh & >=2 models reporting; 1 = degraded.
"""
import sys
import time
from weather_engine import WeatherEngine, MODELS


def check_venue(e, venue):
    slug = venue["slug"]
    t0 = time.time()
    p = e.refresh_venue(venue)
    elapsed = time.time() - t0
    c = p.get("consensus") or {}
    models = p.get("models") or {}
    conf = p.get("confidence") or {}
    rain = p.get("rain_call") or {}
    obs = p.get("obs")
    radar = p.get("radar") or {}
    alerts = p.get("alerts") or []

    print(f"\n=== {venue['name']} ({slug}) ===")
    print(f"  fetch: {elapsed:.1f}s | age={p.get('age_seconds')}s "
          f"stale={p.get('stale')} offline={p.get('offline')}")
    print(f"  models reporting: {len(models)}/{len(MODELS)} -> {list(models)}")
    for m, s in models.items():
        print(f"    {m:16s} temp={s.get('temp_c')}C wind={s.get('wind_kmh')}km/h "
              f"rain60={s.get('rain_prob_60max')}%")
    print(f"  consensus: air={c.get('temp_c')}C feels={c.get('apparent_c')}C "
          f"track_est={c.get('track_temp_est_c')}C {c.get('track_temp_range_c')} "
          f"src={c.get('track_temp_source')}")
    print(f"  wind={c.get('wind_kmh')}km/h dir={c.get('wind_dir_deg')} "
          f"(FROM) gust={c.get('wind_gust_kmh')}km/h")
    print(f"  rain60={rain.get('next_60min')} votes={rain.get('votes')} "
          f"eta={rain.get('eta_min')}min conf={rain.get('confidence')}")
    print(f"  confidence: temp={conf.get('temp_c')} rain={conf.get('rain_prob_pct')} "
          f"wind={conf.get('wind_kmh')}")
    print(f"  lightning(proxy)={(p.get('lightning') or {}).get('level')} "
          f"score={(p.get('lightning') or {}).get('score')}")
    print(f"  radar: status={radar.get('status')} sites={radar.get('sites')} "
          f"frame={radar.get('frame_time')}")
    am = p.get("alerts_meta") or {}
    print(f"  alerts: status={am.get('status')} count={len(alerts)}"
          + (f" age={am.get('age_seconds')}s" if am.get('age_seconds') else "")
          + (f" -> {[a['event'] for a in alerts[:3]]}" if alerts else ""))
    print(f"  rain_prob_60_pct={c.get('rain_prob_60_pct')}% "
          f"(real probability, not the yes/no vote)")
    if obs:
        print(f"  obs[{obs.get('station')}]: temp={obs.get('temp_c')}C "
              f"dist={obs.get('dist_km')}km age={obs.get('obs_age_min')}min "
              f"delta={obs.get('delta_temp_c')}C wind={obs.get('wind_kmh')}km/h "
              f"dir_delta={obs.get('delta_wind_dir_deg')}deg "
              f"@ {obs.get('obs_time')}")
    else:
        print("  obs: none (no fresh NWS station obs <=30min)")
    mo = p.get("manual_override") or {}
    if mo.get("active"):
        print(f"  MANUAL OVERRIDE active: track={mo.get('track_state')} "
              f"expires_in={mo.get('expires_in_min')}min by={mo.get('by')}")
    print(f"  model_weights={p.get('model_weights')}")
    print(f"  forecast_valid_from={p.get('forecast_valid_from')} "
          f"fetched_at={p.get('fetched_at')}")

    # Degraded conditions: offline, <2 models, missing HRRR/NBM at US
    # venues, or alert feed unavailable.
    missing_key = [m for m in ("gfs_hrrr", "ncep_nbm_conus") if m not in models]
    ok = (not p.get("offline")) and len(models) >= 2 \
        and not missing_key and am.get("status") != "unavailable"
    if missing_key:
        print(f"  MISSING KEY MODELS: {missing_key}")
    print(f"  => {'OK' if ok else 'DEGRADED'}")
    return ok


def main():
    e = WeatherEngine()
    venues = e.venues()
    if not venues:
        print("No venues configured!")
        return 1
    results = [check_venue(e, v) for v in venues]
    print("\n" + ("ALL VENUES OK" if all(results) else "DEGRADED - check provider/network"))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
