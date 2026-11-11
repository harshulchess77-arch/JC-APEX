# JC-APEX Telemetry System — Track Range Testing Protocol

**Venues**: 
1. **Michelin Raceway Road Atlanta** (Braselton, GA — rolling elevation, steel guardrails)
2. **Jekyll Island Airport Circuit** (Jekyll Island, GA — flat coastal asphalt, line-of-sight)

**Goal**: Validate RF link margin across 100% of the racing circuit, identify track dead-zones, and select the optimal Spreading Factor (**SF7 vs SF8/SF9**) and transmission rate (**5 Hz vs 2–3 Hz**) before the 48-hour race deadline.

---

## 1. Physical Antenna & Mounting Setup

1. **Antenna Polarization**:
   - Both Transmitter (car) and Receiver (pit) antennas **MUST be oriented strictly vertically**. Cross-polarization (one vertical, one horizontal) causes an immediate **20 to 30 dB link attenuation**, cutting range by 70%.
2. **Car Antenna Placement**:
   - Mount the car antenna on the highest point possible (e.g. roll bar or aerodynamic tail fin).
   - Keep the antenna at least 15 cm away from carbon fiber panels or aluminum chassis tubing to prevent detuning.
3. **Pit Receiver Placement**:
   - Place the pit receiver on a stand or pit-cart roof at least 1.5–2.0 meters above ground level. Ground-level placement introduces Fresnel zone obstruction and grass attenuation.

---

## 2. Test Execution Procedure

### Step A: Bench Line-of-Sight Baseline (0 meters)
1. Turn on Transmitter in the paddock.
2. Verify Receiver console shows:
   - RSSI between `-45 dBm` and `-60 dBm`
   - SNR between `+8.0 dB` and `+12.0 dB`
   - Packet Loss: `0.0%`

### Step B: Track Perimeter Survey (Walking or Chase-Car Drive)
1. Leave the Pit Receiver logging on a laptop running:
   ```bash
   python gateway/run_bridge.py
   ```
   *(All incoming packets and timestamps are automatically saved to `sessions/session_SES_*.csv`)*.
2. Carry the active Transmitter around the entire perimeter of the track at walking speed (~3–4 mph) or in a chase golf cart (~15 mph).
3. Pause for 30 seconds at key tactical track sectors:
   - **Road Atlanta**:
     - Pit straight (direct line of sight)
     - Turn 1 uphill crest
     - Turn 5 complex (behind earth berms)
     - Turn 10a/10b downhill approach
     - Back straight (maximum distance from pit)
   - **Jekyll Island**:
     - Main runway straight
     - Far turnaround apron
     - Tree-line shadowed sectors
4. Watch the Transmitter OLED Page 1 or Page 2 to verify:
   - Sequence numbers increment continuously
   - `TX` count increments with zero timeouts (`T/O: 0`)

### Step C: Log Analysis
1. Stop the session on the laptop.
2. Run the automated JC-APEX Range Log Analyzer:
   ```bash
   python firmware/tests/analyze_range_log.py sessions/session_SES_<timestamp>.csv
   ```

---

## 3. Decision Matrix: Selecting SF7 vs SF8 vs SF9

The SX1262 LoRa receiver sensitivity and airtime depend directly on Spreading Factor:

| Parameter | SF7 (Default) | SF8 | SF9 |
| :--- | :--- | :--- | :--- |
| **RF Sensitivity (BW 125 kHz)** | **-124 dBm** | **-127 dBm** (+3 dB margin) | **-130 dBm** (+6 dB margin) |
| **SNR Limit for Demodulation** | **-7.5 dB** | **-10.0 dB** | **-12.5 dB** |
| **Packet Airtime (40 Bytes)** | **82.2 ms** | **158.2 ms** | **289.8 ms** |
| **Max Recommended TX Rate** | **5 Hz** (200 ms cadence) | **3 Hz** (333 ms cadence) | **2 Hz** (500 ms cadence) |
| **Channel Duty Cycle** | **41.1%** | **47.5%** | **57.9%** |

### Decision Rules:
1. **Choose SF7 @ 5 Hz IF**:
   - Minimum RSSI across the furthest track corner $> -110\text{ dBm}$.
   - Minimum SNR $> -2.0\text{ dB}$.
   - Packet loss $< 2.0\%$.
   - *Advantage*: Maximum temporal resolution (5 updates per second) for rapid driver throttle/regen reaction.
2. **Switch to SF8 @ 3 Hz IF**:
   - Furthest corner experiences RSSI between $-110\text{ dBm}$ and $-118\text{ dBm}$, or brief sequence gaps occur around blind hills (e.g. Road Atlanta Turn 5).
   - Gain: $+3\text{ dB}$ link margin (doubles RF penetration through trees/berms).
3. **Switch to SF9 @ 2 Hz IF**:
   - Packet dropouts exceed $10\%$ at track extremes.
   - Gain: $+6\text{ dB}$ link margin over SF7.

### How to Reconfigure Spreading Factor in Firmware
Both sketches are designed to be reconfigured in seconds in `config.h`:

1. Open `firmware/transmitter/config.h`:
   ```c
   #define LORA_SPREADING_FACTOR   8     // Change from 7 to 8 or 9
   #define TELEMETRY_RATE_HZ       3     // Change from 5 to 3 (for SF8) or 2 (for SF9)
   ```
2. Open `firmware/receiver/config.h`:
   ```c
   #define LORA_SPREADING_FACTOR   8     // Must match transmitter
   ```
3. Re-flash both boards.

