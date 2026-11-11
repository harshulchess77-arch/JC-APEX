# JC-APEX Fallback Firmware (Director Baseline + Minimal Safe Fixes)

> **TAG**: `fw-fallback-known-good`  
> **PURPOSE**: 5-minute emergency rollback. Flash this if the v3.0 firmware
> misbehaves at the track. It is the director-approved baseline with ONLY
> three safe, minimal fixes — same pins, same RF settings, same packet format.

## Contents
`firmware/fallback/transmitter/transmitter.ino` and
`firmware/fallback/receiver/receiver.ino` are byte-for-byte copies of the
baseline sketches in `firmware/baseline/` (tag `fw-director-baseline`) with
these changes and nothing else:

1. **TX — GPS RX buffer**: `GPSSerial.setRxBufferSize(2048)` before
   `GPSSerial.begin(...)` so the 115200-baud NMEA stream is not lost while
   the loop blocks on the 100 ms sampling burst and `radio.transmit()`.
2. **TX — stale GPS fix**: `gps.location.isValid()` stays true after a fix
   is lost, so validity now also requires `gps.location.age() < 2000` ms.
   Old coordinates are no longer reported as a live fix.
3. **RX — packet validation**: packets shorter than 10 or longer than 96
   bytes are rejected before `sscanf` parsing.

Known limitations retained on purpose (this is the safe fallback, not the
race build): blocking sampling/transmit, no watchdog, no sequence numbers,
legacy voltage fudge `V*1.083333 - 0.425`, CSV `DATA,...` serial line.

## Emergency Flash Procedure (Under 5 Minutes)
If a field emergency requires reverting to fallback:

1. Connect the target node (Car TX or Pit RX) to laptop via USB-C.
2. In Arduino IDE or terminal:
   ```bash
   # Flash Transmitter:
   arduino-cli compile --fqbn esp32:esp32:heltec_wifi_lora_32_V3 firmware/fallback/transmitter --upload -p <PORT>

   # Flash Receiver:
   arduino-cli compile --fqbn esp32:esp32:heltec_wifi_lora_32_V3 firmware/fallback/receiver --upload -p <PORT>
   ```
3. If the ESP32 fails to respond, enter ROM bootloader:
   - Hold down **PRG/BOOT (GPIO 0)**
   - Press and release **RST**
   - Release **PRG/BOOT**
   - Run flash command again.
