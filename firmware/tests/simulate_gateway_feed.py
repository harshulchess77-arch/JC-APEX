#!/usr/bin/env python3
"""
================================================================================
JC-APEX GATEWAY FEED SIMULATOR & COMPATIBILITY TESTER
================================================================================
Simulates receiver JSON output (including 5 Hz telemetry frames and 1 Hz status
heartbeats) to verify that gateway/run_bridge.py parses all fields without errors.
================================================================================
"""

import sys
import os
import time
import json
import math
import argparse

# Allow importing run_bridge if run from tests dir
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "../../gateway")))

# Provide mock stubs for hardware/network dependencies if not installed in host test environment
from unittest.mock import MagicMock
for mod in ["serial", "serial.tools", "serial.tools.list_ports", "requests", "dotenv"]:
    if mod not in sys.modules:
        try:
            __import__(mod)
        except ImportError:
            sys.modules[mod] = MagicMock()

try:
    from run_bridge import UnifiedTelemetryBridge
    BRIDGE_AVAILABLE = True
except Exception as e:
    print(f"[WARN] Import exception: {e}")
    BRIDGE_AVAILABLE = False


def generate_telemetry_frame(seq, boot_count=1, uptime_base_ms=1000, sim_time_s=0.0):
    """
    Generates realistic Electrathon racing telemetry:
    - 48V nominal battery with throttle sag
    - Acceleration / cruise / braking cycles
    - Hall speed and GPS speed correlation
    - Road Atlanta oval coordinate simulation
    """
    # Simulate oval lap cycle (~45 seconds per lap)
    lap_phase = (sim_time_s % 45.0) / 45.0
    lap_angle = lap_phase * 2.0 * math.pi

    # Speed profile (18 to 32 mph)
    speed_mph = 25.0 + 7.0 * math.sin(lap_angle)
    speed_h = round(max(0.0, speed_mph + 0.1 * math.sin(sim_time_s * 5.0)), 1)
    speed_g = round(max(0.0, speed_mph - 0.2 + 0.1 * math.cos(sim_time_s * 5.0)), 1)

    # Motor current profile: high on acceleration (15-28A), low on straight cruise (8-12A)
    throttle_demand = 0.5 + 0.4 * math.sin(lap_angle)
    amps = round(max(0.0, 8.0 + 20.0 * throttle_demand), 2)

    # Battery voltage sag under load: 52.8V resting, drops ~0.08V per Amp
    volts = round(max(40.0, 52.8 - (0.08 * amps) - (sim_time_s * 0.001)), 2)
    watts = round(volts * amps, 1)

    # Cumulative energy (watt-hours): integral of watts * dt
    wh = round(watts * (sim_time_s / 3600.0), 1)

    # Road Atlanta coordinates approx: 34.1492 N, -83.8164 W
    lat = round(34.149200 + 0.001500 * math.sin(lap_angle), 6)
    lng = round(-83.816400 + 0.002000 * math.cos(lap_angle), 6)

    # LoRa link signal
    rssi = int(-75 - 15 * abs(math.sin(lap_angle * 0.5)))
    snr = round(9.5 - 3.0 * abs(math.sin(lap_angle * 0.5)), 1)

    uptime_ms = int(uptime_base_ms + (sim_time_s * 1000))
    utc_hhmmss = int(time.strftime("%H%M%S00", time.gmtime()))

    # Status flags: bit 0 = GPS_VALID, bit 3 = ZERO_VALID, bit 4 = HALL_VALID
    flags = 0x01 | 0x08 | 0x10
    if volts < 42.0:
        flags |= 0x20  # LOW_VOLTAGE

    # Output dictionary with BOTH legacy keys (for run_bridge / Supabase) AND v3.0 extended keys
    frame = {
        # Legacy keys required by gateway / database
        "id": seq,
        "amps": amps,
        "volts": volts,
        "watts": watts,
        "wh": wh,
        "speed_h": speed_h,
        "speed_g": speed_g,
        "lat": lat,
        "lng": lng,
        "sats": 10 if (flags & 0x01) else 0,
        "rssi": rssi,
        "snr": snr,
        # v3.0 New extended keys
        "seq": seq,
        "boot": boot_count,
        "uptime_ms": uptime_ms,
        "utc": utc_hhmmss,
        "hdop": 1.1,
        "flags": flags,
        "loss_pct": 0.0,
        "rx_ms": int(time.time() * 1000)
    }
    return frame


def generate_heartbeat_frame(seq, ok_count, bad_count=0, link_active=True, last_rx_age_ms=180):
    """
    Generates the 1 Hz status heartbeat emitted by receiver v3.0.
    """
    return {
        "type": "status",
        "link": link_active,
        "last_rx_age_ms": last_rx_age_ms,
        "ok": ok_count,
        "bad": bad_count,
        "loss_pct": 0.0,
        "rssi": -78,
        "snr": 9.2
    }


def run_unit_test():
    """Validates parser ingestion directly against UnifiedTelemetryBridge."""
    print("=" * 60)
    print("Running Gateway Compatibility Self-Test...")
    print("=" * 60)

    if not BRIDGE_AVAILABLE:
        print("[-] UnifiedTelemetryBridge could not be imported from gateway/run_bridge.py")
        return False

    bridge = UnifiedTelemetryBridge(mode="offline")
    initial_last_id = bridge.last_packet_id

    # 1. Feed 10 synthetic telemetry frames
    for i in range(1, 11):
        frame = generate_telemetry_frame(seq=i, sim_time_s=i * 0.2)
        json_line = json.dumps(frame)
        bridge.process_line(json_line)

    assert bridge.last_packet_id == 10, f"Expected last_packet_id=10, got {bridge.last_packet_id}"
    print(f"[+] Successfully processed 10 telemetry frames. Last ID: {bridge.last_packet_id}")

    # 2. Feed 1 Hz Heartbeat line (must NOT crash and must not corrupt last_packet_id)
    hb = generate_heartbeat_frame(seq=10, ok_count=10, link_active=True)
    hb_line = json.dumps(hb)
    bridge.process_line(hb_line)
    assert bridge.last_packet_id == 10, f"Heartbeat corrupted last_packet_id: {bridge.last_packet_id}"
    print("[+] Successfully processed receiver heartbeat status frame without collision.")

    # 3. Clean up test csv and raw log
    bridge.stop()
    if os.path.exists(bridge.csv_backup):
        os.remove(bridge.csv_backup)
        print(f"[+] Cleaned up test CSV: {bridge.csv_backup}")
    if hasattr(bridge, "raw_log_path") and os.path.exists(bridge.raw_log_path):
        os.remove(bridge.raw_log_path)
        print(f"[+] Cleaned up test raw log: {bridge.raw_log_path}")

    print(">>> GATEWAY COMPATIBILITY TEST PASSED CLEANLY <<<")
    return True


def run_stream_simulation(rate_hz=5.0, count=100):
    """Outputs simulated frames to stdout at specified Hz."""
    print(f"[*] Starting live simulated serial feed ({rate_hz} Hz, {count} frames)...", file=sys.stderr)
    dt = 1.0 / rate_hz
    last_hb = time.time()
    ok_count = 0

    for i in range(1, count + 1):
        sim_time = i * dt
        frame = generate_telemetry_frame(seq=i, sim_time_s=sim_time)
        print(json.dumps(frame), flush=True)
        ok_count += 1

        # Emit 1 Hz heartbeat
        now = time.time()
        if now - last_hb >= 1.0:
            hb = generate_heartbeat_frame(seq=i, ok_count=ok_count, link_active=True, last_rx_age_ms=int(dt * 1000))
            print(json.dumps(hb), flush=True)
            last_hb = now

        time.sleep(dt)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="JC-APEX Gateway Feed Simulator")
    parser.add_argument("--test", action="store_true", help="Run automated compatibility verification")
    parser.add_argument("--stream", action="store_true", help="Output live stream to stdout")
    parser.add_argument("--rate", type=float, default=5.0, help="Stream rate in Hz (default: 5.0)")
    parser.add_argument("--count", type=int, default=100, help="Number of frames in stream")
    args = parser.parse_args()

    if args.test or (not args.stream):
        success = run_unit_test()
        if not success:
            sys.exit(1)

    if args.stream:
        run_stream_simulation(rate_hz=args.rate, count=args.count)
