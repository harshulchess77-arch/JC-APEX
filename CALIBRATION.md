# JC-APEX Telemetry System — Calibration Specification & Paddock Guide

**Project**: JC-APEX Electrathon Telemetry System  
**Hardware Status**: **FROZEN HARDWARE** (Zero hardware/wiring modifications permitted)  
**Target Hardware**: Heltec WiFi LoRa 32 V3 (ESP32-S3FN8 + SX1262)  
**Firmware Version**: `v3.0-rc1`  

---

## 1. Physical Sensor Limits & Error Mechanisms (Frozen Hardware S1)

Because the hardware is frozen for the race, all precision improvements are achieved purely in software by modeling and compensating for the physical limitations of the existing circuits.

### 1.1 Voltage Divider (820kΩ / 47kΩ into GPIO19 / ADC2_CH8)
- **Nominal Divider Multiplier**:  
  $$\text{Multiplier} = \frac{820\text{k}\Omega + 47\text{k}\Omega}{47\text{k}\Omega} = \frac{867}{47} \approx 18.4468$$
- **Thevenin Source Impedance**:  
  $$Z_{source} = 820\text{k}\Omega \parallel 47\text{k}\Omega = \frac{820 \times 47}{820 + 47} \approx 44.45\text{ k}\Omega$$
- **Physical Error Mechanisms**:
  1. **Sample-and-Hold Charge Kick**: The ESP32-S3 internal ADC sampling capacitor ($C_{sample} \approx 10\text{--}12\text{ pF}$) connects to the pin during the sampling window. With a high source impedance ($44.4\text{ k}\Omega$) and no external filtering capacitor, the charge transfer causes a sharp momentary voltage dip of **45 mV to 75 mV** at the pin, introducing a systematic underestimation of **0.8 V to 1.4 V** in pack voltage if read without adequate settling.
  2. **Nonlinearity near Range Ends**: ESP32-S3 ADC at 11 dB attenuation exhibits an S-curve with notable integral nonlinearity (INL) above $2.5\text{ V}$.
  3. **Full-Scale Clipping Boundary**: At 11 dB attenuation, the ESP32-S3 ADC linear region terminates between **2.90 V and 3.05 V**, saturating completely at ~3.10 V.
     $$\text{Pack Clipping Threshold} = 2.92\text{ V} \times 18.4468 \approx 53.86\text{ V}$$
     A fully charged 48V pack (16S LiFePO4 at 57.6V or 14S Li-ion at 58.8V) will saturate the pin ADC.

> [!WARNING]
> **Voltage Saturation Alert**: When the battery pack exceeds ~54.0 V, the ADC saturates at full scale. The v3.0 firmware detects pin voltages $\ge 2.92\text{ V}$ and automatically sets `JCAPEX_FLAG_VOLT_CLIPPED` (`0x02`), flags `[CLIP]` on the OLED and Web UI, and suppresses voltage-derived SoC estimation. Telemetry recorded during clipping represents a physical lower bound.

### 1.2 Current Sensor (WCS1600 via 10kΩ / 18kΩ Divider into GPIO1 / ADC1_CH0)
- **Sensor Nominal Sensitivity**: $22\text{ mV/A}$ (ratiometric from $5\text{V}$ supply).
- **Divider to ADC Pin**: $18\text{k}\Omega / (10\text{k}\Omega + 18\text{k}\Omega) = 18/28 \approx 0.64286$.
- **Effective Pin Sensitivity**:  
  $$S_{pin} = 22.0\text{ mV/A} \times \frac{18}{28} \approx 14.143\text{ mV/A}$$
- **Zero-Current Nominal Pin Voltage**:  
  $$V_{zero\_pin} = 2.50\text{ V} \times \frac{18}{28} \approx 1.6071\text{ V}$$
- **Resolution & Noise Floor**:  
  - 12-bit ADC over 3.1V full-scale provides $\approx 0.757\text{ mV/count}$.
  - Resolution: $0.757\text{ mV} / 14.143\text{ mV/A} \approx 53.5\text{ mA/count}$.
  - Sensor thermal noise floor: $\approx 150\text{--}250\text{ mA RMS}$.
- **GPIO37 ADC_Ctrl Isolation**:  
  On the Heltec V3, GPIO37 controls a P-MOSFET connecting an onboard LiPo battery divider to GPIO1. The firmware explicitly sets `pinMode(37, OUTPUT); digitalWrite(37, HIGH);` to keep this FET completely disabled and prevent leakage into the current sensor.

---

## 2. Locked Sampling Architecture (S2)

Systematic errors change if sampling schedules vary. Firmware v3.0 locks the ADC sampling schedule into a dedicated high-priority Core 0 FreeRTOS task:

```
[Core 0 Sampling Task @ 500 Hz]
    │
    ├── Channel 1: GPIO 19 (ADC2_CH8 - Voltage)
    │     ├── 50 µs Pre-sampling Settling Delay
    │     ├── Discard 2 Conversions (Clears S&H charge kick)
    │     ├── Read Raw Pin ADC
    │     └── 3-Point Median Filter
    │
    ├── Channel 2: GPIO 1 (ADC1_CH0 - Current)
    │     ├── 50 µs Settling Delay
    │     ├── Discard 2 Conversions
    │     ├── Read Raw Pin ADC
    │     └── 3-Point Median Filter
    │
    ├── Trapezoidal Numerical Integration:
    │     dE = ((V_prev * I_prev + V_curr * I_curr) / 2) * dt
    │     Wh_total += dE
    │     Ah_total += ((I_prev + I_curr) / 2) * dt
    │
    └── Export to Thread-Safe Snapshot Buffer
```

**Sampling Config Version**: `JCAPEX_SAMPLING_CFG_VERSION = 1`. Any calibration table loaded from NVS must match this version or it is rejected with a fallback to safe linear defaults.

---

## 3. Piecewise Linear Calibration Tables (S3)

To eliminate ESP32-S3 ADC transfer curvature without altering hardware, the firmware implements piecewise linear interpolation with slope-bounded extrapolation:

### 3.1 Table Data Structure (`jcapex_protocol.h`)
```cpp
typedef struct {
    uint8_t  sampling_cfg_ver; // Must match JCAPEX_SAMPLING_CFG_VERSION
    uint8_t  cal_id;           // Monotonic calibration revision
    uint8_t  point_count;      // 2 to 10 calibration points
    uint8_t  reserved;
    float    default_slope;    // Fallback slope if table corrupt
    struct {
        float raw_mv;          // Measured ADC pin millivolts
        float true_val;        // Reference value (Pack Volts or Amps)
    } points[10];
    uint16_t crc16;            // CRC16-CCITT integrity checksum
} JCApexCalTable;
```

### 3.2 Interpolation Algorithm
For any input pin millivolts $x$:
1. If $x \le x_0$ (below lowest calibrated point), extrapolate using the first interval's slope:
   $$y = y_0 + \frac{y_1 - y_0}{x_1 - x_0} (x - x_0)$$
2. If $x \ge x_{n-1}$ (above highest calibrated point), extrapolate using the final interval's slope:
   $$y = y_{n-1} + \frac{y_{n-1} - y_{n-2}}{x_{n-1} - x_{n-2}} (x - x_{n-1})$$
3. Inside interval $[x_i, x_{i+1}]$:
   $$y = y_i + \frac{y_{i+1} - y_i}{x_{i+1} - x_i} (x - x_i)$$

---

## 4. Interactive Serial Calibration Commands

Connect the Transmitter to a laptop at **115200 baud** to access the calibration interface:

| Command | Arguments | Description | Example |
|---|---|---|---|
| `ZERO` | *none* | Captures 0A resting current baseline. Refuses if raw signal deviates $\ge 60\text{ mV}$ from plausible 0A. | `ZERO` |
| `CAL_V` | `<true_v>` | Calibrates pack voltage against a DMM reading. | `CAL_V 51.85` |
| `CAL_I` | `<true_a>` | Calibrates current sensor against a DC clamp meter reading. | `CAL_I 20.40` |
| `RESET_WH` | *none* | Explicitly resets accumulated Wh, Ah, and odometer to 0. | `RESET_WH` |
| `DIAG` | *none* | Toggles A/B diagnostic mode (prints NEW vs OLD algorithm side-by-side). | `DIAG` |
| `STATUS` | *none* | Dumps memory state, calibration table, and battery metrics. | `STATUS` |
| `REBOOT` | *none* | Software restart. | `REBOOT` |

---

## 5. Paddock Quick-Calibration Protocol (5 Minutes Before Race)

Execute this procedure in the paddock before grid alignment:

```mermaid
flowchart TD
    A["1. Motor Contactor OPEN (0.00A Load)"] --> B["2. Send 'ZERO' via Serial (or hold PRG button 3s)"]
    B --> C{"Zero Status OK?"}
    C -->|Yes| D["OLED displays CURRENT ZEROED OK"]
    C -->|Rejected| E["Warning: Check contactor / parasitic load"]
    D --> F["3. Measure Pack Terminals with Calibrated DMM"]
    F --> G["4. Send 'CAL_V <measured_v>' e.g. CAL_V 52.10"]
    G --> H["5. Verify OLED Voltage matches DMM within 0.1V"]
    H --> I["6. Push Car 10 Meters along marked line"]
    I --> J["7. Verify Odometer reads 10.0m +/- 0.2m"]
    J --> K["8. Send 'RESET_WH' -> Telemetry clean for race start"]
```

---

## 6. Post-Race Data Reprocessing Toolchain (T1 Traceability)

Because every telemetry frame records raw pin millivolts (`raw_v_mv`, `raw_i_mv`), zero offset (`zero_offset_mv`), and microsecond timestamps (`t_start_us`, `t_end_us`), data can be re-calibrated post-race:

```bash
# Reprocess raw serial logs using an updated calibration table:
python gateway/reprocess_telemetry.py \
    --raw sessions/raw_serial_SES_20261110_195949.log \
    --cal firmware/tests/calibration_race_day.json \
    --out sessions/reprocessed_race_data.csv
```

The script re-evaluates piecewise linear curves, executes double-precision trapezoidal energy integration, computes clipping bounds, and outputs corrected physical CSVs.

