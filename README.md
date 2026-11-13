# JC-APEX

Real-time telemetry platform for electric-vehicle (Electrathon-style) racing. A pit laptop reads GPS + voltage telemetry from a Heltec ESP32-S3 LoRa receiver **directly in the browser** via the Web Serial API and pushes every packet to Supabase — so the whole pit crew (5+ phones, tablets, laptops) watches live speed, voltage, GPS, and satellite data simultaneously with zero local servers.

## Architecture

```
Heltec Receiver (ESP32-S3 + LoRa + GPS)
        │  USB serial @ 115200 baud — "DATA,gpsValid,lat,lng,sats,speedMph,volts"
        ▼
Browser (Web Serial API)  ── gateway laptop only
        │  parses packets → inserts into Supabase → keeps session CSV log
        ▼
Supabase (PostgreSQL + Realtime)
        │  postgres_changes INSERT broadcast
        ▼
All other devices — live gauges, charts, maps (plus 3s REST polling fallback)
```

- **Frontend:** `web/` — React 18 + Vite + Tailwind + shadcn/ui
- **Database/Realtime:** Supabase (`telemetry_logs`, `venues`, `weather_current`, `commands`, `race_flags`)
- **Hardware firmware:** `transmitter.ino.ino` (car), `reciever.ino.ino` (pit)
- **Optional bridge:** `gateway/run_bridge.py` — Python/Flask serial→HTTP→Supabase fallback if you prefer a local server

## Repository layout

| Path | Contents |
|---|---|
| `web/` | React frontend (deployable to Vercel/Netlify/static host) |
| `gateway/` | Optional Python Flask serial bridge + `schema.sql` |
| `database/` | `JCAPEX.sql` — single consolidated schema: tables, RLS, RPCs, Realtime, weather |
| `*.ino.ino` | Arduino sketches for transmitter & receiver |

## Prerequisites

- **Node.js** 18+ and npm
- A **Supabase** project (free tier is fine)
- **Google Chrome or Microsoft Edge** on the gateway laptop (Web Serial API requirement)
- Heltec Wireless Tracker / V3 (ESP32-S3 + LoRa 915 MHz + GPS) flashed with `reciever.ino.ino`

## Setup

### 1. Database

In your Supabase project → **SQL Editor** → run `database/JCAPEX.sql` once. This single file creates all tables, RLS policies, the `authenticate_passcode` and `ingest_telemetry` RPCs, Realtime publications, and the full weather schema — safe to re-run on existing databases (drift guards repair older schemas).

### 2. Frontend

```bash
cd web
cp .env.example .env
# edit .env:
#   VITE_SUPABASE_URL=https://YOUR-PROJECT.supabase.co
#   VITE_SUPABASE_ANON_KEY=your-anon-public-key
npm install
npm run dev          # http://localhost:3000
```

### 3. Deploy (optional)

`web/vercel.json` is preconfigured — deploy the `web/` directory to Vercel and set the same two env vars in the project settings.

### 4. Race day

1. Plug the Heltec receiver into the pit laptop's USB port.
2. Open the site in **Chrome/Edge** → `/telemetry-dashboard` (or `/driver`).
3. Click **CONNECT LORA** → select the USB serial port (CP210x / CH340 / USB Serial).
4. Every other device just opens the URL — the **VIEWER MODE** badge confirms they're receiving the Supabase stream.
5. Click **CSV** to export the session log (`jc-apex-telemetry-YYYY-MM-DD-HHmm.csv`); logs also persist in `localStorage` across refreshes.

### Passcodes

| Role | Passcode | Lands on |
|---|---|---|
| Demo | `DEMO@55` | `/pit` (simulated telemetry) |
| Pit Engineer | `PEGATSA@55` | `/pit` |
| Driver | `DGATSA@55` | `/driver` |
| Race Director | `RDGATSA@55` | `/pit` |

## Optional: Python bridge

If you want a local server instead of (or alongside) Web Serial:

```bash
cd gateway
python -m venv .venv && .venv\Scripts\activate   # Windows
pip install -r requirements.txt
cp .env.example .env                              # set SERIAL_PORT + Supabase keys
python run_bridge.py                              # or: --mode offline (no hardware)
```

Then set `VITE_BRIDGE_URL=http://localhost:5000` in `web/.env` to re-enable frontend polling.

## Scripts

```bash
cd web
npm run dev         # dev server (port 3000)
npm run build       # production build → dist/
npm run preview     # preview production build
npm run bridge      # python ../gateway/run_bridge.py
npm run bridge:offline
```

## Notes & known limitations

- **Web Serial is desktop-Chrome/Edge only.** iOS/Android/Safari/Firefox show a `VIEWER MODE` badge and consume Supabase Realtime instead.
- Passcodes ship in the client bundle (with a server-side RPC fallback) — fine for a club race, not for sensitive deployments.
- `weather_current` is populated by an external weather poller; until rows exist the weather strip shows its offline/stale state gracefully.
- CSP in `vercel.json` allows `*.supabase.co` for Realtime websockets.

## License

[MIT](LICENSE)
