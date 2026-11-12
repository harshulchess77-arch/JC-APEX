# JC-APEX Weather System

Server-side only — the browser **never** calls weather providers directly.
The gateway (`gateway/weather_engine.py`) fetches, blends, and persists;
the web app reads `weather_current` from Supabase.

## Data sources

| Layer | Source | Notes |
|---|---|---|
| Forecast models | Open-Meteo `api.open-meteo.com/v1/forecast` | `gfs_hrrr`, `ncep_nbm_conus`, `gfs_seamless`, `icon_seamless`, `ecmwf_ifs025`, `gem_seamless` — all verified live (HTTP 200). `hrrr_conus` is **invalid** (HTTP 400) — do not re-add. |
| Nowcast | Open-Meteo `minutely_15` (`precipitation_probability`, `precipitation`) | 15-min resolution, next ~3 h shown in UI. |
| Alerts | NWS `api.weather.gov/alerts/active?point=` | Tri-state: `ok` / `none` / `unavailable` / `stale`. An NWS outage is **UNKNOWN**, never "all clear". |
| Observations | NWS `/points/{lat},{lon}` → `observationStations` → latest obs | Only observations ≤30 min old are used. Units converted via `unitCode` (never assumed). QC flags `X`/`B` rejected. |
| Trackside station | Optional adapter (`WEATHER_STATION` env, off by default) | When enabled and fresh (<5 min) it is the **primary** observed source. `mock` = simulator for testing only. |
| Lightning | **Proxy** from CAPE + lifted index + precip probability | Not a sensor feed — always labeled. |
| Radar | IEM NEXRAD tile metadata only | `tiles_only`/`unavailable` — **no storm-motion ETA is claimed**. |

## How key values are derived

- **Consensus**: weighted mean across models; weights = inverse rolling
  MAE vs observations across temp/dewpoint/wind/RH/pressure, persisted
  hourly to `weather_model_weights` (per venue) and **reloaded on startup**.
  Confidence = model agreement (spread).
- **Bias correction**: signed per-model per-variable errors vs observations
  are tracked; once ≥5 samples exist the shrunk bias is subtracted from
  "now" values (hourly arrays stay raw). Outliers >100 units discarded.
- **Track-temp calibration**: each manual IR reading is paired with the
  model estimate; the median offset (≥3 pairs) calibrates future estimates.
- **Rain call (60 min)**: majority vote of models with `rain_prob_60max ≥ 50`.
  The **probability** shown is `rain_prob_60_pct` — a real weighted mean of
  per-model probabilities, *not* the yes/no vote.
- **Nowcast**: `minutely_15` probabilities, consensus across models.
  `nowcast_eta_min` = earliest model ETA at ≥50%; `dry_window_min` =
  median consecutive <30% slots.
- **Hourly strip**: arrays are indexed from the **current venue-local hour**
  (Open-Meteo arrays start at 00:00 local — the engine slices from "now").
- **Wind direction**: circular (vector) mean weighted by model weight ×
  wind speed — correct across the 0°/360° boundary.
- **Track temp**: **estimate** (air + solar − convective cooling − wet
  penalty + soil blend), labeled `est`, with a range reflecting inputs.
  Manual IR readings override for 20 min, then fade.
- **Head/crosswind**: computed only when `venues.heading_deg` is set.
  **TODO(crew): fill real paddock headings** — currently NULL, so the
  readout is hidden rather than fabricated.

## States (never fabricated)

`LIVE` (<2 min) · `STALE` (>2 min payload / >5 min UI badge) · `OFFLINE`
(>5 min) · `MANUAL` (crew override active) · `NO DATA` · `ALERTS ?`
(NWS unreachable — status unknown).

Missing values are `null` end-to-end and render as `--`.

## Verification

```bash
cd gateway
python -m unittest tests.test_weather_engine      # 43 mocked tests
python weather_selfcheck.py                        # live check, exit 1 on degraded
python weather_verify.py record --cycles 288 --interval 300   # log forecast-vs-obs
python weather_verify.py report                    # MAE + bias per model/variable
python weather_verify.py report --backtest         # last 7 days
```

`weather_selfcheck.py` fails (exit 1) if: provider offline, <2 models,
`gfs_hrrr`/`ncep_nbm_conus` missing at US venues, or alert status
`unavailable`.

## Race-morning checklist

1. `python weather_selfcheck.py` → `ALL VENUES OK`
2. Confirm `venues` table rows have correct `lat`/`lon` (paddock, not just
   track centroid — storm timing varies over short distances) and set
   `heading_deg` if head/crosswind readouts are wanted.
3. Optional: fit a trackside station (`WEATHER_STATION=mock` to test the
   path; real adapters TBD) — biggest real-world accuracy gain.
4. Take manual IR track-temp readings periodically; they override the
   estimate for 20 min.
5. If the panel shows `OFFLINE`/`ALERTS ?`, treat weather as UNKNOWN —
   do not race on assumed conditions.

## Known limits (honest)

- Point precipitation is **inherently uncertain** — pop-up storms at
  Road Atlanta cannot be precisely timed by any free model. The 15-min
  nowcast + NWS alerts are the best available signals.
- Track temperature is an **estimate**, not a measurement.
- NWS observations come from the nearest reporting station, which may be
  several km away; `obs.dist_km` and `obs_age_min` are exposed.
- Model weights need observation history to become meaningful; they start
  equal and improve over a race weekend.
