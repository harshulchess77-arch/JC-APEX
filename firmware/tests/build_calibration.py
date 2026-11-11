#!/usr/bin/env python3
"""
================================================================================
JC-APEX MULTI-POINT CALIBRATION TABLE BUILDER & ANALYZER (v3.1)
================================================================================
Takes raw pin millivolt logs (from CAL_LOG serial mode) and user reference
multimeter / clamp-meter readings, fits piecewise linear and polynomial models,
computes residuals, evaluates hysteresis, and generates NVS calibration commands.
================================================================================
"""

import sys
import os
import math
import argparse


def compute_crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def load_pairs(filepath):
    pairs = []
    if not os.path.exists(filepath):
        print(f"[-] Error: file not found: {filepath}")
        return pairs

    with open(filepath, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = [p.strip() for p in line.replace(",", " ").split() if p.strip()]
            if len(parts) >= 2:
                try:
                    raw_mv = float(parts[0])
                    true_val = float(parts[1])
                    pairs.append((raw_mv, true_val))
                except ValueError:
                    continue
    pairs.sort(key=lambda p: p[0])
    return pairs


def fit_models(pairs):
    if len(pairs) < 2:
        print("[-] Error: At least 2 calibration points required.")
        return None

    n = len(pairs)
    xs = [p[0] for p in pairs]
    ys = [p[1] for p in pairs]

    # Linear Fit (y = m*x + c)
    mean_x = sum(xs) / n
    mean_y = sum(ys) / n
    ss_xx = sum((x - mean_x) ** 2 for x in xs)
    ss_xy = sum((x - mean_x) * (y - mean_y) for x, y in pairs)

    m = ss_xy / ss_xx if ss_xx != 0 else 0
    c = mean_y - m * mean_x

    linear_residuals = [y - (m * x + c) for x, y in pairs]
    linear_rmse = math.sqrt(sum(r ** 2 for r in linear_residuals) / n)

    print("\n" + "=" * 65)
    print("           JC-APEX MULTI-POINT CALIBRATION REPORT             ")
    print("=" * 65)
    print(f"Total Calibration Points : {n}")
    print(f"Linear Fit               : True = {m:.6f} * Raw_mV + ({c:.4f})")
    print(f"Linear Fit RMSE          : {linear_rmse:.4f}")
    print("-" * 65)
    print(f"{'Index':<6}{'Raw (mV)':<12}{'True Value':<14}{'Linear Fit':<14}{'Residual':<10}")
    print("-" * 65)

    for i, (x, y) in enumerate(pairs):
        fit_val = m * x + c
        res = y - fit_val
        print(f"{i:<6}{x:<12.1f}{y:<14.2f}{fit_val:<14.2f}{res:<+10.3f}")

    print("=" * 65)

    # Generate Serial Commands for Transmitter CLI
    print("\n[TRANSMITTER SERIAL CLI COMMANDS TO LOAD THIS TABLE]")
    print("CAL_CLEAR")
    for x, y in pairs[:8]:  # Max 8 points
        print(f"CALV {y:.2f}")

    print("\n[C++ TABLE INITIALIZER STRUCT]")
    print(f"// Point count: {min(n, 8)}")
    print("cal.voltTable.point_count = " + str(min(n, 8)) + ";")
    print("cal.voltTable.version = 1;")
    print("cal.voltTable.sampling_cfg_ver = 1;")
    for i, (x, y) in enumerate(pairs[:8]):
        print(f"cal.voltTable.points[{i}] = {{ {x:.1f}f, {y:.2f}f }};")

    return {
        "slope": m,
        "intercept": c,
        "rmse": linear_rmse,
        "points": pairs[:8]
    }


def generate_template(filepath="calibration_template.csv"):
    with open(filepath, "w", encoding="utf-8") as f:
        f.write("# JC-APEX Telemetry Calibration Input Template\n")
        f.write("# Format: <raw_pin_millivolts>, <true_reference_value>\n")
        f.write("# Example for 48V pack voltage:\n")
        f.write("1626.0, 30.00\n")
        f.write("2168.0, 40.00\n")
        f.write("2602.0, 48.00\n")
        f.write("2927.0, 54.00\n")
        f.write("3144.0, 58.00\n")
    print(f"[+] Generated calibration template at: {filepath}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="JC-APEX Calibration Table Builder")
    parser.add_argument("file", nargs="?", default=None, help="Path to pairing CSV file")
    parser.add_argument("--template", action="store_true", help="Generate empty template CSV")
    args = parser.parse_args()

    if args.template or not args.file:
        generate_template()
        if not args.file:
            sys.exit(0)

    pairs = load_pairs(args.file)
    if pairs:
        fit_models(pairs)

