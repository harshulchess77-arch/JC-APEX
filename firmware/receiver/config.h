/**
 * ============================================================================
 * JC-APEX RECEIVER — FROZEN HARDWARE CONFIG (v3.0, pit/gateway node)
 * ============================================================================
 * Board : Heltec WiFi LoRa 32 (V3) — ESP32-S3 + SX1262 + SSD1306
 * Radio : SX1262 LoRa 905.2 MHz / BW 250 kHz / SF9 / CR 4/7 / sync 0x12
 *         (must match transmitter exactly)
 * Link  : USB serial 115200 -> Python gateway (JSON lines)
 *
 * !!! NEVER transmit without an antenna attached (PA damage). !!!
 * ============================================================================
 */

#ifndef JCAPEX_RX_CONFIG_H
#define JCAPEX_RX_CONFIG_H

#include <stdint.h>

// ---------------------------------------------------------------------------
// LoRa RADIO (must match transmitter)
// ---------------------------------------------------------------------------
#define LORA_FREQ_MHZ            905.2f
#define LORA_BANDWIDTH_KHZ       250.0f
#define LORA_SPREADING_FACTOR    9
#define LORA_CODING_RATE         7         // 4/7
#define LORA_SYNC_WORD           0x12
#define LORA_PREAMBLE_LEN        8

// RX buffer: 40-byte packets; generous headroom for noise bursts
#define RX_BUFFER_SIZE           128

// Radio init retry policy (same as TX)
#define RADIO_INIT_MAX_RETRIES   5
#define RADIO_INIT_BACKOFF_MS    1000
#define RADIO_REBOOT_DELAY_MS    10000

// Self-heal: if link was NEVER established and no DIO1 activity for this
// long, re-init the radio (counted). Once a link exists, silence means the
// car is off/out of range — do NOT spam re-inits.
#define RX_NOLINK_REINIT_MS      60000

// ---------------------------------------------------------------------------
// SERIAL / GATEWAY OUTPUT
// ---------------------------------------------------------------------------
#define SERIAL_BAUD              115200
// Human-readable banner output. Keep 0 for race (clean JSON stream).
#define RX_DEBUG_BANNERS         0
#define HEARTBEAT_INTERVAL_MS    1000      // 1 Hz STATUS line

// ---------------------------------------------------------------------------
// OLED
// ---------------------------------------------------------------------------
#define OLED_UPDATE_INTERVAL_MS  500
#define LINK_LOST_AGE_MS         5000      // show SIGNAL LOST after this age

// ---------------------------------------------------------------------------
// SIMULATION (SIM command)
// ---------------------------------------------------------------------------
#define SIM_INTERVAL_MS          1000
#define SIM_SEQ_START            60000     // distinct seq range, flagged sim

// ---------------------------------------------------------------------------
// WATCHDOG
// ---------------------------------------------------------------------------
#define WDT_TIMEOUT_S            10

// ---------------------------------------------------------------------------
// NVS KEYS (boot counter / safe mode)
// ---------------------------------------------------------------------------
#define NVS_NAMESPACE            "jcapex_rx"
#define NVS_KEY_BOOT_COUNT       "boot_count"
#define NVS_KEY_ABNORMAL_RESETS  "abnormal_resets"

#endif // JCAPEX_RX_CONFIG_H
