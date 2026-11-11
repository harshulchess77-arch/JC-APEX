# JC-APEX Electrathon Telemetry Firmware (v3.0)

Clean, race-ready rebuild of both the on-car Transmitter (TX) and pit-lane Receiver (RX) firmwares for the **JC-APEX Electrathon America Telemetry System**.

- **Repository**: [harshulchess77-arch/JC-APEX](https://github.com/harshulchess77-arch/JC-APEX)
- **Target Hardware**: Heltec WiFi LoRa 32 (V3) [ESP32-S3FN8 + Semtech SX1262]
- **Onboard Display**: 0.96" SSD1306 128x64 OLED (I2C fast-mode at 400 kHz)
- **RF Subsystem**: Semtech SX1262 at 915.0 MHz (BW 125 kHz, SF7, CR 4/5, Sync Word `0x12`, 22 dBm)

---

## ⚠️ Critical Safety Warning

> **NEVER APPLY POWER OR TRANSMIT WITHOUT A 915 MHz ANTENNA SECURELY ATTACHED.**  
> Transmitting into an open/unconnected RF port causes 100% RF power reflection back into the Semtech SX1262 Power Amplifier (PA), resulting in irreversible silicon destruction within seconds. Always verify antenna connection before turning on the car or pit node.

---

## 1. Hardware Pinout Reference (Heltec WiFi LoRa 32 V3)

Wiring preserves existing vehicle physical harness connections:

| Signal Name | ESP32-S3 GPIO | Function / Peripheral | Circuit Details |
| :--- | :--- | :--- | :--- |
| **PIN_VOLTAGE_ADC** | **GPIO 19** | Battery Pack Voltage | 820k / 47k divider (Nominal ratio: 18.4468). Clamped below 1.0V; saturation detected > 2.90V. |
| **PIN_CURRENT_ADC** | **GPIO 1** | Tractive Current | WCS1600 Hall current sensor Vout via 10k / 18k divider (ratio: 1.5556). |
| **PIN_HELTEC_ADC_CTRL**| **GPIO 37** | LiPo FET Isolation | Held **HIGH (OUTPUT)** to isolate Heltec onboard battery-sense FET from GPIO 1. |
| **PIN_HALL_SENSOR** | **GPIO 7** | Wheel Speed Sensor | Active-LOW Hall switch (`INPUT_PULLUP`). 20 ms lockout debounce filter. |
| **PIN_GPS_RX** | **GPIO 15** | GPS UART1 RX | Receives NMEA stream at 9600 baud from GPS module TX. |
| **PIN_GPS_TX** | **-1** | GPS UART1 TX (Disabled)| Disabled to ensure **GPIO 17** is not conflicted and OLED I2C works flawlessly. |
| **PIN_USR_BUTTON** | **GPIO 0** | PRG / User Button | Active-LOW (`INPUT_PULLUP`). Short press (<1s) cycles OLED page; Long press (>=3s) re-zeros current sensor with sanity check. |
| **PIN_VEXT** | **GPIO 36** | Peripheral 3.3V Power | Active-LOW power switch. Driven LOW at boot to energize OLED display. |
| **PIN_OLED_SDA** | **GPIO 17** | OLED I2C Data | 400 kHz Fast-Mode I2C. |
| **PIN_OLED_SCL** | **GPIO 18** | OLED I2C Clock | 400 kHz Fast-Mode I2C. |
| **PIN_OLED_RST** | **GPIO 21** | OLED Hardware Reset | Reset line for onboard SSD1306. |
| **PIN_LORA_NSS** | **GPIO 8** | SX1262 SPI Chip Select | SPI NSS. |
| **PIN_LORA_DIO1** | **GPIO 14** | SX1262 IRQ Line | Interrupt line for TX Done and RX Packet Ready (`IRAM_ATTR`). |
| **PIN_LORA_NRST** | **GPIO 12** | SX1262 Reset | Active-LOW reset. |
| **PIN_LORA_BUSY** | **GPIO 13** | SX1262 Busy Status | Hardware busy line. |

---

## 2. Pinned Library Versions & Board Setup

### Required Libraries
Install the following exact (or tested compatible) versions via Arduino IDE Library Manager or PlatformIO:

| Library | Pinned Version | Purpose |
| :--- | :--- | :--- |
| **RadioLib** | `6.6.0` (or >= 6.5.0) | Semtech SX1262 SPI communication and async interrupt management |
| **TinyGPSPlus** | `1.0.3` | NMEA parsing for GPS speed, coordinates, sats, and HDOP |
| **Adafruit SSD1306** | `2.5.9` | High-speed OLED buffer rendering |
| **Adafruit GFX Library** | `1.11.9` | Core graphics primitives |
| **ArduinoJson** | `7.0.4` | JSON generation and serialization |

### ESP32 Board Core
- **Espressif ESP32 Core**: `v2.0.17` or `v3.0.x` / `v3.3.x`
- **Board Selection**: `Heltec WiFi LoRa 32(V3)` or `ESP32S3 Dev Module`

### Arduino IDE Board Settings
- **Board**: `Heltec WiFi LoRa 32(V3)`
- **CPU Frequency**: `240MHz (WiFi)`
- **Flash Mode**: `QIO 80MHz`
- **Flash Size**: `8MB (64Mb)`
- **Partition Scheme**: `Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)` or `8MB with spiffs`
- **PSRAM**: `OPI PSRAM` (or Disabled if not fitted)
- **Upload Speed**: `921600`
- **USB CDC On Boot**: `Enabled` (Crucial for Heltec ESP32-S3 USB-C serial!)
- **USB DFU On Boot**: `Disabled`
- **USB Firmware MSC On Boot**: `Disabled`
- **Core Debug Level**: `None` (or `Verbose` for bench debugging)
- **Erase All Flash Before Sketch Upload**: `Disabled` (Enable only if clearing corrupted NVS)

---

## 3. PlatformIO Configuration (`platformio.ini`)

An optional `platformio.ini` is provided for automated headless builds:

```ini
[platformio]
default_envs = transmitter

[env]
platform = espressif32 @ 6.6.0
framework = arduino
board = heltec_wifi_lora_32_V3
monitor_speed = 115200
build_flags = 
    -DARDUINO_USB_CDC_ON_BOOT=1
    -DCORE_DEBUG_LEVEL=0
lib_deps =
    jgromes/RadioLib @ 6.6.0
    mikalhart/TinyGPSPlus @ 1.0.3
    adafruit/Adafruit SSD1306 @ 2.5.9
    adafruit/Adafruit GFX Library @ 1.11.9
    bblanchon/ArduinoJson @ 7.0.4

[env:transmitter]
src_dir = firmware/transmitter

[env:receiver]
src_dir = firmware/receiver
```

---

## 4. Binary Over-The-Air Wire Protocol (`JCApexPacket`)

The v3.0 protocol uses a compact, versioned, little-endian binary struct (exactly **40 bytes**):

```
+------------+---------+---------+------------+-------------+-------------+
| Magic (2B) | Ver(1B) | Seq(2B) | Boot(2B)   | Uptime(4B)  | UTC(4B)     |
| 0x4A, 0x43 | 0x03    | uint16  | uint16     | uint32 (ms) | uint32      |
+------------+---------+---------+------------+-------------+-------------+
| Lat (4B)   | Lng(4B) | GSpd(2B)| HSpd(2B)   | Volts(2B)   | Amps(2B)    |
| int32 1e-7 | int32   | 0.01mph | 0.01mph    | 0.01V       | 0.01A signed|
+------------+---------+---------+------------+-------------+-------------+
| Watts (2B) | Wh (2B) | Sats(1B)| HDOP(1B)   | Flags(1B)   | CRC16 (2B)  |
| 0.1W       | 0.1Wh   | uint8   | 0.1 units  | bitmask     | CCITT-FALSE |
+------------+---------+---------+------------+-------------+-------------+
```

### Status Flags Bitmask
- `Bit 0` (`0x01`): `JCAPEX_FLAG_GPS_VALID` — GPS fix fresh within 5.0 seconds.
- `Bit 1` (`0x02`): `JCAPEX_FLAG_VOLT_CLIPPED` — Raw ADC pin > 2.90V (saturation alert).
- `Bit 2` (`0x04`): `JCAPEX_FLAG_CURR_SATURATED` — Current reading > 100A or ADC rail.
- `Bit 3` (`0x08`): `JCAPEX_FLAG_ZERO_VALID` — Current zero calibrated against baseline.
- `Bit 4` (`0x10`): `JCAPEX_FLAG_HALL_VALID` — Hall sensor receiving clean pulses.
- `Bit 5` (`0x20`): `JCAPEX_FLAG_LOW_VOLTAGE` — Pack voltage below 42.0V alarm.
- `Bit 6` (`0x40`): `JCAPEX_FLAG_REGEN_ACTIVE` — Current is negative (energy flowing into pack).
- `Bit 7` (`0x80`): `JCAPEX_FLAG_SENSOR_FAULT` — Sensor anomaly detected.

### Airtime & RF Duty Cycle
At 915 MHz, BW 125 kHz, SF7, CR 4/5, Preamble 8:
- Symbol duration $T_s = 1.024\text{ ms}$
- Total packet airtime = **82.18 ms**
- **At 5 Hz transmission rate (200 ms cadence)**: Channel duty cycle is **41.1%** (well within transmitter timing margin).
- **At 2 Hz transmission rate (500 ms cadence)**: Channel duty cycle is **16.4%**.

---

## 5. Serial CLI Reference

Both nodes support live configuration via USB Serial at **115200 baud** (Newline line-endings). Commands use a non-blocking fixed buffer with zero heap fragmentation.

### Transmitter Commands
| Command | Example | Description |
| :--- | :--- | :--- |
| `V=<volts>` | `V=53.40` | Calibrates pack voltage multiplier to match multimeter reading. Saves to NVS Flash. |
| `ZERO` | `ZERO` | Zeros WCS1600 current sensor at 0A load. **Refuses if motor current > 0.** Saves to NVS. |
| `I=<amps>` | `I=14.50` | Calibrates current sensitivity (mV/A) to match clamp meter reading. Saves to NVS. |
| `SET_WHEEL=<m>`| `SET_WHEEL=1.55` | Sets wheel circumference in meters. Saves to NVS. |
| `SET_PULSES=<n>`| `SET_PULSES=1` | Sets magnets per wheel revolution. Saves to NVS. |
| `RESET_WH` | `RESET_WH` | Resets cumulative Wh counter to 0.0 Wh in NVS. |
| `RESET` | `RESET` | Restores all factory default theoretical calibration constants. |
| `STATUS` | `STATUS` | Dumps complete calibration parameters, pin voltages, and headroom analysis. |
| `DIAG` | `DIAG` | Dumps internal diagnostic counters (TX ok/err/timeout, boot count, reset reason). |
| `REBOOT` | `REBOOT` | Software reboot of the MCU. |

### Receiver Commands
| Command | Example | Description |
| :--- | :--- | :--- |
| `STATUS` | `STATUS` | Emits JSON summary of link state, packets OK, bad CRC, bad len, and loss %. |
| `SIM` | `SIM` | Enables test simulation mode (emits 5 Hz synthetic race telemetry for bench testing). |
| `SIM_OFF` | `SIM_OFF` | Disables simulation mode, returning to live LoRa receiver. |
| `REBOOT` | `REBOOT` | Software reboot of the receiver MCU. |

---

## 6. Emergency Recovery & ROM Bootloader (P1 & P2 Protection)

If flashing is interrupted or firmware enters an unrecoverable state:
1. **Force ESP32-S3 ROM Bootloader**:
   - Press and hold the **BOOT / PRG button (GPIO 0)**.
   - Momentarily press (tap) the **RST button**.
   - Release the **BOOT / PRG button**.
   - The ESP32-S3 enters the hardware ROM bootloader mode (always present in internal silicon ROM, cannot be bricked).
2. **Flash Known-Good Fallback Firmware (Within 5 Minutes)**:
   - Git tag: `fw-fallback-known-good`
   - Location: `firmware/fallback/transmitter/` and `firmware/fallback/receiver/`
   - These builds contain the original proven v2.1 code with ONLY the `radio.begin()` retry defect fixed (`state = -1`).
   - Upload via Arduino IDE or `arduino-cli`:
     ```bash
     arduino-cli compile --fqbn esp32:esp32:heltec_wifi_lora_32_V3 firmware/fallback/transmitter -u -p COMx
     ```

---

## 7. Safe Mode Protection (P3 Protection)

The firmware tracks boot cycles across resets in RTC memory:
- If **3 resets occur within 30 seconds** (e.g. brownout under load, hardware watchdog panic, or software fault), the node automatically boots into **SAFE MODE**.
- In Safe Mode:
  - All NVS flash writes are disabled to protect flash endurance and prevent wear/corruption.
  - Conservative theoretical default calibration parameters are used.
  - The OLED pit/car monitor displays `*** SAFE MODE ACTIVE ***`.
  - Serial emits an emergency alert JSON describing the crash history.
  - Standard minimal telemetry continues transmitting so race data is never lost.

---

## 8. Post-Race Data Reprocessing Toolchain (T1 & T7 Traceability)

Every telemetry frame captures raw uncalibrated ADC millivolts (`raw_v_mv`, `raw_i_mv`), zero offset, and microsecond timestamps. If a superior calibration is obtained after the race, the entire dataset can be reprocessed:

```bash
# Reprocess race log with new calibration table:
python gateway/reprocess_telemetry.py --raw sessions/raw_serial_SES_xxx.log --cal cal.json --out corrected.csv

# Replay recorded session through gateway / web dashboard at selectable speed:
python gateway/replay_telemetry.py --file sessions/raw_serial_SES_xxx.log --speed 2.0
```


