/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY — TRANSMITTER CONFIGURATION (v3.1)
 * ============================================================================
 * Hardware Target: Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Hard Constraint: FROZEN HARDWARE — Zero wiring, resistor, or component changes.
 * ============================================================================
 * 
 * !!! CRITICAL RF SAFETY WARNING !!!
 * NEVER APPLY POWER OR TRANSMIT WITHOUT A 915 MHz ANTENNA ATTACHED.
 * Transmitting into an open port destroys the SX1262 PA permanently.
 * ============================================================================
 */

#ifndef JCAPEX_TX_CONFIG_H
#define JCAPEX_TX_CONFIG_H

#include <stdint.h>

// ============================================================================
// 1. HARDWARE PIN MAPPING (FROZEN PHYSICAL WIRING)
// ============================================================================

// Analog Inputs (SAR ADC)
#define PIN_CURRENT_ADC         1     // GPIO 1  (ADC1_CH0) - WCS1600 Current Sensor via 10k/18k divider
#define PIN_VOLTAGE_ADC         19    // GPIO 19 (ADC2_CH8) - 48V Pack Divider (820k/47k)
#define PIN_HELTEC_ADC_CTRL     37    // GPIO 37 - Held HIGH (OUTPUT) to isolate onboard LiPo FET from GPIO 1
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
#define PIN_VEXT                36    // Active-LOW power switch for OLED
#define OLED_I2C_CLOCK          400000 // Fast-mode I2C clock (400 kHz)
#define OLED_SCREEN_WIDTH       128
#define OLED_SCREEN_HEIGHT      64

// ============================================================================
// 2. RADIO RF PARAMETERS (SEMTECH SX1262)
// ============================================================================

#define LORA_FREQUENCY_MHZ      915.0f
#define LORA_BANDWIDTH_KHZ      125.0f
#define LORA_SPREADING_FACTOR   7     // SF7 default (configurable to SF8 or SF9)
#define LORA_CODING_RATE        5     // 4/5
#define LORA_SYNC_WORD          0x12  // Private network sync word
#define LORA_TX_POWER_DBM       22    // 22 dBm default (configurable down to 17 dBm if range permits)
#define LORA_PREAMBLE_LEN       8
#define LORA_CURRENT_LIMIT_MA   140.0f // SX1262 PA OCP threshold (mA) for 22 dBm

#define LORA_TX_TIMEOUT_MS      450UL // Watchdog timeout for async transmit completion
#define LORA_INIT_MAX_ATTEMPTS  5

// ============================================================================
// 3. TELEMETRY, SAMPLING & SCHEDULING
// ============================================================================

#define TELEMETRY_RATE_HZ       5     // 5 Hz transmission rate (200 ms period)
#define TELEMETRY_INTERVAL_MS   (1000UL / TELEMETRY_RATE_HZ)

// T4: High-Rate Sampling Engine on Core 0
#define ADC_SAMPLE_RATE_HZ      500   // 500 Hz high-rate sampling (every 2.0 ms)
#define ADC_SAMPLE_INTERVAL_US  (1000000UL / ADC_SAMPLE_RATE_HZ)
#define ADC_SETTLING_DELAY_US   50    // 50 us settling delay after channel switch (44k source recharge)
#define ADC_DISCARD_COUNT       2     // Discard first 2 conversions after switching channels

#define OLED_REFRESH_RATE_HZ    3     // Display update rate (3 Hz / 333 ms)
#define OLED_REFRESH_INTERVAL_MS (1000UL / OLED_REFRESH_RATE_HZ)

#define WDT_TIMEOUT_SECONDS     5     // Hardware watchdog timeout

// P3: Safe Mode Parameters
#define SAFE_MODE_RESET_WINDOW_MS 30000UL // 30-second window
#define SAFE_MODE_RESET_THRESHOLD 3       // 3 rapid resets triggers Safe Mode

// Energy & Wear-Aware NVS Persistence
#define WH_SAVE_CADENCE_MS      30000UL // Persist cumulative Wh to NVS every 30 seconds
#define WH_SAVE_DELTA_THRESHOLD 0.5f    // Or when energy increases by at least 0.5 Wh

// ============================================================================
// 4. SENSOR CALIBRATION & PHYSICAL CONSTANTS
// ============================================================================

// 48V Battery Pack Voltage Divider (820k upper / 47k lower)
#define DEFAULT_VOLT_MULTIPLIER   18.4468f // (820k + 47k) / 47k
#define VOLT_SATURATION_PIN_VOLTS 2.90f    // Pin voltage above which ESP32-S3 ADC saturates
#define VOLT_MIN_DEADBAND_VOLTS   1.00f    // Floating input clamp (0.0V if battery unplugged)
#define VOLT_LOW_ALARM_THRESHOLD  42.00f   // Low battery alarm (<42.0V)

// WCS1600 Current Sensor via 10k/18k divider
#define DEFAULT_CURR_DIVIDER      1.5556f  // (10k + 18k) / 18k
#define DEFAULT_CURR_ZERO_VOLTS   2.5000f  // Sensor Vout at 0.00A
#define DEFAULT_CURR_SENSITIVITY  22.0f    // WCS1600 sensitivity: 22.0 mV/A
#define CURR_DEADBAND_AMPS        0.15f    // Noise floor clamp
#define CURR_ZERO_WINDOW_MIN_V    2.15f    // Sensor Vout bounds for plausible 0A zeroing
#define CURR_ZERO_WINDOW_MAX_V    2.85f
#define CURR_ZERO_MAX_DRIFT_MV    60.0f    // S8: Maximum allowed bounded zero drift from calibrated baseline

// Wheel Hall Sensor Kinematics
#define DEFAULT_WHEEL_CIRC_M      1.55f    // 20-inch Electrathon racing wheel (meters)
#define DEFAULT_PULSES_PER_REV    1.0f     // 1 magnet on wheel hub
#define HALL_DEBOUNCE_US          20000UL  // 20 ms lockout
#define HALL_STOP_TIMEOUT_US      2500000UL // 2.5 seconds without pulse = 0.0 mph
#define SPEED_MAX_ACCEL_MPH_PER_S 65.0f    // T2: Glitch rejection: max acceleration ~3g (~65 mph/s)
#define SPEED_SLIP_THRESHOLD_MPH  4.5f     // T2: Wheel slip/lockup flag threshold vs GPS

// T3: Battery State-of-Charge & Internal Resistance
#define BATTERY_NOMINAL_CAP_AH    20.0f    // 20.0 Ah nominal pack capacity
#define BATTERY_NOMINAL_WH        960.0f   // 48V * 20Ah = 960 Wh nominal energy

// T6: Venue Start/Finish Lines (GPS Coordinates)
// Michelin Raceway Road Atlanta (approx pit straight):
#define ROAD_ATLANTA_SF_LAT1      34.148200
#define ROAD_ATLANTA_SF_LNG1      -83.817500
#define ROAD_ATLANTA_SF_LAT2      34.148800
#define ROAD_ATLANTA_SF_LNG2      -83.816900
#define ROAD_ATLANTA_LAP_METERS   4087.0f  // 2.54 mile road course (or short oval surveyed)

// Jekyll Island Airport Circuit:
#define JEKYLL_ISLAND_SF_LAT1     31.062000
#define JEKYLL_ISLAND_SF_LNG1     -81.428800
#define JEKYLL_ISLAND_SF_LAT2     31.062400
#define JEKYLL_ISLAND_SF_LNG2     -81.428200
#define JEKYLL_ISLAND_LAP_METERS  1609.3f  // 1.0 mile runway oval

// Feature Toggles (Golden Rule: Each tier ships behind a config flag)
#define FEATURE_TRACE_PACKET      1  // T1: Send 82-byte full traceability packet (1=Trace, 0=Compact)
#define FEATURE_CORE0_SAMPLING    1  // T4: Continuous 500 Hz timer-driven sampling on Core 0
#define FEATURE_KALMAN_SPEED      1  // T2: Alpha-beta-gamma speed & acceleration filter
#define FEATURE_SOC_ESTIMATOR     1  // T3: Battery SoC and Internal Resistance estimator
#define FEATURE_LAP_DETECTION     1  // T6: GPS Start/Finish line crossing detection
#define FEATURE_SAFE_MODE         1  // P3: Boot-loop and brownout protection

// NVS Namespaces
#define NVS_NAMESPACE_CAL         "jcapex_cal"
#define NVS_NAMESPACE_SAFE        "jcapex_safe"

#endif // JCAPEX_TX_CONFIG_H
