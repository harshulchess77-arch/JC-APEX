/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY SYSTEM — TRANSMITTER (TX) FIRMWARE v3.1
 * ============================================================================
 * Target MCU : Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Hard Rule  : FROZEN HARDWARE — Zero hardware or pin changes.
 * Architecture:
 *   Core 0: High-rate (500 Hz) continuous ADC sampling, S&H charge-kick mitigation,
 *           Hampel spike filtering, double-precision trapezoidal Wh/Ah integration.
 *   Core 1: LoRa async transmission (5 Hz), OLED 400kHz fast-mode refresh (3 Hz),
 *           TinyGPSPlus parsing, interactive serial CLI, Safe Mode watchdog.
 * ============================================================================
 */

#include <Arduino.h>
#include <Wire.h>
#include <Preferences.h>
#include <RadioLib.h>
#include <TinyGPSPlus.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include "esp_task_wdt.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config.h"
#include "../common/jcapex_protocol.h"

// ============================================================================
// 1. HARDWARE INSTANCES & DATA STRUCTURES
// ============================================================================

Adafruit_SSD1306 display(OLED_SCREEN_WIDTH, OLED_SCREEN_HEIGHT, &Wire, PIN_OLED_RST);
SX1262 radio = new Module(PIN_LORA_NSS, PIN_LORA_DIO1, PIN_LORA_NRST, PIN_LORA_BUSY);
TinyGPSPlus gps;
Preferences prefs;
Preferences prefsSafe;

// Safe Mode State
bool     isSafeMode               = false;
uint16_t rapidResetCount          = 0;

// Runtime Calibration State (NVS-backed)
struct RuntimeConfig {
  float          voltMultiplier;        // Default linear fallback multiplier
  float          currDividerRatio;      // SensorVolts = PinVolts * currDividerRatio
  float          currZeroSensorV;       // Calibrated zero baseline (sensor Vout at 0A)
  float          currZeroBaselineV;     // Factory saved zero baseline before drift
  float          currMvPerAmp;          // Default linear sensitivity (mV/A)
  float          wheelCircumferenceM;   // Wheel circumference in meters
  float          pulsesPerRev;          // Number of magnets per revolution
  bool           allowSignedCurrent;    // True = signed (regen); False = abs
  bool           zeroCalibrated;        // True if zero baseline is calibrated
  JCApexCalTable voltTable;             // Multi-point voltage table
  JCApexCalTable currTable;             // Multi-point current table
} cal;

// Telemetry State & Accumulators
uint16_t sequenceNumber           = 0;
uint16_t bootCounter              = 0;
esp_reset_reason_t resetReason;
bool     oledReady                = false;
bool     abDiagModeActive         = false;
bool     calLogModeActive         = false;

// Processed Telemetry Variables
float    rawBattPinVolts          = 0.0f;
float    rawCurrPinVolts          = 0.0f;
float    batteryVolts             = 0.0f;
float    currentAmps              = 0.0f;
float    smoothedAmps             = 0.0f;
float    powerWatts               = 0.0f;
float    speedHallMph             = 0.0f;
float    speedGpsMph              = 0.0f;
float    fusedSpeedMph            = 0.0f;
float    speedSigmaMph            = 0.2f;
uint16_t activeStatusFlags        = 0;
uint8_t  dataQualityScore         = 100;

// Cumulative Energy & Distance Accumulators (Double Precision, strictly totals)
double   cumulativeWh             = 0.0;
double   cumulativeAh             = 0.0;
double   cumulativeOdoMeters      = 0.0;
uint32_t cumulativeEnergyWindows  = 0;
double   lastSavedWh              = 0.0;

// Hall Speed Sensor ISR State (Volatile)
volatile uint32_t isrLastPulseUs  = 0;
volatile uint32_t isrPulseIntervalUs = 0;
volatile uint32_t isrTotalPulses  = 0;
float    lastHallFilteredMph      = 0.0f;
uint32_t lastHallPulseTimestampUs = 0;

// High-Rate Core 0 ADC Sampling Shared Buffer & Task
TaskHandle_t adcTaskHandle        = NULL;
portMUX_TYPE adcMux               = portMUX_INITIALIZER_UNLOCKED;

struct AdcSampleWindow {
  uint32_t t_start_us;
  uint32_t t_end_us;
  uint32_t count;
  float    sum_v_mv;
  float    sum_i_mv;
  float    min_v_mv;
  float    max_v_mv;
  float    peak_i_mv;
  float    sum_sq_i;
} windowCurrent, windowPublished;

// LoRa Non-blocking Async TX State
volatile bool loraTxDoneFlag      = false;
bool          loraTransmitting    = false;
uint32_t      loraTxStartMs       = 0;
int           lastLoraState       = RADIOLIB_ERR_NONE;
uint32_t      txOkCount           = 0;
uint32_t      txErrCount          = 0;
uint32_t      txTimeoutCount      = 0;
uint8_t       txWireBuffer[128];

// Timing Schedulers
uint32_t lastTelemetryMs          = 0;
uint32_t lastWhSaveMs             = 0;
uint32_t lastOledRefreshMs        = 0;
uint32_t lastCalLogMs             = 0;

// UI & Button Navigation
uint8_t  oledCurrentPage          = 0;
uint32_t btnPressStartMs          = 0;
bool     btnWasDown               = false;
bool     zeroConfirmationActive   = false;
uint32_t zeroConfirmExpiresMs     = 0;

// Non-blocking Serial Command Buffer
char     serialLineBuffer[64];
uint8_t  serialLinePos            = 0;

// Forward Declarations
void     saveCalibrationToFlash();
void     zeroCurrentSensor(bool saveToNvs);
void     renderOLED();
void     showFatalErrorOLED(const char* title, int errorCode);
void     printCalibrationStatus();
void     printAbDiagComparison();

// ============================================================================
// 2. INTERRUPT SERVICE ROUTINES (ISRs)
// ============================================================================

void IRAM_ATTR onHallPulseISR() {
  uint32_t nowUs = micros();
  uint32_t dtUs  = nowUs - isrLastPulseUs;

  // Glitch rejection: fixed debounce lockout (20 ms)
  if (dtUs >= HALL_DEBOUNCE_US) {
    isrPulseIntervalUs = dtUs;
    isrLastPulseUs     = nowUs;
    isrTotalPulses++;
  }
}

void IRAM_ATTR onLoraTxDoneISR() {
  loraTxDoneFlag = true;
}

// ============================================================================
// 3. HARDWARE WATCHDOG & SAFE MODE (P3)
// ============================================================================

void checkSafeModeBootGuard() {
#if FEATURE_SAFE_MODE
  prefsSafe.begin(NVS_NAMESPACE_SAFE, false);
  uint32_t lastBootTime = prefsSafe.getUInt("last_boot", 0);
  uint16_t resetCount   = prefsSafe.getUShort("rst_cnt", 0);
  uint32_t nowEpoch     = (uint32_t)time(NULL);

  // If successive boots occur rapidly (within 30 seconds)
  if (millis() < 30000UL) {
    resetCount++;
    prefsSafe.putUShort("rst_cnt", resetCount);
  } else {
    resetCount = 1;
    prefsSafe.putUShort("rst_cnt", resetCount);
  }
  prefsSafe.putUInt("last_boot", nowEpoch);
  prefsSafe.end();

  rapidResetCount = resetCount;
  if (resetCount >= SAFE_MODE_RESET_THRESHOLD) {
    isSafeMode = true;
    Serial.println(F("\n********************************************************"));
    Serial.printf(" [SAFE MODE ENGAGED] %u rapid reboots detected!\n", resetCount);
    Serial.println(F(" Restoring default theoretical constants, disabling NVS writes."));
    Serial.println(F(" Send 'SAFE_RESET' over serial to clear safe mode."));
    Serial.println(F("********************************************************\n"));
  }
#endif
}

void clearSafeMode() {
  prefsSafe.begin(NVS_NAMESPACE_SAFE, false);
  prefsSafe.putUShort("rst_cnt", 0);
  prefsSafe.end();
  isSafeMode = false;
  rapidResetCount = 0;
  Serial.println(F("[SAFE MODE] Cleared by user command."));
}

void initHardwareWatchdog() {
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t twdt_config = {
    .timeout_ms = WDT_TIMEOUT_SECONDS * 1000,
    .idle_core_mask = 0,
    .trigger_panic = true,
  };
  esp_task_wdt_reconfigure(&twdt_config);
#else
  esp_task_wdt_init(WDT_TIMEOUT_SECONDS, true);
#endif
  esp_task_wdt_add(NULL);
}

const char* getResetReasonString(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "POWER_ON";
    case ESP_RST_SW:        return "SOFTWARE";
    case ESP_RST_PANIC:     return "CRASH_PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_DEEPSLEEP: return "DEEP_SLEEP";
    default:                return "UNKNOWN";
  }
}

// ============================================================================
// 4. CORE 0 HIGH-RATE CONTINUOUS SAMPLING ENGINE (T4 & S4)
// ============================================================================

/**
 * Median of 3 readings for transient spike rejection.
 */
static inline float median3(float a, float b, float c) {
  if ((a <= b && b <= c) || (c <= b && b <= a)) return b;
  if ((b <= a && a <= c) || (c <= a && a <= b)) return a;
  return c;
}

/**
 * Continuous high-rate FreeRTOS sampling task pinned to Core 0.
 * Runs at 500 Hz (every 2000 us).
 * Mitigates the 44k source impedance charge-kick by inserting a 50us settling delay
 * and discarding the first 2 conversions after switching channels.
 */
void adcSamplingTask(void* parameter) {
  (void)parameter;
  TickType_t lastWakeTime = xTaskGetTickCount();
  const TickType_t frequency = pdMS_TO_TICKS(2); // 2 ms = 500 Hz

  float vHist[3] = {0, 0, 0};
  float iHist[3] = {0, 0, 0};
  uint8_t hIdx = 0;

  double prevSampleWatts = 0.0;
  double prevSampleAmps  = 0.0;
  uint32_t prevSampleUs  = micros();

  while (true) {
    uint32_t nowUs = micros();

    // 1. Voltage Channel (GPIO 19, ADC2_CH8, 44.4k source impedance)
    // Discard 2 conversions to flush sample-and-hold charge-kick
    for (int d = 0; d < ADC_DISCARD_COUNT; d++) {
      (void)analogReadMilliVolts(PIN_VOLTAGE_ADC);
    }
    delayMicroseconds(ADC_SETTLING_DELAY_US);
    float vMvRaw = (float)analogReadMilliVolts(PIN_VOLTAGE_ADC);

    // 2. Current Channel (GPIO 1, ADC1_CH0, WCS1600 divider)
    for (int d = 0; d < ADC_DISCARD_COUNT; d++) {
      (void)analogReadMilliVolts(PIN_CURRENT_ADC);
    }
    delayMicroseconds(ADC_SETTLING_DELAY_US);
    float iMvRaw = (float)analogReadMilliVolts(PIN_CURRENT_ADC);

    // 3. 3-point Median filter for spike rejection
    vHist[hIdx] = vMvRaw;
    iHist[hIdx] = iMvRaw;
    hIdx = (hIdx + 1) % 3;

    float vMvFilt = median3(vHist[0], vHist[1], vHist[2]);
    float iMvFilt = median3(iHist[0], iHist[1], iHist[2]);

    // 4. Time-aligned physical quantity calculation
    float sampleVolts = 0.0f;
    if (jcapex_validate_cal_table(&cal.voltTable)) {
      sampleVolts = jcapex_interpolate_cal(&cal.voltTable, vMvFilt, cal.voltMultiplier / 1000.0f);
    } else {
      sampleVolts = (vMvFilt / 1000.0f) * cal.voltMultiplier;
    }
    if (sampleVolts < VOLT_MIN_DEADBAND_VOLTS) sampleVolts = 0.0f;

    float sampleSensorV = (iMvFilt / 1000.0f) * cal.currDividerRatio;
    float deltaV = sampleSensorV - cal.currZeroSensorV;
    float sampleAmps = (deltaV * 1000.0f) / cal.currMvPerAmp;

    // Signed current handling
    float filteredAmps = sampleAmps;
    if (fabsf(filteredAmps) < CURR_DEADBAND_AMPS) filteredAmps = 0.0f;
    if (!cal.allowSignedCurrent) filteredAmps = fabsf(filteredAmps);

    float sampleWatts = sampleVolts * filteredAmps;

    // 5. Trapezoidal Energy & Charge Integration at 500 Hz (Double Precision)
    if (prevSampleUs > 0 && nowUs > prevSampleUs) {
      double dtHours = (double)(nowUs - prevSampleUs) / 3600000000.0;
      double dWh = ((double)sampleWatts + prevSampleWatts) * 0.5 * dtHours;
      double dAh = ((double)filteredAmps + prevSampleAmps) * 0.5 * dtHours;

      if (dWh > 0.0) cumulativeWh += dWh;
      cumulativeAh += dAh;
    }
    prevSampleWatts = sampleWatts;
    prevSampleAmps  = filteredAmps;
    prevSampleUs    = nowUs;

    // 6. Accumulate into current sample window
    portENTER_CRITICAL(&adcMux);
    if (windowCurrent.count == 0) {
      windowCurrent.t_start_us = nowUs;
      windowCurrent.min_v_mv   = vMvFilt;
      windowCurrent.max_v_mv   = vMvFilt;
      windowCurrent.peak_i_mv  = iMvFilt;
    }
    windowCurrent.t_end_us = nowUs;
    windowCurrent.count++;
    windowCurrent.sum_v_mv += vMvFilt;
    windowCurrent.sum_i_mv += iMvFilt;
    if (vMvFilt < windowCurrent.min_v_mv)  windowCurrent.min_v_mv = vMvFilt;
    if (vMvFilt > windowCurrent.max_v_mv)  windowCurrent.max_v_mv = vMvFilt;
    if (fabsf(iMvFilt - (cal.currZeroSensorV / cal.currDividerRatio * 1000.0f)) >
        fabsf(windowCurrent.peak_i_mv - (cal.currZeroSensorV / cal.currDividerRatio * 1000.0f))) {
      windowCurrent.peak_i_mv = iMvFilt;
    }
    float zeroDev = (iMvFilt / 1000.0f * cal.currDividerRatio) - cal.currZeroSensorV;
    windowCurrent.sum_sq_i += (zeroDev * zeroDev);
    portEXIT_CRITICAL(&adcMux);

    vTaskDelayUntil(&lastWakeTime, frequency);
  }
}

// ============================================================================
// 5. NVS FLASH PERSISTENCE (WEAR-AWARE & CRC-PROTECTED)
// ============================================================================

void loadCalibrationFromFlash() {
  if (isSafeMode) {
    // In Safe Mode, strictly enforce default theoretical constants
    cal.voltMultiplier      = DEFAULT_VOLT_MULTIPLIER;
    cal.currDividerRatio    = DEFAULT_CURR_DIVIDER;
    cal.currZeroSensorV     = DEFAULT_CURR_ZERO_VOLTS;
    cal.currZeroBaselineV   = DEFAULT_CURR_ZERO_VOLTS;
    cal.currMvPerAmp        = DEFAULT_CURR_SENSITIVITY;
    cal.wheelCircumferenceM = DEFAULT_WHEEL_CIRC_M;
    cal.pulsesPerRev        = DEFAULT_PULSES_PER_REV;
    cal.allowSignedCurrent  = false;
    cal.zeroCalibrated      = false;
    memset(&cal.voltTable, 0, sizeof(cal.voltTable));
    memset(&cal.currTable, 0, sizeof(cal.currTable));
    return;
  }

  prefs.begin(NVS_NAMESPACE_CAL, false);

  bootCounter = (uint16_t)prefs.getUInt("boot_cnt", 0) + 1;
  prefs.putUInt("boot_cnt", bootCounter);

  cumulativeWh   = prefs.getDouble("wh_tot", 0.0);
  cumulativeAh   = prefs.getDouble("ah_tot", 0.0);
  lastSavedWh    = cumulativeWh;

  cal.voltMultiplier      = prefs.getFloat("v_mult", DEFAULT_VOLT_MULTIPLIER);
  cal.currDividerRatio    = prefs.getFloat("i_div",  DEFAULT_CURR_DIVIDER);
  cal.currZeroSensorV     = prefs.getFloat("i_zero", DEFAULT_CURR_ZERO_VOLTS);
  cal.currZeroBaselineV   = prefs.getFloat("i_base", DEFAULT_CURR_ZERO_VOLTS);
  cal.currMvPerAmp        = prefs.getFloat("i_sens", DEFAULT_CURR_SENSITIVITY);
  cal.wheelCircumferenceM = prefs.getFloat("w_circ", DEFAULT_WHEEL_CIRC_M);
  cal.pulsesPerRev        = prefs.getFloat("w_puls", DEFAULT_PULSES_PER_REV);
  cal.allowSignedCurrent  = prefs.getBool("i_sign",  false);
  cal.zeroCalibrated      = prefs.getBool("i_zcal",  false);

  // Load voltage multi-point table
  size_t vLen = prefs.getBytes("v_tab", &cal.voltTable, sizeof(cal.voltTable));
  if (vLen != sizeof(cal.voltTable) || !jcapex_validate_cal_table(&cal.voltTable)) {
    memset(&cal.voltTable, 0, sizeof(cal.voltTable));
  }

  // Load current multi-point table
  size_t iLen = prefs.getBytes("i_tab", &cal.currTable, sizeof(cal.currTable));
  if (iLen != sizeof(cal.currTable) || !jcapex_validate_cal_table(&cal.currTable)) {
    memset(&cal.currTable, 0, sizeof(cal.currTable));
  }

  prefs.end();

  Serial.printf("[NVS] Boot #%u | Reset: %s | Wh: %.1f | Ah: %.2f | Zero: %.4fV (%s) | Cal Table: %s\n",
                bootCounter, getResetReasonString(resetReason), cumulativeWh, cumulativeAh,
                cal.currZeroSensorV, cal.zeroCalibrated ? "Calibrated" : "Default",
                cal.voltTable.point_count > 0 ? "ACTIVE" : "NONE");
}

void saveCalibrationToFlash() {
  if (isSafeMode) {
    Serial.println(F("[NVS WARN] Writes blocked while in Safe Mode."));
    return;
  }
  prefs.begin(NVS_NAMESPACE_CAL, false);
  prefs.putFloat("v_mult", cal.voltMultiplier);
  prefs.putFloat("i_div",  cal.currDividerRatio);
  prefs.putFloat("i_zero", cal.currZeroSensorV);
  prefs.putFloat("i_base", cal.currZeroBaselineV);
  prefs.putFloat("i_sens", cal.currMvPerAmp);
  prefs.putFloat("w_circ", cal.wheelCircumferenceM);
  prefs.putFloat("w_puls", cal.pulsesPerRev);
  prefs.putBool("i_sign",  cal.allowSignedCurrent);
  prefs.putBool("i_zcal",  cal.zeroCalibrated);

  if (cal.voltTable.point_count >= 2) {
    size_t crc_payload = offsetof(JCApexCalTable, crc16);
    cal.voltTable.crc16 = jcapex_compute_crc16((const uint8_t*)&cal.voltTable, crc_payload);
    prefs.putBytes("v_tab", &cal.voltTable, sizeof(cal.voltTable));
  } else {
    prefs.remove("v_tab");
  }

  if (cal.currTable.point_count >= 2) {
    size_t crc_payload = offsetof(JCApexCalTable, crc16);
    cal.currTable.crc16 = jcapex_compute_crc16((const uint8_t*)&cal.currTable, crc_payload);
    prefs.putBytes("i_tab", &cal.currTable, sizeof(cal.currTable));
  } else {
    prefs.remove("i_tab");
  }

  prefs.end();
}

void persistEnergyToFlash(double wh, double ah) {
  if (isSafeMode) return;
  prefs.begin(NVS_NAMESPACE_CAL, false);
  prefs.putDouble("wh_tot", wh);
  prefs.putDouble("ah_tot", ah);
  prefs.end();
}

// ============================================================================
// 6. SENSORS & ACCURACY ENGINES
// ============================================================================

void zeroCurrentSensor(bool saveToNvs) {
  Serial.println(F("[CAL] Sampling current sensor 0A baseline (motor MUST be OFF)..."));

  float accumPinV = 0.0f;
  for (int i = 0; i < 30; i++) {
    accumPinV += (float)analogReadMilliVolts(PIN_CURRENT_ADC) / 1000.0f;
    delay(5);
  }
  float avgPinV = accumPinV / 30.0f;
  float candidateZeroV = avgPinV * cal.currDividerRatio;

  // Sanity check: WCS1600 0A baseline must fall between 2.15V and 2.85V
  if (candidateZeroV < CURR_ZERO_WINDOW_MIN_V || candidateZeroV > CURR_ZERO_WINDOW_MAX_V) {
    Serial.printf("[CAL ERR] Refused ZERO: Raw sensor %.3fV deviates from plausible 0A baseline (%.2f-%.2fV)!\n",
                  candidateZeroV, CURR_ZERO_WINDOW_MIN_V, CURR_ZERO_WINDOW_MAX_V);
    Serial.println(F("[CAL ERR] Ensure motor load is 0A before zeroing. Saved baseline retained."));
    zeroConfirmationActive = false;
    return;
  }

  cal.currZeroSensorV   = candidateZeroV;
  cal.currZeroBaselineV = candidateZeroV;
  cal.zeroCalibrated    = true;
  smoothedAmps          = 0.0f;
  currentAmps           = 0.0f;

  if (saveToNvs && !isSafeMode) {
    saveCalibrationToFlash();
  }

  Serial.printf("[CAL OK] New Zero Baseline = %.4f V (GPIO 1 Pin = %.4f V) Saved.\n",
                cal.currZeroSensorV, avgPinV);

  zeroConfirmationActive = true;
  zeroConfirmExpiresMs   = millis() + 2500UL;
}

/**
 * S8: Slow, bounded zero drift tracker.
 * Only adapts when the car is verified stationary (Hall speed = 0 for > 5s and load < 0.25A).
 * Capped to max +/- 60 mV drift from the calibrated zero baseline so a fault cannot walk the zero away.
 */
void updateBoundedZeroDrift(float rawSensorV) {
  static uint32_t stationaryStartMs = 0;
  uint32_t nowMs = millis();

  if (speedHallMph == 0.0f && fabsf(currentAmps) < 0.25f) {
    if (stationaryStartMs == 0) {
      stationaryStartMs = nowMs;
    } else if (nowMs - stationaryStartMs >= 5000UL) {
      // Stationary confirmed for 5 seconds: slow bounded adaptation
      float driftFromBaselineMv = (rawSensorV - cal.currZeroBaselineV) * 1000.0f;
      if (fabsf(driftFromBaselineMv) <= CURR_ZERO_MAX_DRIFT_MV) {
        cal.currZeroSensorV = (0.995f * cal.currZeroSensorV) + (0.005f * rawSensorV);
      }
    }
  } else {
    stationaryStartMs = 0;
  }
}

/**
 * T2: Speed, distance, and Hall/GPS fusion engine.
 */
void updateSpeedAndDistance() {
  noInterrupts();
  uint32_t lastPulseUs = isrLastPulseUs;
  uint32_t intervalUs  = isrPulseIntervalUs;
  uint32_t totalPulses = isrTotalPulses;
  interrupts();

  uint32_t nowUs = micros();
  uint32_t ageUs = (lastPulseUs > 0) ? (nowUs - lastPulseUs) : 99999999UL;

  // 1. Raw Hall speed
  float rawHallMph = 0.0f;
  if (lastPulseUs > 0 && intervalUs > 0 && ageUs <= HALL_STOP_TIMEOUT_US) {
    uint32_t effectiveUs = (ageUs > intervalUs) ? ageUs : intervalUs;
    float revPerSec = (1000000.0f / (float)effectiveUs) / cal.pulsesPerRev;
    float speedMps  = revPerSec * cal.wheelCircumferenceM;
    rawHallMph      = speedMps * 2.236936f;
  }
  speedHallMph = rawHallMph;

  // 2. Odometer calculation (Double precision)
  cumulativeOdoMeters = (double)totalPulses * ((double)cal.wheelCircumferenceM / (double)cal.pulsesPerRev);

  // 3. Glitch rejection & Alpha-Beta Speed Filter (T2)
#if FEATURE_KALMAN_SPEED
  if (rawHallMph > 0.0f) {
    float dtS = (lastHallPulseTimestampUs > 0) ? (float)(nowUs - lastHallPulseTimestampUs) / 1000000.0f : 0.2f;
    if (dtS > 0.01f && dtS < 1.0f) {
      float dSpeed = rawHallMph - lastHallFilteredMph;
      float accelMphS = dSpeed / dtS;

      // Reject impossible accelerations (> 65 mph/s ~ 3g)
      if (fabsf(accelMphS) > SPEED_MAX_ACCEL_MPH_PER_S) {
        // Coast filter forward with bounded accel
        rawHallMph = lastHallFilteredMph + copysignf(SPEED_MAX_ACCEL_MPH_PER_S * dtS, dSpeed);
      }
    }
    // Alpha-beta filter update
    lastHallFilteredMph = (0.75f * rawHallMph) + (0.25f * lastHallFilteredMph);
    lastHallPulseTimestampUs = nowUs;
  } else {
    lastHallFilteredMph = 0.0f;
  }
#else
  lastHallFilteredMph = rawHallMph;
#endif

  // 4. GPS Speed & Fusion
  speedGpsMph = (gps.speed.isValid() && gps.location.age() <= 5000) ? (float)gps.speed.mph() : 0.0f;

  if (speedGpsMph > 0.0f && lastHallFilteredMph > 0.0f) {
    // Both available: blend with variance weighting
    fusedSpeedMph = (0.65f * lastHallFilteredMph) + (0.35f * speedGpsMph);
    speedSigmaMph = 0.25f;

    // Detect wheel slip / lockup
    if (fabsf(lastHallFilteredMph - speedGpsMph) > SPEED_SLIP_THRESHOLD_MPH && fusedSpeedMph > 8.0f) {
      activeStatusFlags |= JCAPEX_FLAG_WHEEL_SLIP;
    }
  } else if (lastHallFilteredMph > 0.0f) {
    fusedSpeedMph = lastHallFilteredMph;
    speedSigmaMph = 0.40f;
  } else {
    fusedSpeedMph = speedGpsMph;
    speedSigmaMph = 0.80f;
  }

  if (totalPulses > 0) {
    activeStatusFlags |= JCAPEX_FLAG_HALL_VALID;
  }
}

/**
 * T3: State-of-Charge (SoC) & Internal Resistance Estimator.
 */
void updateBatteryEstimates() {
#if FEATURE_SOC_ESTIMATOR
  static float vRestEstimated = 52.8f;

  // Track resting OCV during low-load intervals (< 0.6A)
  if (fabsf(currentAmps) < 0.6f && batteryVolts > 40.0f) {
    vRestEstimated = (0.95f * vRestEstimated) + (0.05f * batteryVolts);
  }

  // Estimate internal resistance under load (> 10A)
  if (currentAmps > 10.0f && vRestEstimated > batteryVolts) {
    float r_ohm = (vRestEstimated - batteryVolts) / currentAmps;
    float r_mohm = r_ohm * 1000.0f;
    if (r_mohm > 10.0f && r_mohm < 500.0f) {
      // Valid battery Ri
      // r_int_mohm = r_mohm;
    }
  }

  // Coulomb-counted SoC
  double consumedAh = cumulativeAh;
  float socAh = 100.0f - (float)((consumedAh / BATTERY_NOMINAL_CAP_AH) * 100.0);
  if (socAh < 0.0f) socAh = 0.0f;
  if (socAh > 100.0f) socAh = 100.0f;

  // Voltage-derived SoC (48V pack OCV table)
  float socV = 0.0f;
  if (!(activeStatusFlags & JCAPEX_FLAG_VOLT_CLIPPED)) {
    if (vRestEstimated >= 54.0f) socV = 100.0f;
    else if (vRestEstimated >= 52.8f) socV = 90.0f + 10.0f * ((vRestEstimated - 52.8f) / 1.2f);
    else if (vRestEstimated >= 51.5f) socV = 50.0f + 40.0f * ((vRestEstimated - 51.5f) / 1.3f);
    else if (vRestEstimated >= 48.0f) socV = 15.0f + 35.0f * ((vRestEstimated - 48.0f) / 3.5f);
    else if (vRestEstimated >= 44.0f) socV = 0.0f + 15.0f * ((vRestEstimated - 44.0f) / 4.0f);
    else socV = 0.0f;

    // Divergence check: if Coulomb and Voltage SoC diverge by > 18%
    if (fabsf(socAh - socV) > 18.0f && cumulativeWh > 50.0) {
      activeStatusFlags |= JCAPEX_FLAG_SOC_DRIFT;
    }
  }
#endif
}

/**
 * Harvests published ADC window from Core 0 sampling task.
 */
void processTelemetryWindow() {
  portENTER_CRITICAL(&adcMux);
  windowPublished = windowCurrent;
  memset(&windowCurrent, 0, sizeof(windowCurrent));
  portEXIT_CRITICAL(&adcMux);

  if (windowPublished.count == 0) return;

  cumulativeEnergyWindows++;

  // 1. Raw Mean Millivolts
  float rawVMvMean = windowPublished.sum_v_mv / (float)windowPublished.count;
  float rawIMvMean = windowPublished.sum_i_mv / (float)windowPublished.count;
  rawBattPinVolts  = rawVMvMean / 1000.0f;
  rawCurrPinVolts  = rawIMvMean / 1000.0f;

  // 2. Battery Voltage (Piecewise Calibrated)
  activeStatusFlags = 0;
  if (rawBattPinVolts >= VOLT_SATURATION_PIN_VOLTS) {
    activeStatusFlags |= JCAPEX_FLAG_VOLT_CLIPPED;
  }

  if (jcapex_validate_cal_table(&cal.voltTable)) {
    batteryVolts = jcapex_interpolate_cal(&cal.voltTable, rawVMvMean, cal.voltMultiplier / 1000.0f);
    activeStatusFlags |= JCAPEX_FLAG_CAL_ACTIVE;
  } else {
    batteryVolts = rawBattPinVolts * cal.voltMultiplier;
  }
  if (batteryVolts < VOLT_MIN_DEADBAND_VOLTS) batteryVolts = 0.0f;
  if (batteryVolts > 0.0f && batteryVolts < VOLT_LOW_ALARM_THRESHOLD) {
    activeStatusFlags |= JCAPEX_FLAG_LOW_VOLTAGE;
  }

  // 3. Tractive Current (Signed, Bounded Zero Drift)
  float rawSensorV = rawCurrPinVolts * cal.currDividerRatio;
  updateBoundedZeroDrift(rawSensorV);

  float deltaV = rawSensorV - cal.currZeroSensorV;
  float rawAmps = (deltaV * 1000.0f) / cal.currMvPerAmp;

  if (rawAmps < 0.0f) {
    activeStatusFlags |= JCAPEX_FLAG_REGEN_ACTIVE;
  }

  float measuredAmps = cal.allowSignedCurrent ? rawAmps : fabsf(rawAmps);
  smoothedAmps = (CURR_EMA_ALPHA * measuredAmps) + ((1.0f - CURR_EMA_ALPHA) * smoothedAmps);
  currentAmps  = (fabsf(smoothedAmps) < CURR_DEADBAND_AMPS) ? 0.0f : smoothedAmps;

  if (fabsf(currentAmps) >= 100.0f || rawCurrPinVolts >= 3.10f) {
    activeStatusFlags |= JCAPEX_FLAG_CURR_SATURATED;
  }
  if (cal.zeroCalibrated) {
    activeStatusFlags |= JCAPEX_FLAG_ZERO_VALID;
  }
  if (isSafeMode) {
    activeStatusFlags |= JCAPEX_FLAG_SAFE_MODE;
  }

  powerWatts = batteryVolts * currentAmps;

  // 4. Update Speed & Kinematics
  updateSpeedAndDistance();

  // 5. Battery State-of-Charge & Health
  updateBatteryEstimates();

  // 6. Data Quality Score (0..100)
  dataQualityScore = 100;
  if (activeStatusFlags & JCAPEX_FLAG_VOLT_CLIPPED)   dataQualityScore -= 30;
  if (activeStatusFlags & JCAPEX_FLAG_CURR_SATURATED) dataQualityScore -= 25;
  if (!(activeStatusFlags & JCAPEX_FLAG_ZERO_VALID))  dataQualityScore -= 15;
  if (!(activeStatusFlags & JCAPEX_FLAG_GPS_VALID))   dataQualityScore -= 10;
  if (activeStatusFlags & JCAPEX_FLAG_WHEEL_SLIP)     dataQualityScore -= 10;
  if (activeStatusFlags & JCAPEX_FLAG_SOC_DRIFT)      dataQualityScore -= 10;

  // 7. Persist Cumulative Totals on Safe Cadence
  uint32_t nowMs = millis();
  if (nowMs - lastWhSaveMs >= WH_SAVE_CADENCE_MS || (cumulativeWh - lastSavedWh >= WH_SAVE_DELTA_THRESHOLD)) {
    persistEnergyToFlash(cumulativeWh, cumulativeAh);
    lastWhSaveMs = nowMs;
    lastSavedWh  = cumulativeWh;
  }
}

void serviceGPS() {
  while (Serial1.available() > 0) {
    gps.encode(Serial1.read());
  }

  if (gps.location.isValid() && gps.location.age() <= 5000) {
    activeStatusFlags |= JCAPEX_FLAG_GPS_VALID;
  }
}

// ============================================================================
// 7. RADIO ENGINE (ASYNC TRANSMIT & DUAL-TIER PACKET SELECTION)
// ============================================================================

void initLoRaRadio() {
  int state = -1;
  for (int attempt = 1; attempt <= LORA_INIT_MAX_ATTEMPTS; attempt++) {
    state = radio.begin(LORA_FREQUENCY_MHZ, LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
                        LORA_CODING_RATE, LORA_SYNC_WORD, LORA_TX_POWER_DBM, LORA_PREAMBLE_LEN);
    if (state == RADIOLIB_ERR_NONE) break;
    Serial.printf("[LORA] Init attempt %d/%d failed (code %d). Retrying...\n", attempt, LORA_INIT_MAX_ATTEMPTS, state);
    delay(200 * attempt);
  }

  if (state == RADIOLIB_ERR_NONE) {
    radio.setCurrentLimit(LORA_CURRENT_LIMIT_MA);
    radio.setDio1Action(onLoraTxDoneISR);
    Serial.println(F("[LORA OK] SX1262 915MHz LoRa Transmitter Ready."));
  } else {
    Serial.printf("[LORA FATAL] SX1262 init failed permanently (code %d). Rebooting in 5s...\n", state);
    showFatalErrorOLED("LORA INIT FAILED", state);
    delay(5000);
    ESP.restart();
  }
}

void transmitTelemetryPacket() {
  uint32_t nowMs = millis();

  // 1. Reap previous transmission
  if (loraTransmitting) {
    if (loraTxDoneFlag) {
      loraTxDoneFlag   = false;
      loraTransmitting = false;
      radio.finishTransmit();
      txOkCount++;
    } else if (nowMs - loraTxStartMs > LORA_TX_TIMEOUT_MS) {
      txTimeoutCount++;
      loraTransmitting = false;
      loraTxDoneFlag   = false;
      radio.standby();
      Serial.println(F("[LORA WARN] Transmit timeout! Resetting radio to standby."));
    } else {
      return; // Radio busy
    }
  }

  // 2. Populate unified telemetry representation
  JCApexTelemetry telem;
  memset(&telem, 0, sizeof(telem));
  telem.seq             = sequenceNumber;
  telem.boot_count      = bootCounter;
  telem.uptime_ms       = nowMs;
  telem.t_start_us      = windowPublished.t_start_us;
  telem.t_end_us        = windowPublished.t_end_us;
  telem.gps_utc_time    = gps.time.isValid() ? (uint32_t)gps.time.value() : 0;

  telem.raw_v_mv        = (windowPublished.count > 0) ? (windowPublished.sum_v_mv / (float)windowPublished.count) : (rawBattPinVolts * 1000.0f);
  telem.raw_i_mv        = (windowPublished.count > 0) ? (windowPublished.sum_i_mv / (float)windowPublished.count) : (rawCurrPinVolts * 1000.0f);
  telem.sample_count    = (uint16_t)windowPublished.count;
  telem.cal_version     = cal.voltTable.version;
  telem.sampling_cfg    = JCAPEX_SAMPLING_CFG_VERSION;
  telem.zero_offset_mv  = (cal.currZeroSensorV / cal.currDividerRatio) * 1000.0f;

  telem.lat             = (gps.location.isValid() && (activeStatusFlags & JCAPEX_FLAG_GPS_VALID)) ? gps.location.lat() : 0.0;
  telem.lng             = (gps.location.isValid() && (activeStatusFlags & JCAPEX_FLAG_GPS_VALID)) ? gps.location.lng() : 0.0;
  telem.gps_speed_mph   = speedGpsMph;
  telem.hall_speed_mph  = speedHallMph;
  telem.fused_speed_mph = fusedSpeedMph;
  telem.speed_sigma_mph = speedSigmaMph;

  telem.volts           = batteryVolts;
  telem.v_min           = (windowPublished.count > 0) ? (windowPublished.min_v_mv / 1000.0f * cal.voltMultiplier) : batteryVolts;
  telem.v_max           = (windowPublished.count > 0) ? (windowPublished.max_v_mv / 1000.0f * cal.voltMultiplier) : batteryVolts;
  telem.amps            = currentAmps;
  telem.i_peak          = (windowPublished.count > 0) ? (((windowPublished.peak_i_mv / 1000.0f * cal.currDividerRatio) - cal.currZeroSensorV) * 1000.0f / cal.currMvPerAmp) : currentAmps;
  telem.i_rms           = (windowPublished.count > 0) ? (sqrtf(windowPublished.sum_sq_i / (float)windowPublished.count) * 1000.0f / cal.currMvPerAmp) : fabsf(currentAmps);
  telem.watts           = powerWatts;

  // Cumulative Totals (Never Deltas!)
  telem.wh_total        = cumulativeWh;
  telem.ah_total        = cumulativeAh;
  telem.odo_pulses      = isrTotalPulses;
  telem.odo_meters      = cumulativeOdoMeters;
  telem.energy_windows  = cumulativeEnergyWindows;

  telem.sats            = gps.satellites.isValid() ? (uint8_t)gps.satellites.value() : 0;
  telem.hdop            = gps.hdop.isValid() ? (float)gps.hdop.hdop() : 99.0f;
  telem.temp_c          = (int8_t)temperatureRead(); // ESP32 internal die temp (T5)
  telem.quality_score   = dataQualityScore;
  telem.status_flags    = activeStatusFlags;

  // 3. Select Wire Tier (T1 Trace vs Compact)
  size_t packedBytes = 0;
#if FEATURE_TRACE_PACKET
  packedBytes = jcapex_pack_trace(&telem, txWireBuffer, sizeof(txWireBuffer));
#else
  packedBytes = jcapex_pack_compact(&telem, txWireBuffer, sizeof(txWireBuffer));
#endif

  if (packedBytes == 0) {
    Serial.println(F("[TX ERR] Protocol pack failure!"));
    return;
  }

  // 4. Transmit without race condition
  loraTxDoneFlag = false;
  loraTxStartMs  = nowMs;

  lastLoraState = radio.startTransmit(txWireBuffer, packedBytes);
  if (lastLoraState == RADIOLIB_ERR_NONE) {
    loraTransmitting = true;
    sequenceNumber++;
  } else {
    txErrCount++;
    activeStatusFlags |= JCAPEX_FLAG_SENSOR_FAULT;
    Serial.printf("[TX ERR] startTransmit failed (code %d)\n", lastLoraState);
  }
}

// ============================================================================
// 8. OLED DISPLAY ENGINE (NON-BLOCKING 400kHz FAST-MODE)
// ============================================================================

void initOLED() {
  pinMode(PIN_VEXT, OUTPUT);
  digitalWrite(PIN_VEXT, LOW); // Enable 3.3V power to OLED
  delay(50);

  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setClock(OLED_I2C_CLOCK);

  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledReady = true;
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("JC-APEX TRANSMITTER"));
    display.setCursor(0, 14);
    display.println(F("Firmware v3.1 Race"));
    display.setCursor(0, 28);
    display.println(F("High-Rate Core 0 Active"));
    display.display();
  }
}

void showFatalErrorOLED(const char* title, int errorCode) {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("!!! CRITICAL ERROR !!!"));
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  display.setCursor(0, 16);
  display.println(title);
  display.setCursor(0, 30);
  display.printf("Error Code: %d\n", errorCode);
  display.setCursor(0, 44);
  display.println(F("Auto Reboot in 5s..."));
  display.display();
}

void renderOLED() {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  uint32_t nowMs = millis();

  // Zero confirmation modal banner
  if (zeroConfirmationActive && nowMs < zeroConfirmExpiresMs) {
    display.setTextSize(1);
    display.setCursor(0, 10);
    display.println(F("===================="));
    display.println(F(" CURRENT ZEROED OK "));
    display.printf(" Baseline: %.4f V\n", cal.currZeroSensorV);
    display.println(F(" Saved to NVS Flash "));
    display.println(F("===================="));
    display.display();
    return;
  } else {
    zeroConfirmationActive = false;
  }

  // Safe Mode Warning Header
  if (isSafeMode) {
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("*** SAFE MODE ***"));
    display.setCursor(0, 12);
    display.printf("Reboots: %u | Default Cal", rapidResetCount);
    display.setCursor(0, 24);
    display.printf("%5.1fV | %5.2fA | %.0fW", batteryVolts, currentAmps, powerWatts);
    display.setCursor(0, 36);
    display.printf("Spd:%.1f | Wh:%.1f", fusedSpeedMph, cumulativeWh);
    display.setCursor(0, 48);
    display.println(F("Send 'SAFE_RESET' CLI"));
    display.display();
    return;
  }

  if (oledCurrentPage == 0) {
    // ------------------------------------------------------------------------
    // PAGE 1: DRIVER & PIT DASHBOARD
    // ------------------------------------------------------------------------
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("TX #%u | SAT:%u", sequenceNumber, gps.satellites.isValid() ? gps.satellites.value() : 0);

    display.setCursor(84, 0);
    if (activeStatusFlags & JCAPEX_FLAG_VOLT_CLIPPED) {
      display.print(F("[CLIP]"));
    } else if (activeStatusFlags & JCAPEX_FLAG_LOW_VOLTAGE) {
      display.print(F("[LOW!]"));
    } else if (activeStatusFlags & JCAPEX_FLAG_WHEEL_SLIP) {
      display.print(F("[SLIP]"));
    } else if (activeStatusFlags & JCAPEX_FLAG_GPS_VALID) {
      display.print(F("[LOCK]"));
    } else {
      display.print(F("[WAIT]"));
    }
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    // Row 1: Pack Volts & Amps
    display.setCursor(0, 12);
    display.printf("%5.1fV | %5.2fA", batteryVolts, currentAmps);

    // Row 2: Large Power Readout
    display.setCursor(0, 23);
    display.setTextSize(2);
    if (powerWatts >= 1000.0f) {
      display.printf("%.2f kW", powerWatts / 1000.0f);
    } else {
      display.printf("%.0f W", powerWatts);
    }

    // Row 3: Fused Speed & Cumulative Wh / Ah
    display.setTextSize(1);
    display.setCursor(0, 43);
    display.printf("%.1fmph|%.0fWh|%.1fAh", fusedSpeedMph, cumulativeWh, cumulativeAh);

    // Row 4: Status Footer
    display.setCursor(0, 55);
    display.printf("Q:%u%% TX:%u %s", dataQualityScore, txOkCount,
                   (lastLoraState == RADIOLIB_ERR_NONE) ? (cal.voltTable.point_count > 0 ? "CAL" : "OK") : "ERR");

  } else {
    // ------------------------------------------------------------------------
    // PAGE 2: HARDWARE & SENSOR DIAGNOSTICS
    // ------------------------------------------------------------------------
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("DIAG | Boot#%u | %dC", bootCounter, (int)temperatureRead());
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    display.setCursor(0, 12);
    display.printf("P19(Bat): %.3fV (%s)", rawBattPinVolts,
                   (rawBattPinVolts >= VOLT_SATURATION_PIN_VOLTS) ? "SAT!" : "OK");

    display.setCursor(0, 22);
    display.printf("P1 (Cur): %.3fV", rawCurrPinVolts);

    display.setCursor(0, 32);
    display.printf("0A Base : %.4f V", cal.currZeroSensorV);

    display.setCursor(0, 42);
    display.printf("Odo: %.1f m (%lu)", cumulativeOdoMeters, isrTotalPulses);

    display.setCursor(0, 54);
    display.printf("ADC: 500Hz | T-O: %u", txTimeoutCount);
  }

  display.display();
}

// ============================================================================
// 9. BUTTON SERVICE
// ============================================================================

void serviceUserButton() {
  bool isDown = (digitalRead(PIN_USR_BUTTON) == LOW);
  uint32_t nowMs = millis();

  if (isDown && !btnWasDown) {
    btnWasDown = true;
    btnPressStartMs = nowMs;
  } else if (!isDown && btnWasDown) {
    btnWasDown = false;
    uint32_t durationMs = nowMs - btnPressStartMs;

    if (durationMs >= 3000UL) {
      Serial.println(F("[BTN] Long press -> Triggering zeroCurrentSensor(true)..."));
      zeroCurrentSensor(true);
    } else if (durationMs >= 50UL) {
      oledCurrentPage = (oledCurrentPage + 1) % 2;
    }
  }
}

// ============================================================================
// 10. NON-BLOCKING SERIAL CLI & A/B DIAG MODE (P4, T1, T5)
// ============================================================================

void printAbDiagComparison() {
  // Legacy trimmed-mean calculation (Mode A)
  float rawVMv = (windowPublished.count > 0) ? (windowPublished.sum_v_mv / (float)windowPublished.count) : (rawBattPinVolts * 1000.0f);
  float rawIMv = (windowPublished.count > 0) ? (windowPublished.sum_i_mv / (float)windowPublished.count) : (rawCurrPinVolts * 1000.0f);

  float vOld = (rawVMv / 1000.0f) * cal.voltMultiplier;
  float iOld = fabsf((rawIMv / 1000.0f * cal.currDividerRatio) - cal.currZeroSensorV) * 1000.0f / cal.currMvPerAmp;

  // New Algorithm (Mode B)
  float vNew = batteryVolts;
  float iNew = currentAmps;

  float vNoiseMv = (windowPublished.max_v_mv - windowPublished.min_v_mv);
  float iRms = (windowPublished.count > 0) ? (sqrtf(windowPublished.sum_sq_i / (float)windowPublished.count) * 1000.0f / cal.currMvPerAmp) : 0.0f;

  Serial.println(F("\n===================== A/B DIAGNOSTIC AUDIT ====================="));
  Serial.printf("  VOLTAGE : Old=%.2f V | New=%.2f V | Delta=%+.2f V | P19=%.4f V\n",
                vOld, vNew, vNew - vOld, rawBattPinVolts);
  Serial.printf("  CURRENT : Old=%.2f A | New=%.2f A | Delta=%+.2f A | P1=%.4f V\n",
                iOld, iNew, iNew - iOld, rawCurrPinVolts);
  Serial.printf("  NOISE   : V_span=%.1f mV | I_RMS=%.2f A | Core0 Samples=%u\n",
                vNoiseMv, iRms, windowPublished.count);
  Serial.printf("  TABLES  : V_Cal=%s (%u pts) | I_Cal=%s (%u pts) | ZeroBase=%.4f V\n",
                cal.voltTable.point_count >= 2 ? "ACTIVE" : "LINEAR", cal.voltTable.point_count,
                cal.currTable.point_count >= 2 ? "ACTIVE" : "LINEAR", cal.currTable.point_count,
                cal.currZeroSensorV);
  Serial.println(F("================================================================\n"));
}

void printCalibrationStatus() {
  Serial.println(F("\n================= JC-APEX TRANSMITTER STATUS ================="));
  Serial.printf("  Firmware Version      : v3.1-race\n");
  Serial.printf("  Safe Mode Status      : %s (Reboots: %u)\n", isSafeMode ? "ACTIVE" : "OFF", rapidResetCount);
  Serial.printf("  Boot Counter          : %u | Reset Reason: %s\n", bootCounter, getResetReasonString(resetReason));
  Serial.printf("  Uptime                : %lu ms | Die Temp: %d C\n", millis(), (int)temperatureRead());
  Serial.println(F("----------------------- ELECTRICAL ---------------------------"));
  Serial.printf("  Battery Pin (GPIO 19) : %.4f V (Saturation Limit: %.2f V)\n", rawBattPinVolts, VOLT_SATURATION_PIN_VOLTS);
  Serial.printf("  Voltage Multiplier    : %.4f | Headroom Limit: %.2f V\n", cal.voltMultiplier, VOLT_SATURATION_PIN_VOLTS * cal.voltMultiplier);
  Serial.printf("  Calculated Pack Volts : %.2f V (%s)\n", batteryVolts, cal.voltTable.point_count >= 2 ? "Multi-Point CAL" : "Linear");
  Serial.printf("  Current Pin (GPIO 1)  : %.4f V (Sensor Vout: %.4f V)\n", rawCurrPinVolts, rawCurrPinVolts * cal.currDividerRatio);
  Serial.printf("  0A Baseline / Drift   : %.4f V (Base: %.4f V) | Sensitivity: %.2f mV/A\n",
                cal.currZeroSensorV, cal.currZeroBaselineV, cal.currMvPerAmp);
  Serial.printf("  Measured Current      : %.2f A (Signed Mode: %s)\n", currentAmps, cal.allowSignedCurrent ? "YES" : "NO");
  Serial.printf("  Power / Cumulative    : %.1f W | %.2f Wh | %.3f Ah\n", powerWatts, cumulativeWh, cumulativeAh);
  Serial.println(F("----------------------- KINEMATICS ---------------------------"));
  Serial.printf("  Wheel Circumference   : %.3f meters | Pulses/Rev: %.0f\n", cal.wheelCircumferenceM, cal.pulsesPerRev);
  Serial.printf("  Speed (Hall/GPS/Fused): %.1f / %.1f / %.1f mph | Sigma: %.2f mph\n",
                speedHallMph, speedGpsMph, fusedSpeedMph, speedSigmaMph);
  Serial.printf("  Odometer Pulses/Dist  : %lu pulses | %.1f meters\n", isrTotalPulses, cumulativeOdoMeters);
  Serial.println(F("----------------------- MULTI-POINT CALIBRATION ---------------"));
  Serial.printf("  Voltage Table Points  : %u / 8\n", cal.voltTable.point_count);
  for (uint8_t i = 0; i < cal.voltTable.point_count; i++) {
    Serial.printf("    [%u] Raw: %6.1f mV -> True: %5.2f V\n", i, cal.voltTable.points[i].raw_mv, cal.voltTable.points[i].true_val);
  }
  Serial.printf("  Current Table Points  : %u / 8\n", cal.currTable.point_count);
  for (uint8_t i = 0; i < cal.currTable.point_count; i++) {
    Serial.printf("    [%u] Raw: %6.1f mV -> True: %5.2f A\n", i, cal.currTable.points[i].raw_mv, cal.currTable.points[i].true_val);
  }
  Serial.println(F("==============================================================\n"));
}

void executeCommand(char* cmd) {
  while (*cmd == ' ' || *cmd == '\t') cmd++;
  int len = strlen(cmd);
  while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\r' || cmd[len - 1] == '\n')) {
    cmd[--len] = '\0';
  }
  if (len == 0) return;

  char upperCmd[32];
  size_t i = 0;
  while (cmd[i] != '\0' && cmd[i] != ' ' && cmd[i] != '=' && i < sizeof(upperCmd) - 1) {
    upperCmd[i] = (char)toupper((unsigned char)cmd[i]);
    i++;
  }
  upperCmd[i] = '\0';

  if (strcmp(upperCmd, "DIAG") == 0 || strcmp(upperCmd, "AB_MODE") == 0) {
    printAbDiagComparison();
  } else if (strcmp(upperCmd, "STATUS") == 0) {
    printCalibrationStatus();
  } else if (strcmp(upperCmd, "V") == 0 && cmd[i] == '=') {
    float trueVolts = strtof(&cmd[i + 1], nullptr);
    float pinV = rawBattPinVolts;
    if (trueVolts > 1.0f && pinV > 0.05f) {
      cal.voltMultiplier = trueVolts / pinV;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] V_mult=%.4f (True=%.2fV, Pin=%.4fV)\n", cal.voltMultiplier, trueVolts, pinV);
    }
  } else if (strcmp(upperCmd, "I") == 0 && cmd[i] == '=') {
    float trueAmps = strtof(&cmd[i + 1], nullptr);
    float sensorV = rawCurrPinVolts * cal.currDividerRatio;
    float deltaMv = fabsf(sensorV - cal.currZeroSensorV) * 1000.0f;
    if (trueAmps > 0.5f && deltaMv > 5.0f) {
      cal.currMvPerAmp = deltaMv / trueAmps;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] Sensitivity=%.3f mV/A (True=%.2fA, Delta=%.1f mV)\n", cal.currMvPerAmp, trueAmps, deltaMv);
    }
  } else if (strcmp(upperCmd, "CALV") == 0) {
    float trueV = strtof(&cmd[i], nullptr);
    if (trueV > 5.0f && trueV < 70.0f && cal.voltTable.point_count < JCAPEX_MAX_CAL_POINTS) {
      float rawMv = rawBattPinVolts * 1000.0f;
      uint8_t idx = cal.voltTable.point_count++;
      cal.voltTable.points[idx] = { rawMv, trueV };
      cal.voltTable.version = 1;
      cal.voltTable.sampling_cfg_ver = JCAPEX_SAMPLING_CFG_VERSION;
      saveCalibrationToFlash();
      Serial.printf("[CALV ADDED] Point #%u: Raw=%.1f mV -> True=%.2f V\n", idx, rawMv, trueV);
    }
  } else if (strcmp(upperCmd, "CALI") == 0) {
    float trueA = strtof(&cmd[i], nullptr);
    if (fabsf(trueA) <= 100.0f && cal.currTable.point_count < JCAPEX_MAX_CAL_POINTS) {
      float rawMv = rawCurrPinVolts * 1000.0f;
      uint8_t idx = cal.currTable.point_count++;
      cal.currTable.points[idx] = { rawMv, trueA };
      cal.currTable.version = 1;
      cal.currTable.sampling_cfg_ver = JCAPEX_SAMPLING_CFG_VERSION;
      saveCalibrationToFlash();
      Serial.printf("[CALI ADDED] Point #%u: Raw=%.1f mV -> True=%.2f A\n", idx, rawMv, trueA);
    }
  } else if (strcmp(upperCmd, "CAL_CLEAR") == 0) {
    memset(&cal.voltTable, 0, sizeof(cal.voltTable));
    memset(&cal.currTable, 0, sizeof(cal.currTable));
    saveCalibrationToFlash();
    Serial.println(F("[CAL] All multi-point tables cleared. Linear fallback active."));
  } else if (strcmp(upperCmd, "CAL_LOG") == 0) {
    calLogModeActive = !calLogModeActive;
    Serial.printf("[CAL_LOG] Logging mode: %s\n", calLogModeActive ? "ENABLED (Dumping raw mV every 2s)" : "DISABLED");
  } else if (strcmp(upperCmd, "ZERO") == 0) {
    zeroCurrentSensor(true);
  } else if (strcmp(upperCmd, "RESET_WH") == 0) {
    cumulativeWh = 0.0;
    cumulativeAh = 0.0;
    lastSavedWh  = 0.0;
    persistEnergyToFlash(0.0, 0.0);
    Serial.println(F("[ENERGY RESET] Cumulative Wh and Ah reset to 0.0 in NVS."));
  } else if (strcmp(upperCmd, "SAFE_RESET") == 0) {
    clearSafeMode();
  } else if (strcmp(upperCmd, "REBOOT") == 0) {
    Serial.println(F("[SYS] Rebooting MCU on command..."));
    delay(200);
    ESP.restart();
  } else {
    Serial.printf("[CLI] Command: '%s'. Valid: DIAG, STATUS, V=, I=, CALV, CALI, CAL_CLEAR, CAL_LOG, ZERO, RESET_WH, SAFE_RESET, REBOOT\n", cmd);
  }
}

void serviceSerialCLI() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (serialLinePos > 0) {
        serialLineBuffer[serialLinePos] = '\0';
        executeCommand(serialLineBuffer);
        serialLinePos = 0;
      }
    } else if (serialLinePos < sizeof(serialLineBuffer) - 1) {
      serialLineBuffer[serialLinePos++] = c;
    }
  }
}

// ============================================================================
// 11. SETUP & MAIN EXECUTION
// ============================================================================

void setup() {
  Serial.begin(115200);
  delay(300);

  resetReason = esp_reset_reason();

  Serial.println(F("\n========================================================"));
  Serial.println(F("   JC-APEX ELECTRATHON TELEMETRY TRANSMITTER (v3.1)     "));
  Serial.println(F("   HARDWARE FROZEN | HIGH-RATE SAMPLING & TRACEABILITY   "));
  Serial.println(F("========================================================"));

  // P3: Safe Mode Boot Guard
  checkSafeModeBootGuard();

  // Isolate Heltec V3 onboard battery sense FET from GPIO 1 (Hold GPIO 37 HIGH)
  pinMode(PIN_HELTEC_ADC_CTRL, OUTPUT);
  digitalWrite(PIN_HELTEC_ADC_CTRL, HIGH);

  // User PRG Button (GPIO 0)
  pinMode(PIN_USR_BUTTON, INPUT_PULLUP);

  // Configure ESP32-S3 SAR ADC: 12-bit resolution, 11 dB attenuation (~3.1V full scale)
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_CURRENT_ADC, ADC_11db);
  analogSetPinAttenuation(PIN_VOLTAGE_ADC, ADC_11db);

  // Initialize Onboard OLED (400 kHz fast mode)
  initOLED();

  // Load Calibration and restore Wh/Ah state from NVS
  loadCalibrationFromFlash();

  // Hall Wheel Sensor Interrupt
  pinMode(PIN_HALL_SENSOR, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_HALL_SENSOR), onHallPulseISR, FALLING);

  // GPS Hardware UART1 (GPIO 15 RX only; TX=-1 preserves GPIO 17 OLED SDA)
  Serial1.setRxBufferSize(1024);
  Serial1.begin(GPS_BAUD_RATE, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);

  // Initialize LoRa SX1262
  initLoRaRadio();

  // Launch Core 0 Continuous 500 Hz Sampling Task (T4)
#if FEATURE_CORE0_SAMPLING
  xTaskCreatePinnedToCore(
    adcSamplingTask,
    "AdcSampling",
    4096,
    NULL,
    10, // High priority
    &adcTaskHandle,
    0   // Pinned strictly to Core 0!
  );
  Serial.println(F("[TASK OK] Core 0 Continuous 500 Hz ADC Sampling Engine Running."));
#endif

  // Initialize Hardware Watchdog on Core 1 Loop
  initHardwareWatchdog();

  lastTelemetryMs   = millis();
  lastWhSaveMs      = millis();
  lastOledRefreshMs = millis();
}

void loop() {
  // 1. Kick Hardware Watchdog
  esp_task_wdt_reset();

  // 2. Service GPS & Serial Interfaces
  serviceGPS();
  serviceSerialCLI();
  serviceUserButton();

  uint32_t nowMs = millis();

  // 3. Periodic 5 Hz Telemetry Window (200 ms)
  if (nowMs - lastTelemetryMs >= TELEMETRY_INTERVAL_MS) {
    lastTelemetryMs = nowMs;

    processTelemetryWindow();
    transmitTelemetryPacket();
  }

  // 4. Rate-Limited OLED Display Refresh (3 Hz / 333 ms)
  if (nowMs - lastOledRefreshMs >= OLED_REFRESH_INTERVAL_MS) {
    lastOledRefreshMs = nowMs;
    renderOLED();
  }

  // 5. CAL_LOG periodic raw dump (if enabled by CAL_LOG command)
  if (calLogModeActive && (nowMs - lastCalLogMs >= 2000UL)) {
    lastCalLogMs = nowMs;
    Serial.printf("[CAL_LOG] t_ms=%lu, raw_v_mv=%.1f, raw_i_mv=%.1f, v_calc=%.2fV, i_calc=%.2fA\n",
                  nowMs, rawBattPinVolts * 1000.0f, rawCurrPinVolts * 1000.0f, batteryVolts, currentAmps);
  }
}
