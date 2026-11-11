/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY — TRANSMITTER CONFIGURATION (v3.0)
 * ============================================================================
 * Hardware Target: Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Onboard 0.96" SSD1306 OLED (128x64) | 915 MHz LoRa RF Link
 * ============================================================================
 * 
 * !!! CRITICAL RF SAFETY WARNING !!!
 * NEVER APPLY POWER OR TRANSMIT WITHOUT A 915 MHz ANTENNA SECURELY ATTACHED.
 * Transmitting into an open RF port causes 100% power reflection, permanently
 * destroying the SX1262 Power Amplifier (PA) within seconds.
 * ============================================================================
 */

#ifndef JCAPEX_TX_CONFIG_H
#define JCAPEX_TX_CONFIG_H

#include <stdint.h>

// ============================================================================
// 1. HARDWARE PIN MAPPING (HELTEC WIFI LORA 32 V3)
// ============================================================================

// Analog Inputs (SAR ADC)
#define PIN_CURRENT_ADC         1     // GPIO 1  (ADC1_CH0) - WCS1600 Current Sensor via 10k/18k divider
#define PIN_VOLTAGE_ADC         19    // GPIO 19 (ADC2_CH8) - 48V Pack Divider (820k/47k)
#define PIN_HELTEC_ADC_CTRL     37    // GPIO 37 - Active-LOW FET isolating onboard LiPo divider from GPIO 1
#define PIN_USR_BUTTON          0     // GPIO 0  - PRG/USR button (Active-LOW, INPUT_PULLUP)

// Digital & Interrupt Inputs
#define PIN_HALL_SENSOR         7     // GPIO 7  - Active-low Hall effect wheel speed sensor (INPUT_PULLUP)

// GPS Hardware UART1 (GPS TX -> ESP32 RX; ESP32 TX disabled to protect GPIO 17)
#define PIN_GPS_RX              15    // GPIO 15 (UART1 RX)
#define PIN_GPS_TX              -1    // Unused (prevents collision with OLED SDA on GPIO 17)
#define GPS_BAUD_RATE           9600

// Semtech SX1262 LoRa SPI & Control Pins
#define PIN_LORA_NSS            8
#define PIN_LORA_DIO1           14
#define PIN_LORA_NRST           12
#define PIN_LORA_BUSY           13

// Onboard SSD1306 128x64 OLED Display (I2C)
#define PIN_OLED_SDA            17
#define PIN_OLED_SCL            18
#define PIN_OLED_RST            21
#define PIN_VEXT                36    // Active-LOW power switch for OLED and external sensors
#define OLED_I2C_CLOCK          400000 // Fast-mode I2C clock (400 kHz) to minimize bus transit time
#define OLED_SCREEN_WIDTH       128
#define OLED_SCREEN_HEIGHT      64

// ============================================================================
// 2. RADIO RF PARAMETERS (SEMTECH SX1262)
// ============================================================================

#define LORA_FREQUENCY_MHZ      915.0f
#define LORA_BANDWIDTH_KHZ      125.0f
#define LORA_SPREADING_FACTOR   7     // SF7 default (configurable to SF8 or SF9 for range test)
#define LORA_CODING_RATE        5     // 4/5
#define LORA_SYNC_WORD          0x12  // Private network sync word
#define LORA_TX_POWER_DBM       22    // 22 dBm (+158 mW) max legal power
#define LORA_PREAMBLE_LEN       8
#define LORA_CURRENT_LIMIT_MA   140.0f // SX1262 PA OCP threshold (mA) for 22 dBm output

#define LORA_TX_TIMEOUT_MS      450UL // Watchdog timeout for async transmit completion
#define LORA_INIT_MAX_ATTEMPTS  5     // Retries on boot SPI bus negotiation

// ============================================================================
// 3. TELEMETRY & SYSTEM LOOP TIMINGS
// ============================================================================

#define TELEMETRY_RATE_HZ       5     // 5 Hz transmission rate (200 ms period)
#define TELEMETRY_INTERVAL_MS   (1000UL / TELEMETRY_RATE_HZ)

#define OLED_REFRESH_RATE_HZ    3     // Update display at 3 Hz (every 333 ms) to eliminate bus blocking
#define OLED_REFRESH_INTERVAL_MS (1000UL / OLED_REFRESH_RATE_HZ)

#define WDT_TIMEOUT_SECONDS     5     // Hardware watchdog timeout

#define WH_SAVE_CADENCE_MS      30000UL // Persist cumulative Wh to NVS every 30 seconds
#define WH_SAVE_DELTA_THRESHOLD 0.5f    // Or when energy increases by at least 0.5 Wh

// ============================================================================
// 4. SENSOR CALIBRATION DEFAULTS
// ============================================================================

// 48V Battery Pack Voltage Divider (820k upper / 47k lower)
// Nominal Ratio = (820 + 47) / 47 = 18.4468
#define DEFAULT_VOLT_MULTIPLIER   18.4468f
#define VOLT_SATURATION_PIN_VOLTS 2.90f   // Pin voltage above which ESP32-S3 ADC saturates
#define VOLT_MIN_DEADBAND_VOLTS   1.00f   // Floating input clamp (reads 0.0V if battery unplugged)
#define VOLT_LOW_ALARM_THRESHOLD  42.00f  // Low battery threshold for 48V pack (3.5V/cell for 12S LiFePO4 or 10.5V/12V lead)

// WCS1600 Hall-Effect Current Sensor via 10k/18k divider
// Output divider ratio = (10 + 18) / 18 = 1.5556
// Sensor 0A nominal baseline = 2.5000V (Pin reads 2.5000 / 1.5556 = 1.6071V)
#define DEFAULT_CURR_DIVIDER      1.5556f
#define DEFAULT_CURR_ZERO_VOLTS   2.5000f // Sensor Vout at 0.00A
#define DEFAULT_CURR_SENSITIVITY  22.0f   // WCS1600 standard sensitivity: 22.0 mV/A
#define CURR_DEADBAND_AMPS        0.15f   // Clamp noise floor < 0.15A to 0.00A
#define CURR_EMA_ALPHA            0.30f   // Smoothing filter factor (0.0 to 1.0)
#define CURR_ZERO_WINDOW_MIN_V    2.15f   // Sensor Vout bounds for plausible 0A zeroing
#define CURR_ZERO_WINDOW_MAX_V    2.85f   // Above this, reject ZERO command as active load

// Wheel Hall Sensor Kinematics
#define DEFAULT_WHEEL_CIRC_M      1.55f   // 20-inch Electrathon racing wheel (meters)
#define DEFAULT_PULSES_PER_REV    1.0f    // 1 magnet on wheel hub
#define HALL_DEBOUNCE_US          20000UL // 20 ms lockout = 50 pulses/s max (~173 mph max)
#define HALL_STOP_TIMEOUT_US      2500000UL // 2.5 seconds without pulse = 0.0 mph

// NVS Namespace
#define NVS_NAMESPACE_CAL         "jcapex_tx"

#endif // JCAPEX_TX_CONFIG_H

