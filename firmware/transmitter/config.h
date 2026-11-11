/**
 * ============================================================================
 * JC-APEX TRANSMITTER — FROZEN HARDWARE CONFIG (v3.0)
 * ============================================================================
 * Heltec WiFi LoRa 32 (V3): ESP32-S3 + SX1262
 *
 * FROZEN pin map — do not change without a hardware change:
 *   GPIO19  pack voltage divider 820k/47k (ADC2_CH8, ADC_11db)
 *   GPIO20  GPS UART1 RX  (GPS module TX -> GPIO20)
 *   GPIO26  GPS UART1 TX  (ESP32 TX -> GPS RX)
 *   GPIO8/14/12/13/10/11/9  SX1262 SPI (internal, via heltec_unofficial)
 *   GPIO17/18/21            OLED I2C (internal, via heltec_unofficial)
 *   GPIO0                     PRG/BOOT button (page switch)
 *   GPIO36                    VEXT (OLED power, internal)
 *
 * There is NO current sensor and NO Hall sensor in this build. Firmware must
 * not report current, power or energy — the hardware cannot measure them.
 * ============================================================================
 */

#ifndef JCAPEX_TX_CONFIG_H
#define JCAPEX_TX_CONFIG_H

#include <stdint.h>

// ---------------------------------------------------------------------------
// ANALOG INPUT
// ---------------------------------------------------------------------------
#define PIN_VOLTAGE_ADC          19        // ADC2_CH8 (GPIO19)
#define ADC_ATTEN                 ADC_11db // ~3.1 V full scale, matches baseline
#define ADC_SAMPLE_RATE_HZ        500       // dedicated sampler task rate
#define ADC_SAMPLE_INTERVAL_US    (1000000UL / ADC_SAMPLE_RATE_HZ)
#define ADC_RING_SIZE             2048      // ~4 s of samples @500 Hz
#define ADC_FAULT_THRESHOLD       8         // consecutive -1 reads -> adc_fault

// ---------------------------------------------------------------------------
// GPS (UART1)
// ---------------------------------------------------------------------------
#define PIN_GPS_RX               20        // ESP32 RX <- GPS TX
#define PIN_GPS_TX               26        // ESP32 TX -> GPS RX
#define GPS_BAUD                 115200
#define GPS_RX_BUFFER_SIZE       4096      // setRxBufferSize BEFORE begin()
#define GPS_FIX_MAX_AGE_MS       2000      // older than this -> stale/invalid
#define GPS_MIN_SATS_VALID       4         // sats needed for "valid" flag
#define GPS_MAX_HDOP_VALID       5.0f      // hdop above this degrades fix
#define GPS_SPEED_ZERO_MPH       0.5f      // below this -> 0 (only if hdop ok)

// ---------------------------------------------------------------------------
// LoRa RADIO (frozen defaults — change ONLY after a range test)
// ---------------------------------------------------------------------------
#define LORA_FREQ_MHZ            905.2f
#define LORA_BANDWIDTH_KHZ       250.0f
#define LORA_SPREADING_FACTOR    9
#define LORA_CODING_RATE         7         // RadioLib: denominator of 4/x -> 4/7
#define LORA_SYNC_WORD           0x12
#define LORA_PREAMBLE_LEN        8
// !!! TX power default 0 dBm (baseline). Range-test before raising !!!
// NEVER transmit without an antenna attached — PA damage risk.
#define LORA_TX_POWER_DBM        0

// TX pacing: 40-byte packet @ SF9/BW250/CR4/7 ~= 238 ms airtime.
// 1 Hz -> ~24% duty. Configurable after range test.
#define TX_INTERVAL_MS           1000

// TX timeout: airtime + margin. If DIO1 TX_DONE not seen by then -> error.
#define TX_TIMEOUT_MS            2000

// Radio init retry policy
#define RADIO_INIT_MAX_RETRIES   5
#define RADIO_INIT_BACKOFF_MS    1000      // doubles each retry
#define RADIO_REBOOT_DELAY_MS    10000     // OLED error shown this long, then reboot

// ---------------------------------------------------------------------------
// VOLTAGE CALIBRATION
// ---------------------------------------------------------------------------
// Default calibration mode at boot: 0 = LEGACY formula (baseline numbers),
// 1 = multi-point table. Persisted in NVS; DIAG mode compares both.
#define CAL_MODE_LEGACY          0
#define CAL_MODE_TABLE           1

// Theoretical divider check / sanity bounds (pack volts)
#define VOLT_MIN_REASONABLE       30.0f
#define VOLT_MAX_REASONABLE       70.0f
#define VOLT_LOW_ALARM            42.0f    // "low_voltage" flag threshold

// Legacy formula clip guard: pin > ~2.9 V means ADC may be saturating.
// We keep reporting the value but set volt_clipped.

// ---------------------------------------------------------------------------
// WATCHDOG / SAFE MODE
// ---------------------------------------------------------------------------
#define WDT_TIMEOUT_S            10        // esp_task_wdt timeout (loop task)
#define SAFE_MODE_MAX_RESETS     5         // resets within window -> safe mode
#define SAFE_MODE_WINDOW_MS      60000
#define SAFE_MODE_FLAG           1         // force legacy cal, minimal telemetry

// ---------------------------------------------------------------------------
// OLED / UI
// ---------------------------------------------------------------------------
#define OLED_UPDATE_INTERVAL_MS  500       // <= 2 Hz
#define DISPLAY_PAGE_COUNT       2

// ---------------------------------------------------------------------------
// NVS KEYS (Preferences namespace "jcapex_tx")
// ---------------------------------------------------------------------------
#define NVS_NAMESPACE            "jcapex_tx"
#define NVS_KEY_CAL_TABLE        "cal_table"   // JCApexCalTable blob
#define NVS_KEY_CAL_MODE         "cal_mode"    // uint8_t
#define NVS_KEY_BOOT_COUNT       "boot_count"  // uint16_t
#define NVS_KEY_BOOT_TIMES       "boot_times"  // uint32_t[SAFE_MODE_WINDOW] ring

#endif // JCAPEX_TX_CONFIG_H
