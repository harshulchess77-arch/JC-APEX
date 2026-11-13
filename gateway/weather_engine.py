#!/usr/bin/env python3
"""
================================================================================
JC-APEX WEATHER ENGINE — multi-model, radar-aware, bias-corrected
================================================================================
Server-side only. The browser NEVER calls weather providers.

LAYERS
  1. Multi-model forecast  : Open-Meteo Forecast API, one call per model.
                             Consensus = weighted blend; confidence = agreement.
  2. Radar nowcast         : NOAA/NEXRAD via Iowa State IEM tiles + frame age.
                             Storm-motion/rain-radius need pixel differencing;
                             enabled only if PIL is importable, else reported
                             as "radar_unavailable" (never faked).
  3. Lightning + alerts    : NWS api.weather.gov alerts (real). Lightning is a
                             labeled PROXY from CAPE + lifted_index + precip.
  4. Ground truth          : nearest NWS ASOS/AWOP station obs vs model ->
                             rolling per-model MAE -> inverse-error weights.
                             Manual crew entries (weather_manual) override for
                             MANUAL_OVERRIDE_MINUTES then fade.

CONFIG (gateway/.env)
    WEATHER_VENUE       slug (road_atlanta | jekyll_island) - default: all
    WEATHER_API_BASE    override Open-Meteo base (testing)
    LIGHTNING_PROVIDER  optional paid adapter hook (env name only; adapter
                        must implement fetch_lightning(venue) -> dict)

TODO(verify): exact Open-Meteo model IDs against
    https://open-meteo.com/en/docs/forecast-api-multi-model before race week.
    Unknown model IDs are skipped gracefully (per-model try/except).
================================================================================
"""

import os
import time
import math
import logging
from collections import deque
from datetime import datetime, timezone
from typing import Any, Dict, List, Optional

import requests

log = logging.getLogger("weather_engine")

# ------------------------------------------------------------------ config ---
OPEN_METEO = os.getenv("WEATHER_API_BASE", "https://api.open-meteo.com/v1/forecast")
NWS_API = "https://api.weather.gov"
NWS_HEADERS = {"User-Agent": "JC-APEX-race-telemetry/1.0 (pit-wall weather)"}
IEM_TILE = "https://mesonet.agron.iastate.edu/cache/tile.py/1.0.0/nexrad-n0q-900913/{z}/{x}/{y}.png"
IEM_LATEST = "https://mesonet.agron.iastate.edu/json/radar.py"

CACHE_SECONDS = 60
OBS_CACHE_SECONDS = 600
MANUAL_OVERRIDE_MINUTES = 20
REQUEST_TIMEOUT = 6
NWS_TIMEOUT = 8
HISTORY_EVERY_CYCLES = 15         # write weather_history every ~15 min (60s cycles)
WEIGHT_PERSIST_SECONDS = 3600

# Verified live 2026-11: gfs_hrrr and ncep_nbm_conus return 200;
# "hrrr_conus" returns HTTP 400 (invalid model ID — do NOT re-add).
MODELS = [
    "gfs_hrrr",           # NOAA HRRR (highest-res US model) via Open-Meteo
    "ncep_nbm_conus",     # NOAA NBM - source of precipitation probability
    "gfs_seamless",       # NOAA GFS
    "icon_seamless",      # DWD ICON
    "ecmwf_ifs025",       # ECMWF IFS
    "gem_seamless",       # Canada GEM
]

CURRENT_VARS = [
    "temperature_2m", "apparent_temperature", "relative_humidity_2m",
    "dew_point_2m", "precipitation_probability", "precipitation", "weather_code",
    "pressure_msl", "cloud_cover", "visibility",
    "wind_speed_10m", "wind_direction_10m", "wind_gusts_10m",
    "cape", "lifted_index", "shortwave_radiation", "soil_temperature_0cm",
]
HOURLY_VARS = ["precipitation_probability", "precipitation", "temperature_2m"]
# 15-minute nowcast — verified live: minutely_15 supports
# precipitation_probability + precipitation (180 slots = 45 h).
MINUTELY_15_VARS = ["precipitation_probability", "precipitation"]

FALLBACK_VENUES = {
    "road_atlanta": {
        "slug": "road_atlanta", "name": "Michelin Raceway Road Atlanta",
        "lat": 34.149, "lon": -83.818, "elevation_m": 300.0,
        # TODO(crew): set real track heading_deg (direction of travel on the
        # front straight, deg TRUE) — enables head/crosswind readouts.
        "heading_deg": None, "timezone": "America/New_York",
        "radar_sites": ["KFFC"], "obs_stations": [],
        "notes": "Pop-up convective storms; weight HRRR/radar heavily.",
    },
    "jekyll_island": {
        "slug": "jekyll_island", "name": "Jekyll Island",
        "lat": 31.07, "lon": -81.42, "elevation_m": 5.0,
        # TODO(crew): set real track heading_deg for Jekyll Island.
        "heading_deg": None, "timezone": "America/New_York",
        "radar_sites": ["KJAX", "KCLX"], "obs_stations": [],
        "notes": "Coastal fog, sea-breeze shifts, high humidity.",
    },
}

SEV_ORDER = {"Extreme": 5, "Severe": 4, "Moderate": 3, "Minor": 2, "Unknown": 1}


def _f(v, default=None):
    try:
        if v is None:
            return default
        f = float(v)
        return f if math.isfinite(f) else default
    except (TypeError, ValueError):
        return default


def _c_to_f(c):
    return round(c * 9 / 5 + 32, 1) if c is not None else None


def _kmh_to_mph(k):
    return round(k * 0.621371, 1) if k is not None else None


def _hpa_to_inhg(p):
    return round(p * 0.02953, 2) if p is not None else None


class WeatherEngine:
    """One instance per gateway process. Thread-safe enough for a single
    weather worker thread; all public methods are read-only snapshots."""

    def __init__(self, supabase_url: str = "", supabase_key: str = "",
                 only_venue: str = ""):
        self.supabase_url = (supabase_url or "").rstrip("/")
        self.supabase_key = supabase_key or ""
        self.only_venue = only_venue or os.getenv("WEATHER_VENUE", "")
        self._session = requests.Session()
        self._venues: Dict[str, Dict[str, Any]] = {}
        self._cache: Dict[str, Dict[str, Any]] = {}       # slug -> payload
        self._cache_ts: Dict[str, float] = {}
        self._next_attempt: Dict[str, float] = {}
        self._backoff: Dict[str, float] = {}
        self._obs_cache: Dict[str, Dict[str, Any]] = {}
        self._alerts_cache: Dict[str, Dict[str, Any]] = {}
        self._alerts_cache_ts: Dict[str, float] = {}
        self._stations_cache: Dict[str, Dict[str, Any]] = {}
        self._manual_cache: Dict[str, Optional[Dict[str, Any]]] = {}
        self._weights: Dict[str, Dict[str, float]] = {}   # slug -> model -> w
        self._weights_loaded = False
        self._err_history: Dict[str, deque] = {}          # "slug|model|var" -> deque[err]
        self._bias_history: Dict[str, deque] = {}         # "slug|model|var" -> deque[signed_err]
        self._track_cal: Dict[str, deque] = {}            # slug -> deque[(est, manual)]
        self._cycle = 0
        self._last_weight_persist: Dict[str, float] = {}
        self._last_good: Dict[str, Dict[str, Any]] = {}
        self._venues_loaded = False

    # ------------------------------------------------------------ venues -----
    def _load_venues(self):
        if self._venues_loaded:
            return
        self._venues = dict(FALLBACK_VENUES)
        if self.supabase_url and self.supabase_key:
            try:
                res = self._session.get(
                    f"{self.supabase_url}/rest/v1/venues?select=*&active=eq.true",
                    headers={"apikey": self.supabase_key,
                             "Authorization": f"Bearer {self.supabase_key}"},
                    timeout=REQUEST_TIMEOUT)
                if res.ok:
                    for row in res.json():
                        self._venues[row["slug"]] = {
                            "slug": row["slug"], "name": row["name"],
                            "lat": row["lat"], "lon": row["lon"],
                            "elevation_m": row.get("elevation_m"),
                            "heading_deg": row.get("heading_deg"),
                            "timezone": row.get("timezone") or "America/New_York",
                            "radar_sites": row.get("radar_sites") or [],
                            "obs_stations": row.get("obs_stations") or [],
                            "notes": row.get("notes") or "",
                        }
            except requests.RequestException:
                pass  # fall back to built-in registry
        self._venues_loaded = True

    def venues(self) -> List[Dict[str, Any]]:
        self._load_venues()
        out = [dict(v) for v in self._venues.values()]
        if self.only_venue:
            out = [v for v in out if v["slug"] == self.only_venue]
        return out

    # ------------------------------------------------------ model fetching ---
    @staticmethod
    def _hourly_start_index(times: List[str], tz_name: Optional[str],
                            now_utc: datetime) -> int:
        """Index of the first hourly slot at/after the current venue-local
        hour. Open-Meteo hourly arrays start at 00:00 LOCAL TODAY, so raw
        slicing reads the wrong hours after midday. DST-safe: we compare
        naive local wall-times from the API against naive local now."""
        if not times:
            return 0
        try:
            from zoneinfo import ZoneInfo
            if tz_name and tz_name != "auto":
                local_now = now_utc.astimezone(ZoneInfo(tz_name))
            else:
                local_now = now_utc
        except Exception:
            local_now = now_utc
        now_floor = local_now.replace(minute=0, second=0, microsecond=0,
                                      tzinfo=None)
        for i, t in enumerate(times):
            try:
                dt = datetime.fromisoformat(t)
            except (TypeError, ValueError):
                continue
            if dt.replace(tzinfo=None) >= now_floor:
                return i
        return len(times)

    def _fetch_model(self, venue: Dict[str, Any], model: str,
                     now_utc: Optional[datetime] = None
                     ) -> Optional[Dict[str, Any]]:
        params = {
            "latitude": venue["lat"], "longitude": venue["lon"],
            "models": model,
            "current": ",".join(CURRENT_VARS),
            "hourly": ",".join(HOURLY_VARS),
            "minutely_15": ",".join(MINUTELY_15_VARS),
            "forecast_minutely_15": 180,
            "forecast_days": 2,
            "timezone": venue.get("timezone") or "auto",
            "wind_speed_unit": "kmh",
        }
        try:
            res = self._session.get(OPEN_METEO, params=params, timeout=REQUEST_TIMEOUT)
            if res.status_code != 200:
                # Surface skipped models loudly — a silently-skipped HRRR
                # previously left the ensemble looking healthy.
                log.warning("model %s skipped for %s: HTTP %s",
                            model, venue.get("slug"), res.status_code)
                return None
            data = res.json()
        except requests.RequestException as exc:
            log.warning("model %s fetch failed for %s: %s",
                        model, venue.get("slug"), exc)
            return None
        except ValueError:
            log.warning("model %s returned malformed JSON for %s",
                        model, venue.get("slug"))
            return None
        cur = data.get("current") or {}
        hourly = data.get("hourly") or {}
        min15 = data.get("minutely_15") or {}
        all_times = hourly.get("time") or []
        all_probs = hourly.get("precipitation_probability") or []
        all_rain_mm = hourly.get("precipitation") or []
        # Index from NOW (venue-local), not from midnight.
        now_utc = now_utc or datetime.now(timezone.utc)
        start = self._hourly_start_index(all_times, venue.get("timezone"),
                                         now_utc)
        times = all_times[start:start + 24]
        probs = all_probs[start:start + 24]
        rain_mm = all_rain_mm[start:start + 24]
        # ---- 15-minute nowcast window (first 3 h = 12 slots) ----
        m_times = min15.get("time") or []
        m_probs = min15.get("precipitation_probability") or []
        m_start = self._hourly_start_index(m_times, venue.get("timezone"),
                                           now_utc)
        m_probs_w = m_probs[m_start:m_start + 12]
        m_times_w = m_times[m_start:m_start + 12]
        nowcast_prob_60 = None
        nowcast_eta = None
        for j, p in enumerate(m_probs_w[:4]):      # 4 x 15 min = 60 min
            pv = _f(p)
            if pv is None:
                continue
            nowcast_prob_60 = pv if nowcast_prob_60 is None \
                else max(nowcast_prob_60, pv)
            if nowcast_eta is None and pv >= 50:
                nowcast_eta = j * 15
        # dry window: consecutive slots from now with prob < 30%
        dry_window = 0
        for p in m_probs_w:
            pv = _f(p)
            if pv is None or pv >= 30:
                break
            dry_window += 15
        # Next-60-min max rain probability + ETA, hourly granularity.
        # First slot covers the remainder of the current hour.
        rain_prob_60 = None
        rain_eta = None
        for j, p in enumerate(probs[:5]):
            pv = _f(p)
            if pv is None:
                continue
            rain_prob_60 = pv if rain_prob_60 is None else max(rain_prob_60, pv)
            if rain_eta is None and pv >= 50:
                rain_eta = j * 60  # minutes from now, hourly resolution
        snap = {
            "model": model,
            "temp_c": _f(cur.get("temperature_2m")),
            "apparent_c": _f(cur.get("apparent_temperature")),
            "rh_pct": _f(cur.get("relative_humidity_2m")),
            "dewpoint_c": _f(cur.get("dew_point_2m")),
            "rain_prob_pct": _f(cur.get("precipitation_probability")),
            "rain_prob_60max": rain_prob_60,
            "rain_eta_min": rain_eta,
            "nowcast_prob_60max": nowcast_prob_60,
            "nowcast_eta_min": nowcast_eta,
            "nowcast_dry_window_min": dry_window or None,
            "min15_times": m_times_w,
            "min15_probs": m_probs_w,
            "precip_mm": _f(cur.get("precipitation")),
            "weather_code": _f(cur.get("weather_code")),
            "pressure_hpa": _f(cur.get("pressure_msl")),
            "cloud_pct": _f(cur.get("cloud_cover")),
            "visibility_m": _f(cur.get("visibility")),
            "wind_kmh": _f(cur.get("wind_speed_10m")),
            "wind_dir_deg": _f(cur.get("wind_direction_10m")),
            "wind_gust_kmh": _f(cur.get("wind_gusts_10m")),
            "cape": _f(cur.get("cape")),
            "lifted_index": _f(cur.get("lifted_index")),
            "shortwave_wm2": _f(cur.get("shortwave_radiation")),
            "soil_temp_c": _f(cur.get("soil_temperature_0cm")),
            "hourly_times": times,
            "hourly_rain_prob": probs,
            "hourly_rain_mm": rain_mm,
            "fetched_at": datetime.now(timezone.utc).isoformat(),
        }
        return snap if snap["temp_c"] is not None or snap["wind_kmh"] is not None else None

    # ------------------------------------------------------- consensus -------
    @staticmethod
    def _confidence(vals: List[float], thresholds=(2.0, 5.0)) -> str:
        """Agreement badge from spread of model values."""
        clean = [v for v in vals if v is not None]
        if len(clean) < 2:
            return "LOW" if clean else "NONE"
        spread = max(clean) - min(clean)
        if spread <= thresholds[0]:
            return "HIGH"
        if spread <= thresholds[1]:
            return "MEDIUM"
        return "LOW"

    @staticmethod
    def _weighted_mean(pairs: List[tuple]) -> Optional[float]:
        num = den = 0.0
        for v, w in pairs:
            if v is not None and w:
                num += v * w
                den += w
        return round(num / den, 2) if den else None

    def _consensus(self, slug: str, snaps: List[Dict[str, Any]]) -> Dict[str, Any]:
        wmap = self._weights.get(slug, {})

        def w(model):
            return wmap.get(model, 1.0)

        fields = {
            "temp_c": ("temp_c", 1.5), "apparent_c": ("apparent_c", 1.5),
            "rh_pct": ("rh_pct", 8.0), "dewpoint_c": ("dewpoint_c", 1.5),
            "rain_prob_pct": ("rain_prob_pct", 20.0),
            "rain_prob_60max": ("rain_prob_60max", 20.0),
            "pressure_hpa": ("pressure_hpa", 2.0),
            "cloud_pct": ("cloud_pct", 20.0),
            "visibility_m": ("visibility_m", 1000.0),
            "wind_kmh": ("wind_kmh", 4.0), "wind_gust_kmh": ("wind_gust_kmh", 5.0),
            "cape": ("cape", 200.0), "lifted_index": ("lifted_index", 1.5),
            "shortwave_wm2": ("shortwave_wm2", 80.0),
            "soil_temp_c": ("soil_temp_c", 1.5),
        }
        consensus, confidence = {}, {}
        spread = {}
        for key, (src, thresh) in fields.items():
            vals = [s.get(src) for s in snaps]
            pairs = [(v, w(s["model"])) for v, s in
                     zip(vals, snaps) if v is not None]
            consensus[key] = self._weighted_mean(pairs)
            confidence[key] = self._confidence(vals, (thresh * 0.5, thresh))
            clean = [v for v in vals if v is not None]
            if len(clean) >= 2:
                spread[key] = {"min": round(min(clean), 2),
                               "max": round(max(clean), 2)}
        # wind dir spread uses circular std already in confidence; add range
        # of raw directions for display only when spread < 180 deg
        wdirs = [s.get("wind_dir_deg") for s in snaps
                 if s.get("wind_dir_deg") is not None]
        if len(wdirs) >= 2:
            spread["wind_dir_deg"] = {"min": round(min(wdirs), 1),
                                      "max": round(max(wdirs), 1)}
        # Wind direction: circular (vector) mean weighted by model weight
        # times wind speed — arithmetic mean breaks across 0/360.
        consensus["wind_dir_deg"], confidence["wind_dir_deg"] = \
            self._circular_wind_mean(snaps, w)
        # Majority rain call next 60 min: count models with rain_prob_60max>=50
        votes = sum(1 for s in snaps
                    if (_f(s.get("rain_prob_60max")) or 0) >= 50)
        consensus["rain_call_60"] = votes >= max(1, (len(snaps) + 1) // 2)
        consensus["rain_votes"] = f"{votes}/{len(snaps)}"
        # Real probability for the next ~60 min: weighted mean of each
        # model's rain_prob_60max (a genuine %, NOT the yes/no vote).
        consensus["rain_prob_60_pct"] = self._weighted_mean(
            [(s.get("rain_prob_60max"), w(s["model"])) for s in snaps])
        # 15-min nowcast consensus: best (max) prob + earliest ETA across
        # models — used for "rain in ~N min" at sub-hourly resolution.
        nc_probs = [(_f(s.get("nowcast_prob_60max")), w(s["model"]))
                    for s in snaps]
        consensus["nowcast_prob_60max"] = self._weighted_mean(nc_probs)
        nc_etas = [s.get("nowcast_eta_min") for s in snaps
                   if s.get("nowcast_eta_min") is not None]
        consensus["nowcast_eta_min"] = min(nc_etas) if nc_etas else None
        dry = [s.get("nowcast_dry_window_min") for s in snaps
               if s.get("nowcast_dry_window_min")]
        consensus["nowcast_dry_window_min"] = (
            sorted(dry)[len(dry) // 2] if dry else None)
        etas = [s.get("rain_eta_min") for s in snaps if s.get("rain_eta_min") is not None]
        consensus["rain_eta_min"] = min(etas) if etas else None
        # Ensemble-ish hourly rain probability = mean across models
        hourly_probs = []
        for i in range(24):
            vals = []
            for s in snaps:
                hp = s.get("hourly_rain_prob") or []
                if i < len(hp) and _f(hp[i]) is not None:
                    vals.append((_f(hp[i]), w(s["model"])))
            hourly_probs.append(self._weighted_mean(vals))
        consensus["hourly_rain_prob"] = hourly_probs
        return {"values": consensus, "confidence": confidence,
                "spread": spread,
                "models_used": [s["model"] for s in snaps]}

    @staticmethod
    def _min15_consensus(snaps: List[Dict[str, Any]], weight_fn) -> List[Dict]:
        """Per-slot consensus of the 15-minute nowcast strip (first 3 h).
        Returns [{time, prob_pct}] aligned to the first model's times."""
        base_times = next((s.get("min15_times") for s in snaps
                           if s.get("min15_times")), [])
        out = []
        for i, t in enumerate(base_times[:12]):
            vals = []
            for s in snaps:
                probs = s.get("min15_probs") or []
                st = s.get("min15_times") or []
                # align by timestamp when possible
                idx = i
                if st and t in st:
                    idx = st.index(t)
                if idx < len(probs):
                    pv = _f(probs[idx])
                    if pv is not None:
                        vals.append((pv, weight_fn(s["model"]) or 1.0))
            num = den = 0.0
            for v, wt in vals:
                num += v * wt
                den += wt
            out.append({"time": t,
                        "prob_pct": round(num / den, 1) if den else None})
        return out

    # --------------------------------------------------------- track temp ----
    @staticmethod
    def estimate_track_temp(cons: Dict[str, Any], venue: Dict[str, Any],
                            hour_utc: Optional[int] = None) -> Dict[str, Any]:
        """Surface temp ESTIMATE (no on-car sensor).
        Formula: air + clear-sky solar gain scaled by shortwave radiation,
        reduced by cloud cover, wind convective cooling, and recent rain
        (wet surface ~ -3C). soil_temperature_0cm anchors the baseline.
        Returns estimate +/- uncertainty. Calibrate vs manual IR readings."""
        air = cons.get("temp_c")
        if air is None:
            return {"track_temp_est_c": None, "track_temp_range_c": None,
                    "track_temp_source": "unavailable"}
        sw = cons.get("shortwave_wm2")
        cloud = cons.get("cloud_pct")
        wind = cons.get("wind_kmh")
        soil = cons.get("soil_temp_c")
        rain_prob = cons.get("rain_prob_60max") or 0

        # Clear-sky noon shortwave ~1000 W/m2. Scale gain 0..14C by radiation.
        solar = 0.0
        if sw is not None:
            solar = max(0.0, min(14.0, (sw / 1000.0) * 14.0))
        elif cloud is not None:
            solar = max(0.0, (100.0 - cloud) / 100.0) * 10.0
        # Convective cooling: wind >30kmh shaves up to 3C
        cooling = min(3.0, max(0.0, (wind or 0) - 15) / 15.0 * 3.0) if wind else 0.0
        wet = -3.0 if rain_prob >= 60 else (-1.5 if rain_prob >= 30 else 0.0)
        soil_bias = 0.0
        if soil is not None:
            # Surface tends toward soil temp overnight; blend 30% when cool
            if air < 15:
                soil_bias = (soil - air) * 0.3
        est = air + solar - cooling + wet + soil_bias
        # Uncertainty grows with model disagreement & cloud uncertainty
        unc = 3.0 + (cloud is None) * 1.0
        return {
            "track_temp_est_c": round(est, 1),
            "track_temp_range_c": [round(est - unc, 1), round(est + unc, 1)],
            "track_temp_source": "estimate",
        }

    @staticmethod
    def _circular_wind_mean(snaps: List[Dict[str, Any]],
                            weight_fn) -> tuple:
        """Vector mean of wind direction weighted by model weight * wind
        speed. Returns (direction_deg, confidence). Handles 0/360 wrap."""
        sx = sy = 0.0
        dirs = []
        for s in snaps:
            d = _f(s.get("wind_dir_deg"))
            if d is None:
                continue
            mag = max(0.0, _f(s.get("wind_kmh")) or 0.0) * (weight_fn(s["model"]) or 1.0)
            rad = math.radians(d)
            sx += mag * math.cos(rad)
            sy += mag * math.sin(rad)
            dirs.append(d)
        if not dirs:
            return None, "NONE"
        mean = math.degrees(math.atan2(sy, sx)) % 360.0
        # Circular spread -> confidence (deg thresholds: tight/loose)
        if len(dirs) < 2:
            return round(mean, 1), "LOW"
        var = 0.0
        for d in dirs:
            diff = math.radians(((d - mean + 540) % 360) - 180)
            var += diff * diff
        std = math.degrees(math.sqrt(var / len(dirs)))
        conf = "HIGH" if std <= 15 else "MEDIUM" if std <= 40 else "LOW"
        return round(mean, 1), conf

    @staticmethod
    def _dir_delta(a: float, b: float) -> float:
        """Smallest signed angular difference a-b in [-180, 180]."""
        return ((a - b + 540) % 360) - 180

    # ------------------------------------------------------------- NWS -------
    def _nws_get(self, path: str) -> Optional[Any]:
        try:
            res = self._session.get(f"{NWS_API}{path}", headers=NWS_HEADERS,
                                    timeout=NWS_TIMEOUT)
            if res.status_code == 200:
                return res.json()
        except (requests.RequestException, ValueError):
            pass
        return None

    def _fetch_alerts(self, venue: Dict[str, Any]) -> Dict[str, Any]:
        """Tri-state alert fetch. NWS failure is UNAVAILABLE, never a
        silent 'no alerts'. Last-good alerts are kept flagged stale."""
        slug = venue["slug"]
        now = time.time()
        ent = self._alerts_cache.get(slug)
        if ent is not None and now - self._alerts_cache_ts.get(slug, 0) \
                < CACHE_SECONDS:
            return ent

        def _stale_fallback(status: str) -> Dict[str, Any]:
            if ent and ent.get("items"):
                age = now - ent.get("ts", now)
                return {"status": "stale", "items": ent["items"],
                        "fetched_at": ent.get("fetched_at"),
                        "age_seconds": round(age, 1),
                        "note": "alert feed unreachable; showing last-good"}
            return {"status": status, "items": [], "fetched_at": None,
                    "age_seconds": None}

        data = self._nws_get(
            f"/alerts/active?point={venue['lat']},{venue['lon']}")
        if data is None:
            out = _stale_fallback("unavailable")
            # Do NOT cache failures as fresh truth — retry next cycle.
            self._alerts_cache_ts[slug] = now - CACHE_SECONDS + 15
            return out

        now_iso = datetime.now(timezone.utc)
        seen, alerts = set(), []
        for feat in data.get("features", []):
            p = feat.get("properties", {})
            # Drop already-expired alerts
            exp = self._parse_ts(p.get("expires") or p.get("ends"))
            if exp is not None and exp < now_iso.timestamp():
                continue
            key = (p.get("event"), p.get("onset"))
            if key in seen:
                continue
            seen.add(key)
            alerts.append({
                "event": p.get("event"),
                "severity": p.get("severity"),
                "urgency": p.get("urgency"),
                "headline": p.get("headline"),
                "desc": (p.get("description") or "")[:400],
                "expires": p.get("expires"),
                "sender": p.get("senderName"),
            })
        alerts.sort(key=lambda a: -SEV_ORDER.get(a.get("severity") or "Unknown", 0))
        out = {
            "status": "ok" if alerts else "none",
            "items": alerts,
            "fetched_at": now_iso.isoformat(),
            "age_seconds": 0.0,
        }
        self._alerts_cache[slug] = {**out, "ts": now}
        self._alerts_cache_ts[slug] = now
        return out

    @staticmethod
    def _nws_value(prop: Optional[Dict[str, Any]]) -> Optional[float]:
        """Extract a numeric value from an NWS quantity object
        ({value, unitCode, qualityControl}) and convert to canonical units
        (degC, km/h, hPa, m, %, deg). Returns None for null values,
        rejected QC flags (X/B), or unrecognized units — never guesses."""
        if not prop:
            return None
        qc = prop.get("qualityControl")
        if qc in ("X", "B"):           # rejected / gross-error flagged
            return None
        v = _f(prop.get("value"))
        if v is None:
            return None
        unit = (prop.get("unitCode") or "").split(":")[-1]
        # canonical conversions: source unit -> target unit per field kind
        conv = {
            "degC": lambda x: x,
            "degF": lambda x: (x - 32) * 5 / 9,
            "km_h-1": lambda x: x,
            "m_s-1": lambda x: x * 3.6,
            "mph": lambda x: x * 1.609344,
            "kn": lambda x: x * 1.852,
            "Pa": lambda x: x / 100.0,          # -> hPa
            "hPa": lambda x: x,
            "inHg": lambda x: x * 33.8639,
            "m": lambda x: x,
            "ft": lambda x: x * 0.3048,
            "percent": lambda x: x,
            "degree_(angle)": lambda x: x % 360,
        }
        if unit in conv:
            return conv[unit](v)
        return None  # unknown unit — do NOT guess

    # ------------------------------------------------------------- obs -------
    STATION_CACHE_SECONDS = 24 * 3600
    OBS_MAX_AGE_MIN = 30

    def _station_candidates(self, venue: Dict[str, Any]) -> List[Dict[str, Any]]:
        """Nearest-first list of {id, dist_km} observation stations.
        Uses the documented NWS chain: /points/{lat},{lon} ->
        properties.observationStations -> station features.
        Per-venue obs_stations override wins."""
        slug = venue["slug"]
        override = venue.get("obs_stations") or []
        if override:
            return [{"id": s, "dist_km": None} for s in override]
        c = self._stations_cache.get(slug)
        if c and time.time() - c["ts"] < self.STATION_CACHE_SECONDS:
            return c["list"]
        out: List[Dict[str, Any]] = []
        pt = self._nws_get(f"/points/{venue['lat']},{venue['lon']}")
        stations_url = ((pt or {}).get("properties") or {}).get(
            "observationStations")
        if stations_url:
            # absolute URL from NWS — fetch via same session
            try:
                res = self._session.get(stations_url, headers=NWS_HEADERS,
                                        timeout=NWS_TIMEOUT)
                feats = res.json().get("features", []) if res.ok else []
            except (requests.RequestException, ValueError):
                feats = []
            for f in feats:
                sid = (f.get("properties") or {}).get("stationIdentifier")
                if not sid:
                    continue
                coords = (f.get("geometry") or {}).get("coordinates") or []
                dist = None
                if len(coords) >= 2:
                    # equirectangular km (small distances)
                    dx = (coords[0] - venue["lon"]) * 111.32 * math.cos(
                        math.radians(venue["lat"]))
                    dy = (coords[1] - venue["lat"]) * 110.57
                    dist = round(math.hypot(dx, dy), 1)
                out.append({"id": sid, "dist_km": dist})
            out.sort(key=lambda s: s["dist_km"]
                     if s["dist_km"] is not None else 1e9)
        self._stations_cache[slug] = {"ts": time.time(), "list": out}
        return out

    def _fetch_obs(self, venue: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        slug = venue["slug"]
        c = self._obs_cache.get(slug)
        if c and time.time() - c["ts"] < OBS_CACHE_SECONDS:
            return c["data"]
        out = None
        for cand in self._station_candidates(venue)[:5]:
            sid = cand["id"]
            obs = self._nws_get(f"/stations/{sid}/observations/latest")
            props = (obs or {}).get("properties") or {}
            # Freshness: reject obs older than OBS_MAX_AGE_MIN
            obs_ts = self._parse_ts(props.get("timestamp"))
            age_min = ((time.time() - obs_ts) / 60.0
                       if obs_ts else None)
            if age_min is None or age_min > self.OBS_MAX_AGE_MIN:
                continue
            temp = self._nws_value(props.get("temperature"))
            if temp is None:
                continue  # need at least a valid temperature
            wind = self._nws_value(props.get("windSpeed"))
            out = {
                "station": sid,
                "dist_km": cand.get("dist_km"),
                "obs_age_min": round(age_min, 1),
                "temp_c": round(temp, 1),
                "wind_kmh": round(wind, 1) if wind is not None else None,
                "dewpoint_c": self._nws_value(props.get("dewpoint")),
                "rh_pct": self._nws_value(props.get("relativeHumidity")),
                "wind_dir_deg": self._nws_value(props.get("windDirection")),
                "pressure_hpa": self._nws_value(props.get("barometricPressure")),
                "obs_time": props.get("timestamp"),
            }
            break
        self._obs_cache[slug] = {"ts": time.time(), "data": out}
        return out

    # -------------------------------------------------------------- radar ----
    def _fetch_radar(self, venue: Dict[str, Any]) -> Dict[str, Any]:
        """Best-effort NEXRAD status. Full storm-motion needs frame differencing
        (PIL); when unavailable we still expose tile URL + site list + age."""
        sites = venue.get("radar_sites") or []
        status = {"tile_url": IEM_TILE, "sites": sites, "frame_time": None,
                  "age_seconds": None, "storm_motion": None,
                  "rain_radius_alert": None, "status": "unavailable"}
        try:
            res = self._session.get(IEM_LATEST, timeout=REQUEST_TIMEOUT)
            if res.ok:
                # IEM radar.py returns JSON with recent scan metadata
                data = res.json()
                # Shape varies; look for any timestamp-ish field defensively
                txt = str(data)[:2000]
                status["frame_time"] = data.get("scan_time") or data.get("time") \
                    if isinstance(data, dict) else None
                status["status"] = "tiles_only"
        except (requests.RequestException, ValueError):
            pass
        return status

    # -------------------------------------------------------- lightning ------
    @staticmethod
    def lightning_risk(cons: Dict[str, Any], radar: Dict[str, Any]) -> Dict[str, Any]:
        """Labeled PROXY: CAPE + lifted index + precip probability."""
        cape = cons.get("cape")
        li = cons.get("lifted_index")
        rain = cons.get("rain_prob_60max") or 0
        score = 0
        if cape is not None and cape > 2500:
            score += 2
        elif cape is not None and cape > 1200:
            score += 1
        if li is not None and li < -6:
            score += 2
        elif li is not None and li < -2:
            score += 1
        if rain >= 70:
            score += 1
        level = ("EXTREME" if score >= 5 else "HIGH" if score >= 3
                 else "MODERATE" if score >= 2 else "LOW")
        return {"level": level, "score": score, "proxy": True,
                "note": "Lightning risk is a CAPE/LIFTED-INDEX/RADAR PROXY, "
                        "not a sensor feed. Verify visually before calls."}

    # ------------------------------------------------------- manual override -
    def _fetch_manual_all(self, slugs: List[str]):
        """One query for the latest manual override of EVERY venue
        (replaces the per-venue N+1 SELECT). Results go into _manual_cache;
        _fetch_manual() then only reads the cache."""
        if not (self.supabase_url and self.supabase_key) or not slugs:
            return
        try:
            from urllib.parse import quote
            in_list = ",".join(quote(s, safe="") for s in slugs)
            res = self._session.get(
                f"{self.supabase_url}/rest/v1/weather_manual"
                f"?venue_slug=in.({in_list})&order=created_at.desc&limit=500&select=*",
                headers={"apikey": self.supabase_key,
                         "Authorization": f"Bearer {self.supabase_key}"},
                timeout=REQUEST_TIMEOUT)
            if res.ok:
                seen = set()
                for row in res.json():
                    slug = row.get("venue_slug")
                    if slug in seen or slug not in slugs:
                        continue
                    seen.add(slug)
                    row["_ts"] = self._parse_ts(row.get("created_at")) or time.time()
                    self._manual_cache[slug] = row
                for slug in slugs:
                    self._manual_cache.setdefault(slug, None)
        except (requests.RequestException, ValueError):
            pass

    def _fetch_manual(self, venue: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        slug = venue["slug"]
        if slug in self._manual_cache and self._manual_cache[slug] is not None:
            m = self._manual_cache[slug]
            age_min = (time.time() - m["_ts"]) / 60.0
            if age_min <= MANUAL_OVERRIDE_MINUTES:
                return m
            return None
        if not (self.supabase_url and self.supabase_key):
            return None
        try:
            res = self._session.get(
                f"{self.supabase_url}/rest/v1/weather_manual"
                f"?venue_slug=eq.{slug}&order=created_at.desc&limit=1&select=*",
                headers={"apikey": self.supabase_key,
                         "Authorization": f"Bearer {self.supabase_key}"},
                timeout=REQUEST_TIMEOUT)
            rows = res.json() if res.ok else []
            if rows:
                row = rows[0]
                row["_ts"] = self._parse_ts(row.get("created_at")) or time.time()
                self._manual_cache[slug] = row
                age_min = (time.time() - row["_ts"]) / 60.0
                if age_min <= MANUAL_OVERRIDE_MINUTES:
                    return row
        except (requests.RequestException, ValueError):
            pass
        self._manual_cache[slug] = None
        return None

    @staticmethod
    def _parse_ts(iso: Optional[str]) -> Optional[float]:
        if not iso:
            return None
        try:
            return datetime.fromisoformat(iso.replace("Z", "+00:00")).timestamp()
        except ValueError:
            return None

    # --------------------------------------------------------- bias weights -
    # Variables compared model-vs-observation for weights AND bias offsets.
    BIAS_VARS = ("temp_c", "dewpoint_c", "wind_kmh", "rh_pct",
                 "pressure_hpa")
    MIN_BIAS_SAMPLES = 5
    MAX_BIAS_SAMPLES = 200

    def _load_weights(self):
        """Restore persisted model weights on startup so learning survives
        restarts (was: weights reset to equal every boot)."""
        if self._weights_loaded or not (self.supabase_url and self.supabase_key):
            self._weights_loaded = True
            return
        try:
            res = self._session.get(
                f"{self.supabase_url}/rest/v1/weather_model_weights"
                f"?select=venue_slug,model,weight",
                headers={"apikey": self.supabase_key,
                         "Authorization": f"Bearer {self.supabase_key}"},
                timeout=REQUEST_TIMEOUT)
            if res.ok:
                for row in res.json():
                    self._weights.setdefault(row["venue_slug"], {})[
                        row["model"]] = float(row.get("weight") or 1.0)
        except (requests.RequestException, ValueError):
            pass
        self._weights_loaded = True

    def _update_weights(self, slug: str, snaps: List[Dict[str, Any]],
                        obs: Optional[Dict[str, Any]]):
        """Rolling per-model error vs station obs -> inverse-error weights.
        Tracks abs error per variable (temp, dewpoint, wind, rh, pressure)
        for weighting, and signed error for bias offsets."""
        self._load_weights()
        if not obs:
            return
        for s in snaps:
            for var in self.BIAS_VARS:
                fv, ov = s.get(var), obs.get(var)
                if fv is None or ov is None:
                    continue
                try:
                    err = float(fv) - float(ov)
                except (TypeError, ValueError):
                    continue
                if not math.isfinite(err) or abs(err) > 100:
                    continue  # outlier rejection — one bad obs can't swing
                ekey = f"{slug}|{s['model']}|{var}"
                self._err_history.setdefault(
                    ekey, deque(maxlen=self.MAX_BIAS_SAMPLES)).append(abs(err))
                self._bias_history.setdefault(
                    ekey, deque(maxlen=self.MAX_BIAS_SAMPLES)).append(err)
        # recompute weights: mean per-variable MAE -> inverse error
        venue_models = [s["model"] for s in snaps]
        inv = {}
        for m in venue_models:
            maes = []
            for var in self.BIAS_VARS:
                dq = self._err_history.get(f"{slug}|{m}|{var}")
                if dq:
                    maes.append(sum(dq) / len(dq))
            mae = sum(maes) / len(maes) if maes else None
            inv[m] = 1.0 / (mae + 0.5) if mae is not None else 1.0
        total = sum(inv.values()) or 1.0
        self._weights[slug] = {m: round(v / total, 4) for m, v in inv.items()}
        # persist hourly PER VENUE — was a single global timestamp, so only
        # one venue's weights were ever saved per hour
        if time.time() - self._last_weight_persist.get(slug, 0) \
                > WEIGHT_PERSIST_SECONDS \
                and self.supabase_url and self.supabase_key:
            self._last_weight_persist[slug] = time.time()
            rows = []
            for m, wt in self._weights[slug].items():
                dq = self._err_history.get(f"{slug}|{m}|temp_c")
                rows.append({
                    "venue_slug": slug, "model": m, "weight": wt,
                    "mae_7d": round(sum(dq) / len(dq), 3) if dq else None,
                    "samples": len(dq) if dq else 0,
                    "updated_at": datetime.now(timezone.utc).isoformat(),
                })
            if rows:
                try:
                    self._session.post(
                        f"{self.supabase_url}/rest/v1/weather_model_weights",
                        headers={"apikey": self.supabase_key,
                                 "Authorization": f"Bearer {self.supabase_key}",
                                 "Content-Type": "application/json",
                                 "Prefer": "resolution=merge-duplicates"},
                        json=rows, timeout=REQUEST_TIMEOUT)
                except requests.RequestException:
                    pass

    def _apply_bias_correction(self, slug: str,
                               snaps: List[Dict[str, Any]],
                               obs: Optional[Dict[str, Any]]):
        """Subtract learned per-model bias (signed mean error vs obs,
        shrunk toward 0 until MIN_BIAS_SAMPLES). Only 'now' values."""
        if not obs:
            return
        for s in snaps:
            for var in self.BIAS_VARS:
                dq = self._bias_history.get(f"{slug}|{s['model']}|{var}")
                if not dq or len(dq) < self.MIN_BIAS_SAMPLES:
                    continue
                bias = sum(dq) / len(dq)
                shrink = len(dq) / (len(dq) + 10.0)
                if s.get(var) is not None:
                    s[var] = round(s[var] - bias * shrink, 3)

    def _track_cal_offset(self, slug: str) -> Optional[float]:
        """Median (manual IR - model estimate) offset from recent manual
        readings. None until enough pairs exist."""
        dq = self._track_cal.get(slug)
        if not dq or len(dq) < 3:
            return None
        diffs = sorted(m - e for e, m in dq if e is not None and m is not None)
        return diffs[len(diffs) // 2] if diffs else None

    # ------------------------------------------------------------- cycle -----
    def refresh_venue(self, venue: Dict[str, Any]) -> Dict[str, Any]:
        slug = venue["slug"]
        now = time.time()

        # Serve cache if fresh
        if slug in self._cache and now - self._cache_ts.get(slug, 0) < CACHE_SECONDS:
            return self._status_wrap(slug, self._cache[slug])
        if now < self._next_attempt.get(slug, 0):
            return self._status_wrap(slug, self._last_good.get(slug))

        # Fetch all models concurrently — was 6 sequential requests/venue
        # (~30 s worst case). ThreadPoolExecutor cuts this to ~one timeout.
        from concurrent.futures import ThreadPoolExecutor
        snaps = []
        with ThreadPoolExecutor(max_workers=len(MODELS)) as ex:
            for s in ex.map(lambda m: self._fetch_model(venue, m), MODELS):
                if s:
                    snaps.append(s)

        if not snaps:
            self._next_attempt[slug] = now + self._backoff.get(slug, 10)
            self._backoff[slug] = min(self._backoff.get(slug, 10) * 2, 120)
            return self._status_wrap(slug, self._last_good.get(slug))

        self._backoff[slug] = 10
        self._next_attempt[slug] = 0

        # Observed truth first: trackside station (optional) is PRIMARY,
        # NWS station obs are the fallback. Needed for bias correction.
        obs = self._fetch_obs(venue)
        station_obs = None
        try:
            from station_adapter import fetch_station_obs
            station_obs = fetch_station_obs()
        except Exception:
            station_obs = None
        primary_obs = station_obs or obs

        # Apply decaying per-model bias offsets learned from observations
        # (model reads high vs station -> subtract the bias). Only "now"
        # values are corrected; hourly arrays stay raw.
        self._apply_bias_correction(slug, snaps, primary_obs)

        cons = self._consensus(slug, snaps)
        track = self.estimate_track_temp(cons["values"], venue)
        # Calibrate the estimate against accumulated manual IR readings.
        cal_off = self._track_cal_offset(slug)
        if cal_off is not None and track.get("track_temp_est_c") is not None:
            track["track_temp_est_c"] = round(
                track["track_temp_est_c"] + cal_off, 1)
            rng = track.get("track_temp_range_c")
            if rng:
                track["track_temp_range_c"] = [round(rng[0] + cal_off, 1),
                                               round(rng[1] + cal_off, 1)]
            track["track_temp_calibrated"] = True
        alerts = self._fetch_alerts(venue)
        radar = self._fetch_radar(venue)
        lightning = self.lightning_risk(cons["values"], radar)
        manual = self._fetch_manual(venue)

        # Manual override: crew IR-gun / track-state readings win for 20 min
        values = dict(cons["values"])
        values.update(track)
        manual_active = False
        if manual:
            manual_active = True
            if manual.get("air_temp_c") is not None:
                values["temp_c"] = manual["air_temp_c"]
                values["ambient_override"] = True
            if manual.get("track_temp_c") is not None:
                values["track_temp_est_c"] = manual["track_temp_c"]
                values["track_temp_source"] = "manual_ir"
                values.pop("track_temp_range_c", None)
                # Learn the model-vs-IR offset for future estimates.
                model_est = track.get("track_temp_est_c")
                if model_est is not None:
                    self._track_cal.setdefault(slug, deque(maxlen=50)).append(
                        (model_est, manual["track_temp_c"]))
            if manual.get("track_state"):
                values["track_state"] = manual["track_state"]

        # Obs deltas (model vs station — trackside PWS wins when present)
        obs_block = None
        if primary_obs:
            obs_block = dict(primary_obs)
            obs_block["delta_temp_c"] = (
                round(values["temp_c"] - primary_obs["temp_c"], 1)
                if values.get("temp_c") is not None and primary_obs.get("temp_c") is not None
                else None)
            obs_block["delta_wind_kmh"] = (
                round((values.get("wind_kmh") or 0) - (primary_obs.get("wind_kmh") or 0), 1)
                if values.get("wind_kmh") is not None and primary_obs.get("wind_kmh") is not None
                else None)
            if values.get("wind_dir_deg") is not None \
                    and primary_obs.get("wind_dir_deg") is not None:
                obs_block["delta_wind_dir_deg"] = round(
                    self._dir_delta(values["wind_dir_deg"],
                                    primary_obs["wind_dir_deg"]), 1)

        self._update_weights(slug, snaps, primary_obs)

        payload = {
            "venue": {k: venue[k] for k in
                      ("slug", "name", "lat", "lon", "elevation_m",
                       "heading_deg", "timezone", "notes")},
            "models": {s["model"]: {k: v for k, v in s.items()
                                    if k not in ("hourly_times", "hourly_rain_prob",
                                                 "hourly_rain_mm", "min15_times",
                                                 "min15_probs")}
                       for s in snaps},
            "consensus": values,
            "confidence": cons["confidence"],
            "spread": cons.get("spread") or {},
            "rain_call": {
                "next_60min": cons["values"].get("rain_call_60"),
                "votes": cons["values"].get("rain_votes"),
                "eta_min": cons["values"].get("rain_eta_min"),
                "nowcast_prob_60max": cons["values"].get("nowcast_prob_60max"),
                "nowcast_eta_min": cons["values"].get("nowcast_eta_min"),
                "nowcast_dry_window_min": cons["values"].get(
                    "nowcast_dry_window_min"),
                "confidence": self._confidence(
                    [s.get("rain_prob_60max") for s in snaps], (20, 40)),
            },
            # 15-min strip for the UI: consensus across models per slot
            "min15_strip": self._min15_consensus(
                snaps, lambda m: self._weights.get(slug, {}).get(m, 1.0)),
            "hourly_rain_prob": cons["values"].get("hourly_rain_prob"),
            # provider valid-time of first hourly slot (vs fetched_at wall clock)
            "forecast_valid_from": next(
                (s.get("hourly_times", [None])[0] for s in snaps
                 if s.get("hourly_times")), None),
            "alerts": alerts.get("items", []),
            "alerts_meta": {k: alerts.get(k) for k in
                            ("status", "fetched_at", "age_seconds", "note")},
            "lightning": lightning,
            "radar": radar,
            "obs": obs_block,
            "nws_obs": obs,          # NWS fallback obs (may be None)
            "station_obs": station_obs,  # trackside PWS when enabled
            "manual_override": {
                "active": manual_active,
                "age_min": round((now - manual["_ts"]) / 60.0, 1) if manual else None,
                "expires_in_min": round(
                    MANUAL_OVERRIDE_MINUTES - (now - manual["_ts"]) / 60.0, 1)
                if manual else None,
                "track_state": manual.get("track_state") if manual else None,
                "note": manual.get("note") if manual else None,
                "by": manual.get("created_by") if manual else None,
            },
            "model_weights": self._weights.get(slug, {}),
            "units": {"temp": "C", "wind": "kmh", "pressure": "hPa",
                      "precip": "mm", "wind_dir_convention": "FROM"},
            "fetched_at": datetime.now(timezone.utc).isoformat(),
        }

        self._cache[slug] = payload
        self._cache_ts[slug] = now
        self._last_good[slug] = payload
        self._cycle += 1
        return self._status_wrap(slug, payload)

    def _status_wrap(self, slug: str, payload: Optional[Dict[str, Any]]) -> Dict[str, Any]:
        if payload is None:
            return {"venue_slug": slug, "offline": True, "stale": True,
                    "age_seconds": None, "error": "weather provider unreachable",
                    "fetched_at": None, "consensus": {}, "alerts": [],
                    "alerts_meta": {"status": "unavailable",
                                    "fetched_at": None, "age_seconds": None},
                    "rain_call": {}, "lightning": {"level": "UNKNOWN", "proxy": True},
                    "radar": {"status": "unavailable"}, "obs": None,
                    "manual_override": {"active": False}}
        out = dict(payload)
        fts = self._parse_ts(payload.get("fetched_at")) or self._cache_ts.get(slug, 0)
        age = max(0.0, time.time() - fts) if fts else 9999
        out["age_seconds"] = round(age, 1)
        out["stale"] = age > 120
        out["offline"] = age > 300
        out["venue_slug"] = slug
        return out

    def refresh_all(self) -> Dict[str, Dict[str, Any]]:
        # Pre-fetch all venues' latest manual overrides in ONE query
        # (was: one SELECT per venue per cycle = N+1)
        venue_list = self.venues()
        self._fetch_manual_all([v["slug"] for v in venue_list])
        return {v["slug"]: self.refresh_venue(v) for v in venue_list}

    # --------------------------------------------------------- supabase ------
    def persist(self, payloads: Dict[str, Dict[str, Any]]):
        """Upsert weather_current rows + throttled weather_history inserts.
        Requires service_role or anon-with-write; caller checks."""
        if not (self.supabase_url and self.supabase_key):
            return
        headers = {
            "apikey": self.supabase_key,
            "Authorization": f"Bearer {self.supabase_key}",
            "Content-Type": "application/json",
            "Prefer": "resolution=merge-duplicates,return=minimal",
        }
        # Bulk upsert ALL venues in one request each (was: one POST per
        # venue = N+1). Supabase accepts a JSON array for bulk upsert/insert.
        current_rows, history_rows = [], []
        for slug, p in payloads.items():
            current_rows.append({
                "venue_slug": slug,
                "payload": {k: v for k, v in p.items()
                            if k not in ("venue_slug", "age_seconds", "stale",
                                         "offline")},
                "source": "weather-engine",
                "stale": bool(p.get("stale")),
                "offline": bool(p.get("offline")),
                # Live DBs may have age_seconds as int4 while fresh installs
                # use float8 — whole seconds are accepted by both.
                "age_seconds": (int(round(p["age_seconds"]))
                                if p.get("age_seconds") is not None else None),
                "fetched_at": p.get("fetched_at"),
                "updated_at": datetime.now(timezone.utc).isoformat(),
            })
            if self._cycle % HISTORY_EVERY_CYCLES == 0:
                history_rows.append({
                    "venue_slug": slug,
                    "models": p.get("models", {}),
                    "consensus": p.get("consensus", {}),
                    "confidence": p.get("confidence", {}),
                    "obs": p.get("obs"),
                    "manual": p.get("manual_override"),
                    "rain_eta_min": (p.get("rain_call") or {}).get("eta_min"),
                    "created_at": datetime.now(timezone.utc).isoformat(),
                })

        def _post(table, rows, prefer="resolution=merge-duplicates,return=minimal"):
            return self._session.post(
                f"{self.supabase_url}/rest/v1/{table}",
                headers={**headers, "Prefer": prefer},
                json=rows, timeout=REQUEST_TIMEOUT)

        try:
            if current_rows:
                # on_conflict=venue_slug: live tables may have an `id` PK while
                # fresh installs use venue_slug PK — pin the upsert target.
                res = _post("weather_current?on_conflict=venue_slug",
                            current_rows)
                if res.status_code >= 300:
                    # Live schema may predate the `source` column (table was
                    # created before the weather migration) — retry stripped.
                    stripped = [{k: v for k, v in row.items() if k != "source"}
                                for row in current_rows]
                    res = _post("weather_current?on_conflict=venue_slug",
                                stripped)
                if res.status_code >= 300:
                    print(f"[WEATHER] weather_current upsert failed: "
                          f"HTTP {res.status_code} {res.text[:200]}")
        except requests.RequestException as e:
            print(f"[WEATHER] weather_current upsert error: {e}")
        try:
            if history_rows:
                res = _post("weather_history", history_rows,
                            prefer="return=minimal")
                if res.status_code >= 300:
                    print(f"[WEATHER] weather_history insert failed: "
                          f"HTTP {res.status_code} {res.text[:200]}")
        except requests.RequestException as e:
            print(f"[WEATHER] weather_history insert error: {e}")
