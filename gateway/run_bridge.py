#!/usr/bin/env python3
"""
================================================================================
JC-APEX UNIFIED TELEMETRY BRIDGE v2.1 (NON-BLOCKING ASYNC QUEUE)
================================================================================
Reads 5 Hz JSON telemetry frames from Heltec WiFi LoRa 32 (V3) Receiver over
USB Serial (115200 baud), writes immediately to a local fault-tolerant CSV
backup, and streams asynchronously to Supabase Realtime via a background
worker thread so network latency never blocks serial reception.

RACE-DEPLOYMENT READY:
- Non-blocking serial I/O (never waits for network)
- Immediate CSV write guarantee (zero data loss)
- Background thread Supabase upload (cellular lag immunity)
- wh (watt-hours) cumulative energy tracking
================================================================================
"""

import os
import sys
import time
import json
import queue
import signal
import argparse
import threading
from datetime import datetime, timezone

import serial
import serial.tools.list_ports
import requests
from dotenv import load_dotenv

# Import AI ORACLE module
try:
    from ai_oracle import AIOracle, TelemetryFrame, WeatherState
    AI_ORACLE_AVAILABLE = True
except ImportError:
    AI_ORACLE_AVAILABLE = False
    print("[AI ORACLE] Module not available - running without AI recommendations")

# Live weather engine (Open-Meteo multi-model + NWS alerts + obs bias).
# Disabled gracefully if weather_engine.py is missing.
try:
    from weather_engine import WeatherEngine
    WEATHER_AVAILABLE = True
except ImportError:
    WEATHER_AVAILABLE = False
    WeatherEngine = None
    print("[WEATHER] weather_engine.py not found - weather features disabled")

load_dotenv()


class UnifiedTelemetryBridge:
    def __init__(self, mode="online", serial_port=None, baud_rate=115200):
        self.mode = mode.lower()
        self.serial_port = serial_port
        self.baud_rate = baud_rate
        self.ser = None
        self.running = True
        self.last_packet_id = -1
        # Serial diagnostics: prove whether bytes are actually arriving
        self._rx_bytes = 0
        self._rx_lines = 0
        self._rx_first_lines = []
        self._last_rx_line_ts = 0.0
        self._no_data_warned = False

        # Supabase configuration
        self.supabase_url = (os.getenv("SUPABASE_URL") or "").rstrip("/")
        self.supabase_key = (
            os.getenv("SUPABASE_SERVICE_ROLE_KEY")
            or os.getenv("SUPABASE_ANON_KEY")
            or os.getenv("VITE_SUPABASE_ANON_KEY")
            or ""
        )
        self.table_name = os.getenv("SUPABASE_TABLE", "telemetry_logs")
        self.schema_fallback_active = False
        # Columns the live DB rejected — learned at runtime so the bridge
        # self-heals when migrations haven't been applied yet.
        self._bad_columns = set()

        if self.mode == "online" and (not self.supabase_url or not self.supabase_key):
            print("[WARN] Supabase credentials missing in .env. Falling back to OFFLINE (CSV-only) mode.")
            print(f"[DEBUG] SUPABASE_URL: {'SET' if self.supabase_url else 'MISSING'}")
            print(f"[DEBUG] SUPABASE_KEY: {'SET' if self.supabase_key else 'MISSING'}")
            self.mode = "offline"

        self.live_upload_enabled = self.mode == "online"

        # Local CSV session backup & Append-Only Raw Serial Log (T1 Traceability)
        timestamp_str = datetime.now().strftime("%Y%m%d_%H%M%S")
        self.session_id = f"SES_{timestamp_str}"
        os.makedirs("sessions", exist_ok=True)
        self.csv_backup = os.path.join("sessions", f"session_{self.session_id}.csv")
        self.raw_log_path = os.path.join("sessions", f"raw_serial_{self.session_id}.log")
        self._init_csv_backup()
        print(f"[RAW LOG] Immutable raw serial log: {self.raw_log_path}")

        # Non-blocking background upload queue & worker thread
        self.upload_queue = queue.Queue(maxsize=500)
        self.http_session = requests.Session()
        if self.live_upload_enabled:
            self.worker_thread = threading.Thread(target=self._supabase_worker, daemon=True)
            self.worker_thread.start()

        # AI ORACLE integration
        self.ai_oracle = None
        if AI_ORACLE_AVAILABLE:
            self.ai_oracle = AIOracle(race_duration_hours=1.0)
            print("[AI ORACLE] Initialized - tactical recommendations enabled")

        # Live weather engine + Supabase publisher (background thread)
        self.weather_engine = WeatherEngine(
            supabase_url=self.supabase_url,
            supabase_key=self.supabase_key,
        ) if WEATHER_AVAILABLE else None
        self.weather_payloads = {}
        if self.weather_engine and self.weather_engine.venues():
            names = ", ".join(v["name"] for v in self.weather_engine.venues())
            print(f"[WEATHER] Multi-model weather enabled for: {names}")
            self.weather_thread = threading.Thread(
                target=self._weather_worker, daemon=True)
            self.weather_thread.start()
        elif self.weather_engine:
            print("[WEATHER] No venues configured (WEATHER_VENUE or venues table)")

    def _init_csv_backup(self):
        with open(self.csv_backup, "w", encoding="utf-8") as f:
            f.write(
                "timestamp,id,volts,amps,watts,wh,speed_h,speed_g,"
                "latitude,longitude,sats,rssi,snr\n"
            )
        print(f"[CSV BACKUP] Logging all frames to: {self.csv_backup}")

    def list_serial_ports(self):
        """Print every detected COM/tty port so the user can spot the
        Heltec if auto-detect picked wrong."""
        ports = list(serial.tools.list_ports.comports())
        if not ports:
            print("[SERIAL] No serial ports found at all.")
            return []
        print("[SERIAL] Detected ports:")
        for p in ports:
            print(f"    {p.device:12s} {p.description or ''} "
                  f"({p.hwid or 'no hwid'})")
        return ports

    def auto_detect_serial_port(self):
        ports = self.list_serial_ports()
        candidates = []
        for p in ports:
            desc = (p.description or "").lower()
            hwid = (p.hwid or "").lower()
            if "cp210" in desc or "silicon labs" in desc or "10c4:ea60" in hwid:
                candidates.insert(0, p.device)
            elif any(k in desc for k in ["usb", "uart", "ch340", "heltec", "serial", "espressif"]):
                candidates.append(p.device)

        if candidates:
            print(f"[AUTO-DETECT] Selected serial port: {candidates[0]}")
            if len(candidates) > 1:
                print(f"[AUTO-DETECT] Other candidates: {candidates[1:]} "
                      f"(override with SERIAL_PORT=<port>)")
            return candidates[0]
        return None

    def connect(self):
        port_to_use = self.serial_port or self.auto_detect_serial_port()
        if not port_to_use:
            print("[SERIAL ERR] No Heltec V3 USB Serial device detected.")
            return False

        try:
            self.ser = serial.Serial(port_to_use, self.baud_rate, timeout=1.0)
            self.ser.reset_input_buffer()
            print(f"[SERIAL OK] Connected to {port_to_use} at {self.baud_rate} baud.")
            return True
        except serial.SerialException as e:
            print(f"[SERIAL ERR] Could not open {port_to_use}: {e}")
            return False

    # Columns of public.telemetry_logs (database/master.sql). The upload
    # payload must never contain keys outside this set — PostgREST 400s.
    TELEMETRY_LOG_COLUMNS = {
        "id", "created_at", "session_id", "volts", "amps", "watts", "wh",
        "speed_h", "speed_g", "latitude", "longitude", "sats", "rssi",
        "snr", "seq", "boot", "uptime_ms", "flags", "loss_pct",
    }

    def _make_upload_payload(self, data, seq, boot, flags, loss_pct,
                             iso_time):
        """Build the Supabase row. Keys MUST be a subset of
        TELEMETRY_LOG_COLUMNS — verified by tests/test_bridge_payload.py."""
        f = lambda k, d=0.0: float(data.get(k) or d)
        i = lambda k, d=0: int(data.get(k) or d)
        volts = f("volts") or f("voltage")
        amps = f("amps") or f("current")
        watts = f("watts") or f("power") or (volts * amps)
        payload = {
            "seq": seq,
            "boot": boot,
            "uptime_ms": i("uptime_ms") or None,
            "volts": round(volts, 2),
            "amps": round(amps, 2),
            "watts": round(watts, 1),
            "wh": round(f("wh") or f("watt_hours"), 1),
            "speed_h": round(f("speed_h") or f("speed_hall"), 1),
            "speed_g": round(f("speed_g") or f("speed_gps"), 1),
            "latitude": round(f("lat") or f("latitude"), 6),
            "longitude": round(f("lng") or f("longitude"), 6),
            "sats": i("sats") or i("satellites"),
            "rssi": i("rssi"),
            "snr": round(f("snr"), 1),
            "flags": flags,
            "loss_pct": round(loss_pct, 1),
            "session_id": self.session_id,
            "created_at": iso_time,
        }
        # Drop columns the live schema has already rejected.
        bad = getattr(self, "_bad_columns", set())
        return {k: v for k, v in payload.items() if k not in bad} \
            if bad else payload

    @staticmethod
    def _rejected_column_name(error_text):
        """Extract the column name PostgREST complained about, or None."""
        import re
        m = re.search(r"'([A-Za-z_][A-Za-z0-9_]*)'\s+column", error_text) \
            or re.search(r"column\s+'([A-Za-z_][A-Za-z0-9_]*)'", error_text)
        return m.group(1) if m else None

    @classmethod
    def _strip_rejected_columns(cls, payload, error_text):
        bad = cls._rejected_column_name(error_text)
        if bad and bad in payload:
            print(f"[SUPABASE] dropping rejected column '{bad}'")
            return {k: v for k, v in payload.items() if k != bad}
        return payload

    def _supabase_worker(self):
        """Background thread that uploads telemetry frames without blocking USB Serial."""
        endpoint = f"{self.supabase_url}/rest/v1/{self.table_name}"
        headers = {
            "apikey": self.supabase_key,
            "Authorization": f"Bearer {self.supabase_key}",
            "Content-Type": "application/json",
            "Prefer": "return=minimal",
        }

        print(f"[SUPABASE WORKER] Endpoint: {endpoint}")
        print(f"[SUPABASE WORKER] Upload queue enabled: {self.live_upload_enabled}")

        while self.running:
            try:
                payload = self.upload_queue.get(timeout=0.5)
            except queue.Empty:
                continue

            try:
                res = self.http_session.post(endpoint, headers=headers, json=payload, timeout=1.5)

                if res.status_code in (200, 201):
                    pass
                elif res.status_code == 400:
                    # Schema drift: learn rejected columns permanently and
                    # retry until the row fits the LIVE schema (handles DBs
                    # where v3 migrations haven't been applied).
                    print(f"[SUPABASE ERR 400] {(res.text or '')[:140]}")
                    if not self.schema_fallback_active:
                        print("[SUPABASE NOTICE] Schema mismatch — "
                              "retrying without rejected columns...")
                        self.schema_fallback_active = True
                    fixed = payload
                    for _ in range(10):
                        bad = self._rejected_column_name(res.text or "")
                        if not bad or bad not in fixed:
                            break
                        self._bad_columns.add(bad)
                        fixed = {k: v for k, v in fixed.items() if k != bad}
                        print(f"[SUPABASE] permanently dropping '{bad}'")
                        res = self.http_session.post(
                            endpoint, headers=headers, json=fixed,
                            timeout=1.5)
                        if res.status_code in (200, 201):
                            break
                        if res.status_code != 400:
                            break
                    if res.status_code not in (200, 201):
                        print(f"[SUPABASE ERR {res.status_code} after "
                              f"fallback] {(res.text or '')[:100]}")
                else:
                    print(f"[SUPABASE ERR {res.status_code}] {res.text[:100]}")

            except requests.RequestException as e:
                print(f"[NETWORK WARN] Supabase upload timeout/error (saved in CSV): {e}")
            finally:
                self.upload_queue.task_done()

    def _weather_worker(self):
        """Background thread: refresh all venues every ~60s, upsert
        weather_current rows, persist throttled history. Non-fatal errors."""
        while self.running:
            try:
                payloads = self.weather_engine.refresh_all()
                self.weather_payloads = payloads
                self.weather_engine.persist(payloads)
                for slug, p in payloads.items():
                    cons = p.get("consensus") or {}
                    rain = (p.get("rain_call") or {})
                    print(f"[WEATHER] {slug}: {cons.get('temp_c')}C air, "
                          f"{cons.get('track_temp_est_c')}C track(est), "
                          f"rain60={rain.get('next_60min')} "
                          f"({rain.get('confidence','?')} conf), "
                          f"alerts={len(p.get('alerts') or [])}, "
                          f"age={p.get('age_seconds')}s"
                          f"{' [STALE]' if p.get('stale') else ''}"
                          f"{' [OFFLINE]' if p.get('offline') else ''}")
            except Exception as e:
                print(f"[WEATHER ERR] worker error: {e}")
            time.sleep(60)

    def _weather_state_for_oracle(self):
        """Map the ACTIVE venue's freshest payload to ai_oracle.WeatherState.
        Missing data stays null — the oracle suppresses weather advice on
        nulls/offline instead of acting on fabricated defaults."""
        if not self.weather_payloads:
            return None
        # Active venue = configured venue if present, else first payload.
        want = getattr(self.weather_engine, "only_venue", "") or \
            os.getenv("WEATHER_VENUE", "")
        p = self.weather_payloads.get(want) or \
            next(iter(self.weather_payloads.values()))
        c = p.get("consensus") or {}
        stale = bool(p.get("stale"))
        offline = bool(p.get("offline"))
        if offline or c.get("temp_c") is None:
            return {
                "ambient_temp": None, "track_temp": None,
                "rain_probability": None, "wind_speed": None,
                "wind_direction": None, "grip_coefficient": None,
                "humidity": None, "last_updated": time.time(),
                "weather_offline": True, "weather_stale": stale,
            }
        rain = (p.get("rain_call") or {})
        # REAL probability (%): consensus rain_prob_60_pct, else mean of
        # per-model rain_prob_60max — never the yes/no vote.
        rain_prob = c.get("rain_prob_60_pct")
        if rain_prob is None:
            probs = [m.get("rain_prob_60max")
                     for m in (p.get("models") or {}).values()]
            probs = [x for x in probs if isinstance(x, (int, float))]
            rain_prob = sum(probs) / len(probs) if probs else None
        # Grip heuristic — keep in sync with web calculateGripCoefficient
        # (rain>60 -> -0.35, >30 -> -0.15, track<20C -> -0.10, >45C -> -0.05).
        grip = None
        if rain_prob is not None:
            grip = 1.0
            if rain_prob > 60:
                grip -= 0.35
            elif rain_prob > 30:
                grip -= 0.15
        tt = c.get("track_temp_est_c")
        if tt is not None and grip is not None:
            if tt < 20:
                grip -= 0.10
            elif tt > 45:
                grip -= 0.05
            grip = round(max(0.4, min(1.0, grip)), 3)
        return {
            "ambient_temp": c.get("temp_c"),
            "track_temp": tt if tt is not None else c.get("temp_c"),
            "rain_probability": rain_prob,
            "wind_speed": c.get("wind_kmh"),
            "wind_direction": c.get("wind_dir_deg"),
            "grip_coefficient": grip,
            "humidity": c.get("rh_pct"),
            "last_updated": time.time(),
            "weather_offline": offline,
            "weather_stale": stale,
            "weather_rain_eta_min": rain.get("eta_min"),
            "weather_rain_confidence": rain.get("confidence"),
            "weather_nowcast_eta_min": rain.get("nowcast_eta_min"),
            "weather_nowcast_prob_pct": rain.get("nowcast_prob_60max"),
            "weather_dry_window_min": rain.get("nowcast_dry_window_min"),
        }

    def process_line(self, raw_line):
        # T1 Traceability: Log raw line verbatim BEFORE any decoding/filtering
        if hasattr(self, "raw_log_path") and self.raw_log_path:
            try:
                with open(self.raw_log_path, "a", encoding="utf-8") as f_raw:
                    f_raw.write(f"{datetime.now(timezone.utc).isoformat()},{raw_line.strip()}\n")
            except Exception as e:
                pass

        if not raw_line.startswith("{") or not raw_line.endswith("}"):
            return

        try:
            data = json.loads(raw_line)
        except json.JSONDecodeError:
            return

        if "error" in data:
            print(f"[RX HARDWARE ERR] {data}")
            return

        # Handle receiver 1 Hz status heartbeat (avoids interpreting heartbeat as a packet)
        if data.get("type") == "status":
            link_str = "ACTIVE" if data.get("link") else "LOST/WAITING"
            age_ms = data.get("last_rx_age_ms", 0)
            ok_pkts = data.get("ok", 0)
            bad_pkts = data.get("bad", 0)
            loss_pct = float(data.get("loss_pct", 0.0))
            rssi = data.get("rssi", 0)
            snr = float(data.get("snr", 0.0))
            print(
                f"[RX HEARTBEAT] Link: {link_str} | Age: {age_ms}ms | "
                f"OK: {ok_pkts} | Bad: {bad_pkts} | Loss: {loss_pct:.1f}% | "
                f"RSSI: {rssi}dBm | SNR: {snr:.1f}dB"
            )
            return

        # Flexible field extraction (supports v2.1 and legacy field names)
        packet_id = int(data.get("id") or data.get("packet_id") or 0)
        amps      = float(data.get("amps") or data.get("current") or 0.0)
        volts     = float(data.get("volts") or data.get("voltage") or 0.0)
        watts     = float(data.get("watts") or data.get("power") or (volts * amps))
        wh        = float(data.get("wh") or data.get("watt_hours") or 0.0)
        speed_h   = float(data.get("speed_h") or data.get("speed_hall") or 0.0)
        speed_g   = float(data.get("speed_g") or data.get("speed_gps") or 0.0)
        lat       = float(data.get("lat") or data.get("latitude") or 0.0)
        lng       = float(data.get("lng") or data.get("longitude") or 0.0)
        sats      = int(data.get("sats") or data.get("satellites") or 0)
        rssi      = int(data.get("rssi") or 0)
        snr       = float(data.get("snr") or 0.0)

        # v3.0 Extended diagnostics fields
        seq       = int(data.get("seq") or packet_id)
        boot      = int(data.get("boot") or 1)
        flags     = int(data.get("flags") or 0)
        loss_pct  = float(data.get("loss_pct") or 0.0)

        # Packet gap diagnostics
        if self.last_packet_id >= 0 and packet_id > (self.last_packet_id + 1):
            gap = packet_id - (self.last_packet_id + 1)
            print(f"⚠️  PACKET GAP: {gap} packet(s) dropped between #{self.last_packet_id} and #{packet_id}")
        self.last_packet_id = packet_id

        iso_time = datetime.now(timezone.utc).isoformat()

        # 1. Always write to local CSV immediately (Zero data loss guarantee)
        csv_row = (
            f"{iso_time},{packet_id},{volts:.2f},{amps:.2f},{watts:.1f},{wh:.1f},"
            f"{speed_h:.1f},{speed_g:.1f},{lat:.6f},{lng:.6f},{sats},{rssi},{snr:.1f}"
        )
        with open(self.csv_backup, "a", encoding="utf-8") as f:
            f.write(csv_row + "\n")
        if os.getenv("CSV_ECHO"):
            print(f"[CSV] {csv_row}")

        # 2. Enqueue for non-blocking Supabase Realtime upload.
        if self.live_upload_enabled:
            payload = self._make_upload_payload(
                data, seq, boot, flags, loss_pct, iso_time)
            if not self.upload_queue.full():
                self.upload_queue.put_nowait(payload)

        mode_tag = "[LIVE]" if self.live_upload_enabled else "[CSV]"
        alerts = ""
        if flags & 0x02:
            alerts += " ⚠️ [ADC CLIP]"
        if flags & 0x20:
            alerts += " ⚠️ [LOW BATT]"

        print(
            f"[{datetime.now().strftime('%H:%M:%S')}] PKT #{packet_id:<5} | "
            f"{volts:>5.2f}V | {amps:>5.2f}A | {watts:>6.1f}W | {wh:>5.1f}Wh | "
            f"SpdH: {speed_h:>4.1f}mph | GPS: {speed_g:>4.1f}mph | "
            f"Sats: {sats:>2} | RSSI: {rssi:>4}dBm -> {mode_tag}{alerts}"
        )

        # 3. Process through AI ORACLE if available
        if self.ai_oracle and self.live_upload_enabled:
            try:
                frame = TelemetryFrame(
                    timestamp=time.time(),
                    packet_id=packet_id,
                    volts=volts,
                    amps=amps,
                    watts=watts,
                    wh=wh,
                    speed_h=speed_h,
                    speed_g=speed_g,
                    lat=lat,
                    lng=lng,
                    sats=sats,
                    rssi=rssi,
                    snr=snr,
                )

                # Real multi-model weather consensus (falls back to neutral
                # values flagged weather_offline when provider is unreachable)
                ws = self._weather_state_for_oracle()
                weather = WeatherState.from_dict(ws) if ws else WeatherState()

                # Process and get recommendations
                recommendations = self.ai_oracle.process_telemetry(
                    frame,
                    weather=weather,
                    sector=1,  # Would be calculated from oval track geometry
                    current_lap=int(wh / 2.5) if wh > 0 else 0,  # Estimate lap from Wh
                    total_laps=20,
                )

                # Log recommendations as ONE batch insert (was N+1),
                # then broadcast each via realtime path
                for rec in recommendations:
                    print(f"[AI ORACLE][{rec.category}][{rec.priority}] {rec.message}")
                self.ai_oracle.log_recommendations_to_supabase(recommendations)
                for rec in recommendations:
                    self.ai_oracle.broadcast_recommendation(rec)

            except Exception as e:
                print(f"[AI ORACLE] Processing error: {e}")

    def _check_serial_silence(self):
        """Warn loudly when the port is open but delivering nothing —
        the classic 'connected to the wrong COM port' failure."""
        if self._rx_lines == 0 and not self._no_data_warned \
                and time.time() - getattr(self, "_connect_ts", time.time()) > 10:
            self._no_data_warned = True
            port = self.serial_port or "auto-detected"
            print(f"[SERIAL] NO DATA for >10s on {port} — check that this "
                  f"is the Heltec receiver (see port list above), that the "
                  f"receiver is powered, and that firmware is flashed. "
                  f"Override with SERIAL_PORT=<port>.")

    def run(self):
        self._connect_ts = time.time()
        retry_delay = 3
        while self.running:
            if not self.ser or not self.ser.is_open:
                if not self.connect():
                    print(f"[RECONNECT] Retrying serial connection in {retry_delay}s...")
                    time.sleep(retry_delay)
                    retry_delay = min(retry_delay * 2, 30)
                    continue
                retry_delay = 3

            try:
                raw_bytes = self.ser.readline()
                if not raw_bytes:
                    self._check_serial_silence()
                    continue
                self._rx_bytes += len(raw_bytes)
                self._rx_lines += 1
                self._last_rx_line_ts = time.time()
                self._no_data_warned = False
                line = raw_bytes.decode("utf-8", errors="ignore").strip()
                if line:
                    # Echo the first few raw lines verbatim so a wrong
                    # baud rate / wrong protocol is immediately obvious.
                    if len(self._rx_first_lines) < 5:
                        self._rx_first_lines.append(line)
                        print(f"[SERIAL RAW #{len(self._rx_first_lines)}] "
                              f"{line[:160]}")
                    self.process_line(line)
                else:
                    self._check_serial_silence()
            except serial.SerialException as e:
                print(f"[SERIAL DISCONNECTED] {e}. Attempting automatic reconnect...")
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                time.sleep(2)
            except Exception as e:
                print(f"[BRIDGE ERR] Unexpected error: {e}")

    def stop(self):
        print("\n[SHUTDOWN] Closing JC-APEX Telemetry Bridge...")
        self.running = False
        if self.ser and self.ser.is_open:
            self.ser.close()


def main():
    parser = argparse.ArgumentParser(description="JC-APEX Unified Telemetry Bridge v2.1")
    parser.add_argument("--mode", choices=["online", "offline"], default="online", help="Operation mode")
    parser.add_argument("--port", type=str, default=None, help="Explicit serial port (e.g. COM3 or /dev/ttyUSB0)")
    parser.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200)")
    args = parser.parse_args()

    print("=" * 70)
    print("JC-APEX TELEMETRY BRIDGE v2.1 (NON-BLOCKING ASYNC QUEUE)")
    print("=" * 70)
    print(f"Mode: {args.mode.upper()}")
    print(f"Baud Rate: {args.baud}")
    print("=" * 70)

    bridge = UnifiedTelemetryBridge(mode=args.mode, serial_port=args.port, baud_rate=args.baud)

    def sigint_handler(sig, frame):
        bridge.stop()
        sys.exit(0)

    signal.signal(signal.SIGINT, sigint_handler)
    bridge.run()


if __name__ == "__main__":
    main()
