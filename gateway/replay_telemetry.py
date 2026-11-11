#!/usr/bin/env python3
"""
===============================================================================
JC-APEX TELEMETRY REPLAY UTILITY
===============================================================================
Replays recorded raw serial logs or session CSV files in real-time or at
accelerated playback speeds (1x, 2x, 5x, 10x, or max).

Useful for bench testing pit displays, web dashboard replay, and validating
gateway processing without physical RF hardware.

Usage:
  python replay_telemetry.py --file sessions/raw_serial_SES_xxx.log --speed 1.0
  python replay_telemetry.py --file sessions/session_SES_xxx.csv --speed 5.0
  python replay_telemetry.py --test
===============================================================================
"""

import sys
import os
import time
import json
import argparse


def replay_file(filepath, speed=1.0, max_frames=None, loop=False):
    if not os.path.exists(filepath):
        print(f"[!] Error: File not found: {filepath}")
        return False

    print(f"[*] Replaying '{filepath}' at {speed:.1f}x speed...")
    frame_count = 0

    while True:
        with open(filepath, "r", encoding="utf-8", errors="replace") as f:
            last_timestamp = None

            for line in f:
                line = line.strip()
                if not line:
                    continue

                json_str = None
                # Check format: ISO timestamp prefixed or raw JSON
                if line.startswith("20") and ",{" in line:
                    _, json_part = line.split(",{", 1)
                    json_str = "{" + json_part
                elif line.startswith("{"):
                    json_str = line
                elif line.startswith("timestamp,id,") or line.startswith("seq,id,"):
                    # Header row in CSV
                    continue
                else:
                    # Generic CSV data row -> synthesize minimal JSON
                    parts = line.split(",")
                    if len(parts) >= 12:
                        json_str = json.dumps({
                            "id": parts[1],
                            "volts": parts[2],
                            "amps": parts[3],
                            "watts": parts[4],
                            "wh": parts[5],
                            "speed_h": parts[6],
                            "speed_g": parts[7],
                            "lat": parts[8],
                            "lng": parts[9],
                            "sats": parts[10],
                            "rssi": parts[11],
                        })

                if json_str:
                    # Emit line
                    sys.stdout.write(json_str + "\n")
                    sys.stdout.flush()
                    frame_count += 1

                    if speed > 0:
                        delay_s = 0.2 / speed  # Nominal 5 Hz delay
                        time.sleep(delay_s)

                    if max_frames and frame_count >= max_frames:
                        print(f"\n[+] Replay reached maximum frame count ({max_frames}).")
                        return True

        if not loop:
            break

    print(f"\n[+] Replay complete. Total frames emitted: {frame_count}")
    return True


def run_self_test():
    print("=" * 60)
    print("RUNNING REPLAY ENGINE SELF-TEST")
    print("=" * 60)

    # Create temporary mini-log
    temp_path = "temp_replay_test.log"
    with open(temp_path, "w", encoding="utf-8") as f:
        for i in range(5):
            f.write(f"2026-11-10T19:00:0{i}Z,{{\"id\":{i+1},\"volts\":51.2,\"amps\":18.5}}\n")

    success = replay_file(temp_path, speed=20.0, max_frames=5)
    if os.path.exists(temp_path):
        os.remove(temp_path)

    assert success, "Replay failed on temporary log"
    print(">>> REPLAY ENGINE SELF-TEST PASSED CLEANLY <<<")
    return True


def main():
    parser = argparse.ArgumentParser(description="JC-APEX Telemetry Replayer")
    parser.add_argument("--file", help="Path to raw serial log or session CSV")
    parser.add_argument("--speed", type=float, default=1.0, help="Playback speed multiplier (e.g. 1.0, 2.0, 5.0, 0 for max)")
    parser.add_argument("--max", type=int, default=None, help="Maximum number of frames to emit")
    parser.add_argument("--loop", action="store_true", help="Loop playback continuously")
    parser.add_argument("--test", action="store_true", help="Run offline self-test and exit")

    args = parser.parse_args()

    if args.test:
        success = run_self_test()
        sys.exit(0 if success else 1)

    if not args.file:
        print("[!] Error: --file is required (or use --test).")
        parser.print_help()
        sys.exit(1)

    replay_file(args.file, speed=args.speed, max_frames=args.max, loop=args.loop)


if __name__ == "__main__":
    main()

