#!/usr/bin/env python3
"""
JC-APEX TRACKSIDE WEATHER STATION ADAPTER (Tier 2H)
===================================================
Optional primary "observed" source — a trackside personal weather station
(Tempest / Davis / Ambient / serial) beats any forecast model for the
variables it measures. DISABLED BY DEFAULT.

Enable in gateway/.env:
    WEATHER_STATION=mock        # built-in simulator (testing only)
    # WEATHER_STATION=tempest   # future: real Tempest UDP/local API
    # WEATHER_STATION=serial     # future: serial CSV stream

Contract: any adapter implements fetch() -> dict|None with keys
    temp_c, wind_kmh, wind_dir_deg, rh_pct, pressure_hpa, rain_rate_mm_h,
    obs_time (ISO), station (label), source ("station")
Return None when the station is unreachable — engine falls back to NWS.
"""
import os
import time
from datetime import datetime, timezone
from typing import Any, Dict, Optional

MAX_AGE_SECONDS = 300  # station data older than 5 min is rejected


class StationAdapter:
    """Interface. Subclass and implement fetch()."""
    name = "base"

    def fetch(self) -> Optional[Dict[str, Any]]:
        raise NotImplementedError


class MockStationAdapter(StationAdapter):
    """Deterministic simulator for testing the adapter path — NOT real
    weather. Enable only with WEATHER_STATION=mock."""
    name = "mock-station"

    def fetch(self) -> Optional[Dict[str, Any]]:
        # Slowly-varying plausible values so deltas/staleness logic is testable
        t = time.time()
        return {
            "station": "MOCK-PWS-01",
            "source": "station",
            "temp_c": round(18.0 + 4.0 * __import__("math").sin(t / 900), 1),
            "wind_kmh": round(12.0 + 6.0 * __import__("math").sin(t / 600), 1),
            "wind_dir_deg": round((240 + 30 * __import__("math").sin(t / 1200)) % 360, 1),
            "rh_pct": 55.0,
            "pressure_hpa": 1016.0,
            "rain_rate_mm_h": 0.0,
            "track_temp_c": None,   # IR thermometer would fill this if fitted
            "obs_time": datetime.now(timezone.utc).isoformat(),
        }


def get_station_adapter() -> Optional[StationAdapter]:
    """Factory. Returns None unless WEATHER_STATION is set."""
    kind = (os.getenv("WEATHER_STATION") or "").strip().lower()
    if kind == "mock":
        return MockStationAdapter()
    if kind in ("tempest", "davis", "ambient", "serial"):
        # Real adapters are venue-specific hardware integrations; they must
        # implement StationAdapter and be wired here explicitly. Until then
        # we report honestly rather than silently using the mock.
        return None
    return None


def fetch_station_obs() -> Optional[Dict[str, Any]]:
    """Fetch + age-check station obs. Returns None if disabled/stale."""
    ad = get_station_adapter()
    if ad is None:
        return None
    try:
        d = ad.fetch()
    except Exception:
        return None
    if not d:
        return None
    ts = d.get("obs_time")
    try:
        age = time.time() - datetime.fromisoformat(
            str(ts).replace("Z", "+00:00")).timestamp()
    except (TypeError, ValueError):
        age = None
    if age is None or age > MAX_AGE_SECONDS or age < -60:
        return None
    d["obs_age_seconds"] = round(age, 1)
    d["station_source"] = "station"
    return d
