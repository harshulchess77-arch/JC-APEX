# JC-APEX Fallback Firmware (Legacy v2.1 with Radio Init Patch)

> **TAG**: `fw-fallback-known-good`  
> **PURPOSE**: Rapid emergency rollback build. Can be flashed to car or pit node in under 5 minutes if v3.0 firmware experiences unexpected runtime behavior.

## What is in this directory?
This is the **exact v2.1 legacy code** with **ONLY ONE SINGLE BUG FIX** applied:
- In `setup()`, `state` is initialized to `-1` instead of `RADIOLIB_ERR_NONE` before the 5-attempt retry loop:
  ```cpp
  // FIXED: Initialize to -1 so loop condition executes!
  int state = -1;
  for (int attempt = 0; attempt < 5 && state != RADIOLIB_ERR_NONE; attempt++) {
      state = radio.begin(LORA_FREQ, LORA_BW, LORA_SF, LORA_CR, LORA_SYNC_WORD, LORA_TX_POWER, LORA_PREAMBLE);
      ...
  }
  ```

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

