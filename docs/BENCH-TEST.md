# JC-APEX Telemetry System — Bench Test Procedure & Checklist

**Target**: Heltec WiFi LoRa 32 (V3) Nodes (Transmitter on Car, Receiver at Pit)  
**Firmware**: `v3.0-rc1`  
**Required Equipment**:
- Calibrated Digital Multimeter (DMM, DC Volts)
- DC Current Clamp Meter (Hall-effect type capable of 0–50A DC)
- Benchtop DC Power Supply (or 48V battery pack with current limiting fuse)
- USB-C cables (2x) and Host Laptop running Python Gateway
- Handheld magnet or wheel hub with magnet installed
- Ruler / tape measure (10-meter line on flat ground)

---

## ⚠️ Pre-Power Safety Gate (DO NOT SKIP)

- [ ] **ANTENNA CHECK**: Both nodes MUST have a 915 MHz antenna attached to their SMA / IPEX connectors.  
  *Failure condition*: Powering on or transmitting without an antenna will permanently destroy the SX1262 Power Amplifier (PA).

---

## Step-by-Step Verification Checklist

### Step 1: Receiver Power-On & LoRa Initialization
1. Connect the Receiver (Pit node) to the laptop via USB-C.
2. Open Serial Monitor at **115200 baud** (or launch `python gateway/run_bridge.py`).
3. **Expected Serial Output**:
   ```json
   {"info":"JC_APEX_RECEIVER_BOOTING","version":"v3.0-rc1"}
   {"info":"LORA_RECEIVER_READY","freq":915.0,"bw":125.0,"sf":7}
   {"type":"status","link":false,"last_rx_age_ms":0,"ok":0,"bad":0,"loss_pct":0.0,"rssi":0,"snr":0.0}
   ```
4. **Expected OLED Output**:
   - Splash screen: `JC-APEX PIT RECEIVER` / `Firmware v3.0 Race` / `Waiting for Car TX...`
   - After 2.5s: `PIT MONITOR` / `SIGNAL LOST` / `Awaiting first TX...`
5. **Pass Criteria**: Status heartbeats emit every 1.0s; no reboot loops or fatal errors.

---

### Step 2: Transmitter Power-On & Boot Diagnostics
1. Connect the Transmitter node to USB or 5V bench power (keep tractive battery disconnected initially).
2. Open Serial Monitor at **115200 baud**.
3. **Expected Serial Output**:
   ```
   ========================================================
      JC-APEX ELECTRATHON TELEMETRY TRANSMITTER (v3.0)     
   ========================================================
   [NVS] Loaded Boot #1 | Reset: POWER_ON | Restored Wh: 0.0 Wh | Zero Baseline: 2.5000V (Default)
   [ADC HEADROOM ANALYSIS]
     Divider: 820k / 47k (Nominal Multiplier: 18.4468)
     ESP32-S3 Pin Saturation: 2.90 V -> Max Measurable Pack: 53.50 V
   [LORA OK] SX1262 915MHz LoRa Transmitter Ready.
   ================= JC-APEX TRANSMITTER STATUS =================
   ...
   ```
4. **Expected OLED Output**:
   - Page 1 shows `TX #1 | SAT:0 [WAIT]`
   - Voltage: `0.0V`, Current: `0.00A`, Power: `0 W`
   - Status tag: `[ZERO?]` indicating zero baseline is uncalibrated.
5. **Pass Criteria**: Hardware watchdog armed; LoRa ready; OLED responds.

---

### Step 3: Current Sensor Zeroing (`ZERO` Command & PRG Long-Press)
1. Verify tractive motor is completely **OFF** (0.00A load).
2. In the Transmitter Serial Monitor, send:
   ```text
   ZERO
   ```
   *Alternative without PC*: Press and hold the onboard **PRG button (GPIO 0)** for **3 seconds**.
3. **Expected Serial Output**:
   ```text
   [CAL] Sampling current sensor 0A baseline (motor MUST be OFF)...
   [CAL OK] New Zero Baseline = 2.4982 V (GPIO 1 Pin = 1.6059 V) Saved.
   ```
4. **Expected OLED Output**:
   - Modal banner displays: `CURRENT ZEROED OK | Baseline: 2.4982 V | Saved to NVS Flash`
   - `[ZERO?]` warning banner disappears from Page 1.
5. **Sanity Rejection Test (Reboot Under Load Simulation)**:
   - Apply a small 2A–5A load across the sensor (or inject 1.8V to GPIO 1).
   - Send `ZERO` again.
   - **Expected Output**:
     ```text
     [CAL ERR] Refused ZERO: Raw sensor deviates from plausible 0A baseline!
     [CAL ERR] Ensure motor load is 0A before zeroing. Saved baseline retained.
     ```
6. **Pass Criteria**: Baseline updates only when motor is off; persists across reboot.

---

### Step 4: Voltage Calibration with Multimeter (`V=<volts>`)
1. Connect the 48V tractive battery pack (or bench supply set to ~52.00V).
2. Measure the pack terminals with a calibrated DMM (e.g. DMM reads `52.40 V`).
3. In Transmitter Serial Monitor, send:
   ```text
   V=52.40
   ```
4. **Expected Serial Output**:
   ```text
   [CAL SAVED] V_mult=18.4215 (True=52.40V, Pin=2.8445V)
   ```
5. Check Transmitter OLED Page 1: Volts displays `52.4V`.
6. Check Receiver OLED: Volts displays `52.4V`.
7. **Pass Criteria**: Telemetry volts matches DMM within $\pm 0.1\text{V}$.

---

### Step 5: Current Calibration with Clamp Meter (`I=<amps>`)
1. Place a Hall-effect DC clamp meter around the tractive positive motor wire.
2. Spin the motor under brake/load until clamp meter reads a steady current (e.g. `12.50 A`).
3. Send to Transmitter:
   ```text
   I=12.50
   ```
4. **Expected Serial Output**:
   ```text
   [CAL SAVED] Sensitivity=22.140 mV/A (True=12.50A, Delta=276.7 mV)
   ```
5. **Pass Criteria**: Transmitter and Receiver display `12.5A` and calculated Watts ($52.4 \times 12.5 \approx 655\text{W}$) within $\pm 2\%$.

---

### Step 6: Hall Wheel Speed & Circumference Calibration (`SET_WHEEL=`)
1. Mark a 10.0-meter straight line on flat pavement.
2. Align tire valve / magnet with start line.
3. Roll the car forward exactly 10.0 meters while counting wheel revolutions.
   - Example: 6.45 revolutions in 10.0 m $\implies$ Circumference = $10.0 / 6.45 = 1.550\text{ meters}$.
4. Send to Transmitter:
   ```text
   SET_WHEEL=1.550
   SET_PULSES=1
   ```
5. Spin the wheel by hand:
   - Verify Hall speed increases smoothly on Transmitter and Receiver displays.
   - Stop spinning: verify speed decays smoothly to `0.0 mph` within 2.5s.
6. **Pass Criteria**: Hall speed registers cleanly; zero-decay functions.

---

### Step 7: GPS Outdoor Lock Test
1. Move the car outdoors with clear sky view.
2. Observe Transmitter Serial or OLED Page 1:
   - Initial: `SAT:0 [WAIT]`
   - Within 45–90s: Satellites $\ge 6$, status transitions to `[LOCK]`.
   - GPS Speed reads `0.0 mph` stationary; increments when walking the car.
3. Receiver output stream includes valid lat/long (e.g. `34.149200, -83.816400`).
4. **Pass Criteria**: `flags` bit 0 (`JCAPEX_FLAG_GPS_VALID`) is set; coordinates match physical location.

---

### Step 8: Cumulative Energy Integration & Brownout Recovery Test
1. Run motor at 10A for 60 seconds (accumulates $\approx 52V \times 10A \times (60/3600) \approx 8.7\text{ Wh}$).
2. Verify OLED shows `9Wh`.
3. Simulate sudden brownout: **Unplug power to the Transmitter MCU abruptly without warning.**
4. Wait 5 seconds, then plug Transmitter power back in.
5. Observe Transmitter serial boot log:
   ```text
   [NVS] Loaded Boot #2 | Reset: BROWNOUT (or POWER_ON) | Restored Wh: 8.7 Wh
   ```
6. **Pass Criteria**: Cumulative Wh is restored; does not reset to 0; boot counter increments.
7. Send `RESET_WH` to verify intentional clear:
   ```text
   [ENERGY RESET] Cumulative Wh reset to 0.0 Wh in NVS.
   ```

---

### Step 9: Link Loss & Self-Healing Verification
1. Power OFF the Transmitter (or disconnect its power).
2. On Receiver OLED:
   - Within 2.5s, screen transitions to `SIGNAL LOST`.
   - `Age: Xs` increments every second.
   - Last known volts, amps, and Wh remain visible for pit crew reference.
3. In Gateway console:
   - Heartbeats continue every 1.0s:
     ```json
     {"type":"status","link":false,"last_rx_age_ms":3500,"ok":342,"bad":0,"loss_pct":0.0,"rssi":0,"snr":0.0}
     ```
4. Power Transmitter back ON:
   - Within 200 ms, Receiver recovers instantly, resumes displaying live telemetry, and clears `SIGNAL LOST`.
5. **Pass Criteria**: Zero lockup; instant automatic link restoration.

---

### Step 10: Simulated Race Mode Test (`SIM`)
1. With car Transmitter powered OFF, connect Receiver to laptop.
2. In Receiver Serial Monitor, send:
   ```text
   SIM
   ```
3. **Expected Output**: 5 Hz JSON stream of realistic race telemetry and 1 Hz status heartbeats.
4. Launch `python gateway/run_bridge.py`:
   - Verify terminal prints: `PKT #... | 51.34V | 18.22A | 935.4W | ... -> [LIVE]`
   - Verify web dashboard shows live gauges moving, circuit map tracking oval laps, and AI Oracle recommendations.
5. In Receiver Serial Monitor, send:
   ```text
   SIM_OFF
   ```
6. **Pass Criteria**: Gateway and Web UI fully functional without physical vehicle.

