# JC-APEX RACE-DAY RUNBOOK

Freeze window: stop pushing 2–3 h before the race. Rollback point: `git tag pre-race-fixes` (and `fix-security`, `fix-weather` tags).

## 1. Deploy order

1. **Database** (do this FIRST, quiet window — RLS changes can lock writers):
   - Fresh project: run `database/JCAPEX.sql` once in Supabase SQL Editor.
   - Existing project: run in order —
     `database/migrations/2026-11-09_rls_hardening.sql` →
     `database/migrations/2026-11-09_weather_engine.sql`
   - Verify: `SELECT authenticate_passcode('DEMO@55');` returns `success:true`.
   - Verify RLS checklist: `database/migrations/RLS_TEST_CHECKLIST.md`.
   - Rollback if needed: `2026-11-09_rls_hardening_rollback.sql`, `2026-11-09_weather_engine_rollback.sql`.
2. **Vercel env** (jc-apex.vercel.app → Settings → Environment Variables):
   - `VITE_SUPABASE_URL`, `VITE_SUPABASE_ANON_KEY` — already set, no change.
3. **Gateway env** (`gateway/.env`, never committed):
   - `SUPABASE_URL`, `SUPABASE_SERVICE_ROLE_KEY` (REQUIRED for writes after RLS), `SUPABASE_ANON_KEY`
   - `WEATHER_VENUE=` (empty = all venues; or `road_atlanta` / `jekyll_island`)
4. **Deploy code**: merge/push `main` → Vercel auto-deploys `web/`.
5. **Flash firmware** (transmitter + receiver, both got LoRa-init retry + serial-timeout fixes — bench-test first).

## 2. Pre-race smoke test (step by step)

1. SQL Editor: `SELECT * FROM venues;` → both venues present.
2. Gateway: `python gateway/weather_selfcheck.py` → both venues "OK", ≥2 models, alerts listed.
3. Gateway online: `python gateway/run_bridge.py --port COM7 --mode online` →
   expect `[WEATHER] Multi-model weather enabled`, per-venue `[WEATHER]` lines each minute,
   `[AI ORACLE]` recommendations, no `[SUPABASE ERR]`.
4. Web `https://jc-apex.vercel.app` → login with each passcode (DEMO@55, PEGATSA@55, DGATSA@55, RDGATSA@55).
5. `/pit` → weather strip shows venue tabs, temps, rain call, "upd Xs ago" green.
6. Pit sends command → `/driver` HUD receives it; driver ACK updates.
7. Supabase Table Editor: `telemetry_logs` rows growing at 5 Hz; `weather_current` has 2 rows updating ~every 60 s.
8. Browser console: no CSP errors; `[AI ORACLE] Realtime connected`.
9. Bottom status bar: DB OK, FIRMWARE age <30 s, GATEWAY <3 m, WEATHER fresh.

## 3. Mid-race failures

| Symptom | Do this |
|---|---|
| Telemetry stops | Check gateway console → COM port (COM7 = CP210x, NOT COM3 Bluetooth) → restart bridge → if Supabase errors persist run `--mode offline` (CSV continues; backfill later: `python sync_offline_data.py`) |
| Weather OFFLINE/STALE | Check `[WEATHER]` lines; Open-Meteo may be rate-limited — engine auto-backoff + last-known-good; NWS alerts independent. Pit wall keeps working regardless. |
| AI ORACLE silent | Engine degrades gracefully; recommendations resume when provider recovers. Pit commands unaffected. |
| Login fails | RPC missing → local fallback still works (verify migration applied). Rollback tag if needed. |
| Commands not arriving | Check `commands` table writes (anon INSERT required by design) + Realtime channel in console. |

## 4. Weather ops notes

- **TODO before event**: confirm exact paddock lat/lon for both venues and set `heading_deg` in `venues` table (needed for head/tail/crosswind). Current pins are approximate venue centers.
- Track temp is an **ESTIMATE** (formula in `gateway/weather_engine.py::estimate_track_temp`) — calibrate against manual IR-gun entries in `weather_manual` (20-min override, pit/command UI entry pending — insert rows via SQL for now).
- Model IDs: `hrrr_conus` is skipped if unsupported — verify model list at https://open-meteo.com/en/docs before race week.
- Radar: NEXRAD tile layer config only; storm-motion/rain-radius requires PIL differencing — currently reports `tiles_only`.
- Lightning is a labeled CAPE/lifted-index PROXY, not a sensor feed.
- Open-Meteo is CC BY 4.0 — attribution shown via `source` field.

## 5. Rollback

- Code: `git revert <commit>` or `git checkout pre-race-fixes -- .` then commit, or reset to tag (never force-push).
- DB: run the `_rollback.sql` files above.
- Firmware: reflash previous `.ino` from tag.
