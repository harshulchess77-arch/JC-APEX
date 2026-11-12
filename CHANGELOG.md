# Changelog

## [Unreleased] — weather accuracy overhaul

### Fixed (Tier 1 — correctness/race-safety)
- **Hourly rain indexing**: "rain in 60 min" and hourly bars now index from
  the current venue-local hour instead of midnight (Open-Meteo arrays start
  at 00:00 local). Regression tests at 02:00 / 14:00 / 23:30 local.
- **NWS alerts honesty**: feed failure now reports `unavailable`/`stale`
  instead of a false "no alerts". Per-venue cache, expired alerts dropped,
  deduplicated, last-good kept with age. UI shows `ALERTS ?` / `ALERTS STALE`.
- **Oracle inputs**: receives a real rain probability
  (`rain_prob_60_pct`, weighted mean — not the yes/no vote), the ACTIVE
  venue's payload (was: first venue), and null-safe `WeatherState`.
  Weather advice is suppressed when data is offline/missing.
- **NWS observation units**: values converted via `unitCode`
  (`km_h-1`→km/h, `m_s-1`→×3.6, `Pa`→hPa, `degF`→°C). Wind was previously
  multiplied by 3.6 on top of already-km/h values (~3.6× too high).
  QC flags `X`/`B` rejected; unknown units return null, never guessed.
- **Station lookup**: uses documented `/points/{lat},{lon}` →
  `observationStations` chain (was an unsupported query). Stations cached
  24 h, per-venue `obs_stations` override supported, observations older
  than 30 min rejected, distance + age recorded.
- **Model IDs**: `hrrr_conus` (HTTP 400) replaced with live-verified
  `gfs_hrrr` + `ncep_nbm_conus` (both HTTP 200). Skipped models are now
  logged instead of silently dropped.
- **Wind direction**: circular vector mean weighted by speed (was
  arithmetic — 350°/10° averaged to 180°). Circular deltas vs observations.
- **Fabricated UI defaults removed**: 25 °C / 8.5 km/h / 65 % / 30 % cloud
  and the yes/no→65 % rain vote are gone; missing data renders `--` with
  age/source badges. Grip/risk return `NO DATA`/null without real inputs.
- **Weight persistence**: timestamp is now per-venue (was global — only
  one venue's weights persisted per hour).

### Added (Tier 2/3)
- **15-minute nowcast**: `minutely_15` precipitation probability/amount;
  consensus `nowcast_prob_60max`, `nowcast_eta_min`, `dry_window_min`, and
  a per-slot `min15_strip` for the UI (starts at NOW).
- **Parallel model fetches**: all models fetched concurrently per venue.
- **Trackside station adapter** (`gateway/station_adapter.py`): optional,
  disabled by default (`WEATHER_STATION=mock` for testing). Fresh station
  obs become the primary observed source for deltas and model weighting.
- **Verification harness** (`gateway/weather_verify.py`): `record` logs
  forecast-vs-observed pairs to CSV; `report` prints MAE + bias per
  venue/model/variable; `--backtest` covers the last 7 days.
- **Selfcheck upgrades**: prints station distance/age, alert status,
  `rain_prob_60_pct`, model weights, `forecast_valid_from` vs `fetched_at`;
  exits non-zero on degraded conditions (offline, <2 models, missing
  HRRR/NBM, alerts unavailable).
- **UI**: explicit `LIVE`/`STALE`/`OFFLINE`/`MANUAL`/`NO DATA` state label,
  "N models agreeing" rain-vote label, 15-min nowcast strip + hourly strip
  (both from NOW), `ALERTS ?`/`STALE` badges.
- **Per-value provenance (Tier 3)**: every consensus field now carries a
  model spread (`min–max`) and confidence-with-reason; the UI shows source
  (`model`/`obs`/`station`/`manual`), data age, and per-variable
  HIGH/MEDIUM/LOW confidence with the spread that produced it. Obs rows
  are tagged `·PWS` when they come from the trackside station.
- **Docs**: `docs/WEATHER.md` — sources, derivations, units, known limits,
  station adapter, race-morning checklist.

### Added (Tier 2/3, continued)
- **Per-variable bias correction**: signed forecast-vs-observed error is
  tracked per model per variable (temp, dewpoint, wind, RH, pressure) and
  subtracted from "now" values once ≥5 samples exist, with shrinkage and
  outlier rejection (>100 unit error discarded).
- **Per-variable model weights**: MAE is now averaged across all observed
  variables (was temperature-only).
- **Weight persistence across restarts**: `weather_model_weights` is loaded
  at engine startup (was: reset to equal weights every boot).
- **Track-temp calibration**: manual IR readings are paired with model
  estimates; a median offset (≥3 pairs) calibrates future estimates and is
  flagged `track_temp_calibrated`.
- **Venue-local times**: alert/obs timestamps render in the venue's
  timezone, not the browser's. Head/crosswind respects the wind unit
  toggle (km/h or mph).

### Known limits (honest)
- Point precipitation timing remains uncertain — no free model predicts
  pop-up storms precisely; nowcast + NWS alerts are the best signals.
- Track temperature is an estimate until calibrated by IR readings.
- `venues.heading_deg` is NULL for both venues — head/crosswind hidden
  until crew enters real paddock headings.
- Bias/weight history lives in process memory; `weather_model_weights`
  persists weights, but per-variable error deques restart empty (they
  rebuild within a race day). SQLite persistence is future work.
- Radar remains `tiles_only` — no storm-motion ETA is claimed.
- Multi-model single-call batching was evaluated: Open-Meteo does not
  support model-suffixed `current` variables, so per-model calls (now
  parallel) remain the correct design.
