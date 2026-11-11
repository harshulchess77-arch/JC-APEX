# JC-APEX Legacy Firmware (v2.1)

> **WARNING — READ-ONLY REFERENCE ONLY — KNOWN BROKEN**  
> Do not flash these files to race hardware. Tagged as `fw-v2.1-legacy`.

This directory preserves the original reference firmware files for historical and comparative purposes.

## Known Critical Flaws in v2.1
1. **Radio init never executed**: `state` was initialized to `RADIOLIB_ERR_NONE`, making the retry loop condition `state != RADIOLIB_ERR_NONE` immediately false.
2. **Current sensor zeroing wiped on reboot**: Overwrote calibrated zero baseline at every boot, latching a corrupt zero if booted with the car under load.
3. **Cumulative Wh reset on reboot**: No NVS persistence of accumulated energy across brownouts.
4. **ADC clipping undetected**: 48V pack voltage divider (820k/47k) saturated the ESP32-S3 ADC without error flags.
5. **GPS float precision loss**: Latitude and longitude sent as standard floats (~1 m resolution).
6. **No RX frame validation / link heartbeat**: Incomplete checksumming, no frame loss metrics, no link timeout heartbeat.
7. **TX flag race condition & OLED blocking**: `loraTxDoneFlag` started true, no TX timeout watchdog, OLED I2C at 100 kHz blocked loop for ~90 ms.
8. **ADC2 WiFi pin conflict potential**: Pack voltage read on GPIO 19 (ADC2).

