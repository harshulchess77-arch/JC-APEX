#!/usr/bin/env python3
"""
================================================================================
JC-APEX RANGE TEST SERIAL LOG ANALYZER
================================================================================
Analyzes raw serial logs captured from the receiver during track perimeter walks
or range drives at Road Atlanta and Jekyll Island.

Calculates:
- Total runtime and total frames received
- Min, Average, Max RSSI (dBm) and SNR (dB)
- Total sequence gaps and calculated Packet Loss Percentage
- Longest consecutive dropout gap (seconds / packet count)
- RF link budget recommendation (SF7 vs SF8/SF9, TX rate)
================================================================================
"""

import sys
import os
import re
import json
import argparse


def parse_serial_log(filepath):
    if not os.path.exists(filepath):
        print(f"[-] Error: File not found: {filepath}")
        return None

    frames = []
    heartbeats = []
    raw_lines = 0

    with open(filepath, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            raw_lines += 1
            line = line.strip()
            if not line.startswith("{") or not line.endswith("}"):
                continue
            try:
                data = json.loads(line)
            except json.JSONDecodeError:
                continue

            if data.get("type") == "status":
                heartbeats.append(data)
            elif "id" in data or "seq" in data:
                frames.append(data)

    print(f"[*] Parsed {raw_lines} lines -> Found {len(frames)} telemetry frames, {len(heartbeats)} heartbeats.")
    return frames, heartbeats


def analyze_telemetry_capture(frames):
    if not frames:
        print("[-] No valid telemetry frames found in log.")
        return

    seqs = []
    rssis = []
    snrs = []
    volts = []
    speeds = []

    last_seq = None
    last_boot = None
    total_gaps = 0
    longest_gap = 0
    gap_events = []

    for f in frames:
        seq = int(f.get("seq") if f.get("seq") is not None else f.get("id", 0))
        boot = int(f.get("boot", 1))
        rssi = int(f.get("rssi", 0))
        snr = float(f.get("snr", 0.0))
        v = float(f.get("volts", 0.0))
        s = float(f.get("speed_h", 0.0))

        seqs.append(seq)
        if rssi != 0:
            rssis.append(rssi)
        snrs.append(snr)
        volts.append(v)
        speeds.append(s)

        if last_seq is not None:
            if boot == last_boot:
                expected = (last_seq + 1) & 0xFFFF
                if seq > expected:
                    gap = seq - expected
                    total_gaps += gap
                    if gap > longest_gap:
                        longest_gap = gap
                    gap_events.append((last_seq, seq, gap))
            else:
                # Car rebooted
                gap_events.append((last_seq, seq, "REBOOT"))

        last_seq = seq
        last_boot = boot

    total_received = len(frames)
    total_expected = total_received + total_gaps
    loss_pct = (total_gaps * 100.0 / total_expected) if total_expected > 0 else 0.0

    min_rssi = min(rssis) if rssis else 0
    max_rssi = max(rssis) if rssis else 0
    avg_rssi = (sum(rssis) / len(rssis)) if rssis else 0

    min_snr = min(snrs) if snrs else 0.0
    max_snr = max(snrs) if snrs else 0.0
    avg_snr = (sum(snrs) / len(snrs)) if snrs else 0.0

    print("\n" + "=" * 65)
    print("           JC-APEX RANGE TEST PERFORMANCE SUMMARY            ")
    print("=" * 65)
    print(f"Total Packets Received : {total_received}")
    print(f"Total Packets Dropped  : {total_gaps}")
    print(f"Overall Packet Loss    : {loss_pct:.2f} %")
    print(f"Longest Dropout Gap    : {longest_gap} packets (~{longest_gap * 0.2:.1f} s at 5 Hz)")
    print("-" * 65)
    print("RF LINK SIGNAL QUALITY (SX1262 915 MHz):")
    print(f"  RSSI (dBm)  : Min = {min_rssi:>4} dBm | Avg = {avg_rssi:>5.1f} dBm | Max = {max_rssi:>4} dBm")
    print(f"  SNR  (dB)   : Min = {min_snr:>5.1f} dB  | Avg = {avg_snr:>5.1f} dB  | Max = {max_snr:>5.1f} dB")
    print("=" * 65)

    # Tactical Recommendation
    print("\n[TACTICAL RF RECOMMENDATION FOR RACE DAY]")
    if loss_pct < 2.0 and min_rssi > -110 and min_snr > -2.0:
        print("  -> EXCELLENT LINK: Stay on SF7 @ 5 Hz.")
        print("     Airtime: 82.2 ms, Duty Cycle: 41.1%. Maximum temporal resolution.")
    elif loss_pct < 8.0 and min_rssi > -118:
        print("  -> ACCEPTABLE LINK: SF7 @ 5 Hz is usable, or test SF8 @ 3 Hz.")
        print("     If blind spots exist at track turnaround, SF8 will gain +2.5 dB link margin.")
    else:
        print("  -> WEAK LINK / HIGH PACKET LOSS DETECTED:")
        print("     Switch firmware config to SF8 or SF9:")
        print("     * SF8: set LORA_SPREADING_FACTOR=8, TELEMETRY_RATE_HZ=3 (Airtime ~158 ms)")
        print("     * SF9: set LORA_SPREADING_FACTOR=9, TELEMETRY_RATE_HZ=2 (Airtime ~290 ms)")
        print("     Also inspect SMA antenna connection, polarization (keep vertical), and car mounting height.")
    print("=" * 65 + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Analyze JC-APEX Range Test Serial Capture")
    parser.add_argument("logfile", help="Path to raw serial log file or session CSV")
    args = parser.parse_args()

    frames, heartbeats = parse_serial_log(args.logfile)
    if frames:
        analyze_telemetry_capture(frames)

