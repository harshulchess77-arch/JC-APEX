/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY — RECEIVER CONFIGURATION (v3.0)
 * ============================================================================
 * Hardware Target: Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Interface      : USB Serial JSON Stream at 115200 baud to Pit Gateway
 * Onboard OLED   : 0.96" SSD1306 (128x64) Pit Monitor
 * ============================================================================
 */

#ifndef JCAPEX_RX_CONFIG_H
#define JCAPEX_RX_CONFIG_H

#include <stdint.h>

// ============================================================================
// 1. HARDWARE PIN MAPPING (HELTEC WIFI LORA 32 V3)
// ============================================================================

#define SERIAL_GATEWAY_BAUD     115200

// Semtech SX1262 LoRa Internal SPI Bus
#define PIN_LORA_NSS            8
#define PIN_LORA_DIO1           14
#define PIN_LORA_NRST           12
#define PIN_LORA_BUSY           13

// Onboard SSD1306 128x64 OLED Display (I2C)
#define PIN_OLED_SDA            17
#define PIN_OLED_SCL            18
#define PIN_OLED_RST            21
#define PIN_VEXT                36    // Active-LOW power switch for OLED
#define OLED_I2C_CLOCK          400000 // Fast-mode I2C clock (400 kHz)
#define OLED_SCREEN_WIDTH       128
#define OLED_SCREEN_HEIGHT      64

// User Button (PRG / GPIO 0)
#define PIN_USR_BUTTON          0

// ============================================================================
// 2. RADIO RF PARAMETERS (SEMTECH SX1262 - MUST MATCH TRANSMITTER)
// ============================================================================

#define LORA_FREQUENCY_MHZ      915.0f
#define LORA_BANDWIDTH_KHZ      125.0f
#define LORA_SPREADING_FACTOR   7     // SF7 default (matches TX)
#define LORA_CODING_RATE        5     // 4/5
#define LORA_SYNC_WORD          0x12  // Private network sync word
#define LORA_TX_POWER_DBM       22
#define LORA_PREAMBLE_LEN       8

#define LORA_INIT_MAX_ATTEMPTS  5

// ============================================================================
// 3. LINK & TIMEOUT CONSTANTS
// ============================================================================

#define LINK_TIMEOUT_MS         2500UL // If no packet in 2.5s, declare link LOST on OLED
#define HEARTBEAT_INTERVAL_MS   1000UL // Emit status heartbeat to gateway every 1.0s
#define OLED_REFRESH_INTERVAL_MS 250UL // Refresh OLED at 4 Hz
#define WDT_TIMEOUT_SECONDS     5      // Hardware watchdog timeout

#define RADIO_SELF_HEAL_MS      15000UL // Re-arm radio if no interrupts for 15 seconds

#endif // JCAPEX_RX_CONFIG_H

