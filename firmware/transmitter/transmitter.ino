/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY SYSTEM — TRANSMITTER (TX) FIRMWARE v3.0
 * ============================================================================
 * Target MCU : Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Target App : Electrathon America 48V Tractive Pack Telemetry & Pit Dashboard
 * RF Link    : 915.0 MHz | BW 125 kHz | SF7 | CR 4/5 | Sync 0x12 | 22 dBm
 * Cadence    : 5 Hz (200 ms non-blocking deterministic telemetry loop)
 * ============================================================================
 * 
 * !!! CRITICAL RF SAFETY WARNING !!!
 * NEVER APPLY POWER OR TRANSMIT WITHOUT A 915 MHz ANTENNA ATTACHED.
 * Transmitting without an antenna destroys the SX1262 PA permanently.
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

#include "config.h"
#include "../common/jcapex_protocol.h"

// ============================================================================
// 1. HARDWARE INSTANCES & DATA STRUCTURES
// ============================================================================

Adafruit_SSD1306 display(OLED_SCREEN_WIDTH, OLED_SCREEN_HEIGHT, &Wire, PIN_OLED_RST);
SX1262 radio = new Module(PIN_LORA_NSS, PIN_LORA_DIO1, PIN_LORA_NRST, PIN_LORA_BUSY);
TinyGPSPlus gps;
Preferences prefs;

// Runtime Calibration & Configuration State (NVS-backed)
struct RuntimeConfig {
  float    voltMultiplier;        // PackVolts = PinVolts * voltMultiplier
  float    currDividerRatio;      // SensorVolts = PinVolts * currDividerRatio
  float    currZeroSensorV;       // Sensor voltage at 0.00A load
  float    currMvPerAmp;          // Sensor sensitivity in mV/A
  float    wheelCircumferenceM;   // Wheel circumference in meters
  float    pulsesPerRev;          // Number of magnets per revolution
  bool     allowSignedCurrent;    // False = absolute value (discharge only); True = signed (regen)
  bool     zeroCalibrated;        // True if baseline loaded/saved from calibration
} cal;

// Telemetry State
uint16_t sequenceNumber       = 0;
uint16_t bootCounter          = 0;
esp_reset_reason_t resetReason;
bool     oledReady            = false;

float    rawBattPinVolts      = 0.0f;
float    rawCurrPinVolts      = 0.0f;
float    batteryVolts         = 0.0f;
float    currentAmps          = 0.0f;
float    smoothedAmps         = 0.0f;
float    powerWatts           = 0.0f;
float    cumulativeWh         = 0.0f;
float    lastSavedWh          = 0.0f;
float    speedHallMph         = 0.0f;
float    speedGpsMph          = 0.0f;
uint8_t  activeStatusFlags    = 0;

// Hall Speed Sensor ISR State (Volatile)
volatile uint32_t isrLastPulseUs      = 0;
volatile uint32_t isrPulseIntervalUs  = 0;
volatile uint32_t isrTotalPulses      = 0;

// LoRa Non-blocking Async TX State
volatile bool loraTxDoneFlag          = false;
bool          loraTransmitting        = false;
uint32_t      loraTxStartMs           = 0;
int           lastLoraState           = RADIOLIB_ERR_NONE;
uint32_t      txOkCount               = 0;
uint32_t      txErrCount              = 0;
uint32_t      txTimeoutCount          = 0;
uint8_t       txWireBuffer[JCAPEX_PACKET_SIZE];

// Timing & Loop Schedulers
uint32_t lastTelemetryMs              = 0;
uint32_t lastEnergyIntegMs            = 0;
uint32_t lastWhSaveMs                 = 0;
uint32_t lastOledRefreshMs            = 0;

// UI & Button Navigation
uint8_t  oledCurrentPage              = 0;    // 0 = Pit Dashboard, 1 = Diagnostics
uint32_t btnPressStartMs              = 0;
bool     btnWasDown                   = false;
bool     zeroConfirmationActive       = false;
uint32_t zeroConfirmExpiresMs         = 0;

// Non-blocking Serial Command Buffer
char     serialLineBuffer[64];
uint8_t  serialLinePos                = 0;

// Forward Declarations
void     saveCalibrationToFlash();
void     zeroCurrentSensor(bool saveToNvs);
void     renderOLED();
void     showFatalErrorOLED(const char* title, int errorCode);
void     printCalibrationStatus();

// ============================================================================
// 2. INTERRUPT SERVICE ROUTINES (ISRs)
// ============================================================================

void IRAM_ATTR onHallPulseISR() {
  uint32_t nowUs = micros();
  uint32_t dtUs  = nowUs - isrLastPulseUs;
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
// 3. WATCHDOG TIMER HELPER
// ============================================================================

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
  esp_task_wdt_add(NULL); // Subscribe current Arduino loop task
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
// 4. ADC ENGINE (TRIMMED-MEAN OVERSAMPLING & eFUSE CALIBRATION)
// ============================================================================

/**
 * Oversamples the target ADC pin 32 times using factory eFuse calibration curves,
 * sorts the samples with an insertion sort, discards the lowest 8 and highest 8
 * noise transients, and returns the average of the center 16 readings in Volts.
 */
float samplePinVoltsFiltered(uint8_t pin) {
  const int NUM_SAMPLES = 32;
  uint32_t samples[NUM_SAMPLES];

  for (int i = 0; i < NUM_SAMPLES; i++) {
    samples[i] = analogReadMilliVolts(pin);
  }

  // Insertion sort (efficient for small array N=32)
  for (int i = 1; i < NUM_SAMPLES; i++) {
    uint32_t key = samples[i];
    int j = i - 1;
    while (j >= 0 && samples[j] > key) {
      samples[j + 1] = samples[j];
      j--;
    }
    samples[j + 1] = key;
  }

  // Sum center 50% (indices 8 through 23)
  uint32_t sumMv = 0;
  const int trim = NUM_SAMPLES / 4; // 8
  for (int i = trim; i < NUM_SAMPLES - trim; i++) {
    sumMv += samples[i];
  }

  float avgMv = (float)sumMv / (float)(NUM_SAMPLES - (2 * trim));
  return avgMv / 1000.0f;
}

// ============================================================================
// 5. NVS FLASH PERSISTENCE
// ============================================================================

void loadStateFromNVS() {
  prefs.begin(NVS_NAMESPACE_CAL, false); // Read-Write

  // Increment boot counter
  bootCounter = (uint16_t)prefs.getUInt("boot_cnt", 0) + 1;
  prefs.putUInt("boot_cnt", bootCounter);

  // Restore cumulative Wh across reboots/brownouts
  cumulativeWh = prefs.getFloat("wh_total", 0.0f);
  lastSavedWh  = cumulativeWh;

  // Restore calibration parameters
  cal.voltMultiplier      = prefs.getFloat("v_mult", DEFAULT_VOLT_MULTIPLIER);
  cal.currDividerRatio    = prefs.getFloat("i_div",  DEFAULT_CURR_DIVIDER);
  cal.currZeroSensorV     = prefs.getFloat("i_zero", DEFAULT_CURR_ZERO_VOLTS);
  cal.currMvPerAmp        = prefs.getFloat("i_sens", DEFAULT_CURR_SENSITIVITY);
  cal.wheelCircumferenceM = prefs.getFloat("w_circ", DEFAULT_WHEEL_CIRC_M);
  cal.pulsesPerRev        = prefs.getFloat("w_puls", DEFAULT_PULSES_PER_REV);
  cal.allowSignedCurrent  = prefs.getBool("i_sign",  false);
  cal.zeroCalibrated      = prefs.getBool("i_zcal",  false);

  prefs.end();

  Serial.printf("[NVS] Loaded Boot #%u | Reset: %s | Restored Wh: %.1f Wh | Zero Baseline: %.4fV (%s)\n",
                bootCounter, getResetReasonString(resetReason), cumulativeWh, cal.currZeroSensorV,
                cal.zeroCalibrated ? "Calibrated" : "Default");
}

void saveCalibrationToFlash() {
  prefs.begin(NVS_NAMESPACE_CAL, false);
  prefs.putFloat("v_mult", cal.voltMultiplier);
  prefs.putFloat("i_div",  cal.currDividerRatio);
  prefs.putFloat("i_zero", cal.currZeroSensorV);
  prefs.putFloat("i_sens", cal.currMvPerAmp);
  prefs.putFloat("w_circ", cal.wheelCircumferenceM);
  prefs.putFloat("w_puls", cal.pulsesPerRev);
  prefs.putBool("i_sign",  cal.allowSignedCurrent);
  prefs.putBool("i_zcal",  cal.zeroCalibrated);
  prefs.end();
}

void persistWhToFlash(float currentWh) {
  prefs.begin(NVS_NAMESPACE_CAL, false);
  prefs.putFloat("wh_total", currentWh);
  prefs.end();
}

// ============================================================================
// 6. SENSORS & SIGNAL PROCESSING
// ============================================================================

void zeroCurrentSensor(bool saveToNvs) {
  Serial.println(F("[CAL] Sampling current sensor 0A baseline (motor MUST be OFF)..."));

  float accumPinV = 0.0f;
  for (int i = 0; i < 25; i++) {
    accumPinV += samplePinVoltsFiltered(PIN_CURRENT_ADC);
    delay(5);
  }
  float avgPinV = accumPinV / 25.0f;
  float candidateZeroV = avgPinV * cal.currDividerRatio;

  // Sanity check: WCS1600 zero baseline must fall between 2.15V and 2.85V
  if (candidateZeroV < CURR_ZERO_WINDOW_MIN_V || candidateZeroV > CURR_ZERO_WINDOW_MAX_V) {
    Serial.printf("[CAL ERR] Refused ZERO: Raw sensor %.3fV deviates from plausible 0A baseline (%.2f-%.2fV)!\n",
                  candidateZeroV, CURR_ZERO_WINDOW_MIN_V, CURR_ZERO_WINDOW_MAX_V);
    Serial.println(F("[CAL ERR] Ensure motor load is 0A before zeroing. Saved baseline retained."));
    zeroConfirmationActive = false;
    return;
  }

  cal.currZeroSensorV = candidateZeroV;
  cal.zeroCalibrated  = true;
  smoothedAmps        = 0.0f;
  currentAmps         = 0.0f;

  if (saveToNvs) {
    saveCalibrationToFlash();
  }

  Serial.printf("[CAL OK] New Zero Baseline = %.4f V (GPIO %d Pin = %.4f V) Saved.\n",
                cal.currZeroSensorV, PIN_CURRENT_ADC, avgPinV);

  zeroConfirmationActive = true;
  zeroConfirmExpiresMs   = millis() + 2500UL;
}

void updateElectricalSensors() {
  activeStatusFlags = 0;

  // 1. Pack Voltage
  rawBattPinVolts = samplePinVoltsFiltered(PIN_VOLTAGE_ADC);

  // Clipping check: ESP32-S3 ADC saturates above ~2.90V
  if (rawBattPinVolts >= VOLT_SATURATION_PIN_VOLTS) {
    activeStatusFlags |= JCAPEX_FLAG_VOLT_CLIPPED;
  }

  float calcVolts = rawBattPinVolts * cal.voltMultiplier;
  batteryVolts    = (calcVolts < VOLT_MIN_DEADBAND_VOLTS) ? 0.0f : calcVolts;

  if (batteryVolts > 0.0f && batteryVolts < VOLT_LOW_ALARM_THRESHOLD) {
    activeStatusFlags |= JCAPEX_FLAG_LOW_VOLTAGE;
  }

  // 2. Tractive Current
  rawCurrPinVolts   = samplePinVoltsFiltered(PIN_CURRENT_ADC);
  float sensorVolts = rawCurrPinVolts * cal.currDividerRatio;
  float deltaVolts  = sensorVolts - cal.currZeroSensorV;
  float rawAmps     = (deltaVolts * 1000.0f) / cal.currMvPerAmp;

  if (rawAmps < 0.0f) {
    activeStatusFlags |= JCAPEX_FLAG_REGEN_ACTIVE;
  }

  // Sign handling: Default is absolute value (discharge only); signed if enabled
  float measuredAmps = cal.allowSignedCurrent ? rawAmps : fabsf(rawAmps);

  // Exponential moving average filter
  smoothedAmps = (CURR_EMA_ALPHA * measuredAmps) + ((1.0f - CURR_EMA_ALPHA) * smoothedAmps);
  currentAmps  = (fabsf(smoothedAmps) < CURR_DEADBAND_AMPS) ? 0.0f : smoothedAmps;

  // Sensor saturation check (WCS1600 limit is 100A or ADC rail)
  if (fabsf(currentAmps) >= 100.0f || rawCurrPinVolts >= 3.10f) {
    activeStatusFlags |= JCAPEX_FLAG_CURR_SATURATED;
  }

  if (cal.zeroCalibrated) {
    activeStatusFlags |= JCAPEX_FLAG_ZERO_VALID;
  }

  // 3. Electrical Power & Cumulative Wh Integration
  powerWatts = batteryVolts * currentAmps;
  uint32_t nowMs = millis();
  if (lastEnergyIntegMs > 0) {
    float dtHours = (float)(nowMs - lastEnergyIntegMs) / 3600000.0f;
    cumulativeWh += powerWatts * dtHours;
  }
  lastEnergyIntegMs = nowMs;

  // Persist energy to NVS on safe wear-aware cadence
  if (nowMs - lastWhSaveMs >= WH_SAVE_CADENCE_MS || (cumulativeWh - lastSavedWh >= WH_SAVE_DELTA_THRESHOLD)) {
    persistWhToFlash(cumulativeWh);
    lastWhSaveMs = nowMs;
    lastSavedWh  = cumulativeWh;
  }
}

void updateWheelHallSpeed() {
  noInterrupts();
  uint32_t lastPulseUs = isrLastPulseUs;
  uint32_t intervalUs  = isrPulseIntervalUs;
  interrupts();

  uint32_t ageUs = micros() - lastPulseUs;

  if (lastPulseUs == 0 || intervalUs == 0 || ageUs > HALL_STOP_TIMEOUT_US) {
    speedHallMph = 0.0f;
    return;
  }

  // Decay speed smoothly if timeout exceeds last interval
  uint32_t effectiveUs = (ageUs > intervalUs) ? ageUs : intervalUs;
  float revPerSec = (1000000.0f / (float)effectiveUs) / cal.pulsesPerRev;
  float speedMps  = revPerSec * cal.wheelCircumferenceM;
  speedHallMph    = speedMps * 2.236936f;

  activeStatusFlags |= JCAPEX_FLAG_HALL_VALID;
}

void serviceGPS() {
  while (Serial1.available() > 0) {
    gps.encode(Serial1.read());
  }

  // Fix freshness check (timeout after 5 seconds)
  if (gps.location.isValid() && gps.location.age() <= 5000) {
    activeStatusFlags |= JCAPEX_FLAG_GPS_VALID;
    speedGpsMph = (float)gps.speed.mph();
  } else {
    speedGpsMph = 0.0f;
  }
}

// ============================================================================
// 7. RADIO ENGINE (ASYNC TRANSMIT & WATCHDOG RECOVERY)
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

  // 1. Check completion of previous asynchronous transmission
  if (loraTransmitting) {
    if (loraTxDoneFlag) {
      loraTxDoneFlag   = false;
      loraTransmitting = false;
      radio.finishTransmit();
      txOkCount++;
    } else if (nowMs - loraTxStartMs > LORA_TX_TIMEOUT_MS) {
      // Hardware watchdog path: Radio stalled during transmission
      txTimeoutCount++;
      loraTransmitting = false;
      loraTxDoneFlag   = false;
      radio.standby();
      Serial.println(F("[LORA WARN] Transmit timeout! Resetting radio to standby."));
    } else {
      // Radio still actively sending previous frame
      return;
    }
  }

  // 2. Populate protocol telemetry structure
  JCApexTelemetry telem;
  memset(&telem, 0, sizeof(telem));
  telem.seq            = sequenceNumber;
  telem.boot_count     = bootCounter;
  telem.uptime_ms      = nowMs;
  telem.gps_utc_time   = gps.time.isValid() ? (uint32_t)gps.time.value() : 0;
  telem.lat            = (gps.location.isValid() && (activeStatusFlags & JCAPEX_FLAG_GPS_VALID)) ? gps.location.lat() : 0.0;
  telem.lng            = (gps.location.isValid() && (activeStatusFlags & JCAPEX_FLAG_GPS_VALID)) ? gps.location.lng() : 0.0;
  telem.gps_speed_mph  = speedGpsMph;
  telem.hall_speed_mph = speedHallMph;
  telem.volts          = batteryVolts;
  telem.amps           = currentAmps;
  telem.watts          = powerWatts;
  telem.wh             = cumulativeWh;
  telem.sats           = gps.satellites.isValid() ? (uint8_t)gps.satellites.value() : 0;
  telem.hdop           = gps.hdop.isValid() ? (float)gps.hdop.hdop() : 99.0f;
  telem.status_flags   = activeStatusFlags;

  // 3. Pack wire format
  size_t packedBytes = jcapex_pack(&telem, txWireBuffer, sizeof(txWireBuffer));
  if (packedBytes != JCAPEX_PACKET_SIZE) {
    Serial.println(F("[TX ERR] Protocol pack size failure!"));
    return;
  }

  // 4. Clear TX flag BEFORE initiating transmit (prevents race condition)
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
  Wire.setClock(OLED_I2C_CLOCK); // 400 kHz fast mode

  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledReady = true;
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("JC-APEX TRANSMITTER"));
    display.setCursor(0, 14);
    display.println(F("Firmware v3.0 Race"));
    display.setCursor(0, 28);
    display.println(F("Sensors & Radio Init"));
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

  if (oledCurrentPage == 0) {
    // ------------------------------------------------------------------------
    // PAGE 1: DRIVER & PIT DASHBOARD
    // ------------------------------------------------------------------------
    // Top Bar
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("TX #%u | SAT:%u", sequenceNumber, gps.satellites.isValid() ? gps.satellites.value() : 0);
    
    // Status Tag (Top Right)
    display.setCursor(84, 0);
    if (activeStatusFlags & JCAPEX_FLAG_VOLT_CLIPPED) {
      display.print(F("[CLIP]"));
    } else if (activeStatusFlags & JCAPEX_FLAG_LOW_VOLTAGE) {
      display.print(F("[LOW!]"));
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

    // Row 3: Speeds & Energy
    display.setTextSize(1);
    display.setCursor(0, 43);
    display.printf("H:%.1f G:%.1fmph|%.0fWh", speedHallMph, speedGpsMph, cumulativeWh);

    // Row 4: Link & Sensor Status Banner
    display.setCursor(0, 55);
    if (!cal.zeroCalibrated) {
      display.print(F("[ZERO?] "));
    }
    display.printf("TX:%u T/O:%u %s", txOkCount, txTimeoutCount, (lastLoraState == RADIOLIB_ERR_NONE) ? "OK" : "ERR");

  } else {
    // ------------------------------------------------------------------------
    // PAGE 2: HARDWARE & CALIBRATION DIAGNOSTICS
    // ------------------------------------------------------------------------
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("DIAG | Boot#%u | %s", bootCounter, getResetReasonString(resetReason));
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    display.setCursor(0, 12);
    display.printf("P19(Bat): %.3f V", rawBattPinVolts);
    display.setCursor(0, 22);
    display.printf("P1 (Cur): %.3f V", rawCurrPinVolts);

    display.setCursor(0, 32);
    display.printf("0A Base : %.4f V", cal.currZeroSensorV);
    display.setCursor(0, 42);
    display.printf("Sensitiv: %.2f mV/A", cal.currMvPerAmp);

    display.setCursor(0, 54);
    display.printf("Wheel:%.2fm | Pulses:%.0f", cal.wheelCircumferenceM, cal.pulsesPerRev);
  }

  display.display();
}

// ============================================================================
// 9. BUTTON & USER INPUT
// ============================================================================

void serviceUserButton() {
  bool isDown = (digitalRead(PIN_USR_BUTTON) == LOW);
  uint32_t nowMs = millis();

  if (isDown && !btnWasDown) {
    // Button freshly pressed
    btnWasDown = true;
    btnPressStartMs = nowMs;
  } else if (!isDown && btnWasDown) {
    // Button released
    btnWasDown = false;
    uint32_t durationMs = nowMs - btnPressStartMs;

    if (durationMs >= 3000UL) {
      // Long press (>= 3s): Re-zero current sensor
      Serial.println(F("[BTN] Long press detected -> Triggering zeroCurrentSensor(true)..."));
      zeroCurrentSensor(true);
    } else if (durationMs >= 50UL) {
      // Short press: Toggle OLED Page
      oledCurrentPage = (oledCurrentPage + 1) % 2;
      Serial.printf("[BTN] Short press -> OLED Page toggled to %u\n", oledCurrentPage);
    }
  }
}

// ============================================================================
// 10. NON-BLOCKING SERIAL CLI COMMAND PARSER
// ============================================================================

void printCalibrationStatus() {
  Serial.println(F("\n================= JC-APEX TRANSMITTER STATUS ================="));
  Serial.printf("  Firmware Version      : v3.0-rc1\n");
  Serial.printf("  Boot Counter          : %u\n", bootCounter);
  Serial.printf("  Last Reset Reason     : %s\n", getResetReasonString(resetReason));
  Serial.printf("  Uptime                : %lu ms\n", millis());
  Serial.println(F("----------------------- ELECTRICAL ---------------------------"));
  Serial.printf("  Battery Pin (GPIO 19) : %.4f V (Raw SAR ADC)\n", rawBattPinVolts);
  Serial.printf("  Voltage Multiplier    : %.4f\n", cal.voltMultiplier);
  Serial.printf("  Calculated Pack Volts : %.2f V\n", batteryVolts);
  Serial.printf("  ADC Headroom Limit    : %.2f V (At 2.90V Pin Saturation)\n", 2.90f * cal.voltMultiplier);
  Serial.printf("  Current Pin (GPIO 1)  : %.4f V (Sensor Vout: %.4f V)\n", rawCurrPinVolts, rawCurrPinVolts * cal.currDividerRatio);
  Serial.printf("  Current 0A Baseline   : %.4f V (Calibrated: %s)\n", cal.currZeroSensorV, cal.zeroCalibrated ? "YES" : "NO");
  Serial.printf("  Current Sensitivity   : %.2f mV/A\n", cal.currMvPerAmp);
  Serial.printf("  Measured Current      : %.2f A\n", currentAmps);
  Serial.printf("  Power / Cumulative Wh : %.1f W | %.2f Wh\n", powerWatts, cumulativeWh);
  Serial.println(F("----------------------- KINEMATICS ---------------------------"));
  Serial.printf("  Wheel Circumference   : %.3f meters\n", cal.wheelCircumferenceM);
  Serial.printf("  Pulses Per Revolution : %.1f\n", cal.pulsesPerRev);
  Serial.printf("  Hall Speed / Pulses   : %.1f mph | %lu pulses\n", speedHallMph, isrTotalPulses);
  Serial.printf("  GPS Speed / Sats / HDOP: %.1f mph | %u sats | %.1f\n",
                speedGpsMph, gps.satellites.isValid() ? gps.satellites.value() : 0,
                gps.hdop.isValid() ? gps.hdop.hdop() : 99.0);
  Serial.println(F("----------------------- RF LINK ------------------------------"));
  Serial.printf("  Packets OK / Err / T-O: %u / %u / %u\n", txOkCount, txErrCount, txTimeoutCount);
  Serial.printf("  LoRa Parameters       : %0.1f MHz, BW %0.1f kHz, SF%d, CR 4/%d, Sync 0x%02X\n",
                LORA_FREQUENCY_MHZ, LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR, LORA_CODING_RATE, LORA_SYNC_WORD);
  Serial.println(F("==============================================================\n"));
}

void executeCommand(char* cmd) {
  // Strip whitespace
  while (*cmd == ' ' || *cmd == '\t') cmd++;
  int len = strlen(cmd);
  while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\r' || cmd[len - 1] == '\n')) {
    cmd[--len] = '\0';
  }
  if (len == 0) return;

  // Uppercase command token
  char upperCmd[32];
  size_t i = 0;
  while (cmd[i] != '\0' && cmd[i] != '=' && i < sizeof(upperCmd) - 1) {
    upperCmd[i] = (char)toupper((unsigned char)cmd[i]);
    i++;
  }
  upperCmd[i] = '\0';

  if (strcmp(upperCmd, "V") == 0 && cmd[i] == '=') {
    float trueVolts = strtof(&cmd[i + 1], nullptr);
    float pinV = samplePinVoltsFiltered(PIN_VOLTAGE_ADC);
    if (trueVolts > 1.0f && pinV > 0.05f) {
      cal.voltMultiplier = trueVolts / pinV;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] V_mult=%.4f (True=%.2fV, Pin=%.4fV)\n", cal.voltMultiplier, trueVolts, pinV);
    } else {
      Serial.println(F("[CAL ERR] Pack voltage too low or battery disconnected (<0.05V pin)."));
    }
  } else if (strcmp(upperCmd, "I") == 0 && cmd[i] == '=') {
    float trueAmps = strtof(&cmd[i + 1], nullptr);
    float pinV = samplePinVoltsFiltered(PIN_CURRENT_ADC);
    float sensorV = pinV * cal.currDividerRatio;
    float deltaMv = fabsf(sensorV - cal.currZeroSensorV) * 1000.0f;
    if (trueAmps > 0.5f && deltaMv > 5.0f) {
      cal.currMvPerAmp = deltaMv / trueAmps;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] Sensitivity=%.3f mV/A (True=%.2fA, Delta=%.1f mV)\n", cal.currMvPerAmp, trueAmps, deltaMv);
    } else {
      Serial.println(F("[CAL ERR] Apply at least 1.0A load before calibrating I=<amps>."));
    }
  } else if (strcmp(upperCmd, "ZERO") == 0) {
    zeroCurrentSensor(true);
  } else if (strcmp(upperCmd, "RESET") == 0) {
    cal.voltMultiplier      = DEFAULT_VOLT_MULTIPLIER;
    cal.currDividerRatio    = DEFAULT_CURR_DIVIDER;
    cal.currMvPerAmp        = DEFAULT_CURR_SENSITIVITY;
    cal.wheelCircumferenceM = DEFAULT_WHEEL_CIRC_M;
    cal.pulsesPerRev        = DEFAULT_PULSES_PER_REV;
    cal.allowSignedCurrent  = false;
    cal.zeroCalibrated      = false;
    cal.currZeroSensorV     = DEFAULT_CURR_ZERO_VOLTS;
    saveCalibrationToFlash();
    Serial.println(F("[CAL RESET] Restored all factory theoretical constants."));
  } else if (strcmp(upperCmd, "STATUS") == 0 || strcmp(upperCmd, "DIAG") == 0) {
    printCalibrationStatus();
  } else if (strcmp(upperCmd, "SET_WHEEL") == 0 && cmd[i] == '=') {
    float circ = strtof(&cmd[i + 1], nullptr);
    if (circ >= 0.5f && circ <= 4.0f) {
      cal.wheelCircumferenceM = circ;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] Wheel Circumference = %.3f meters\n", cal.wheelCircumferenceM);
    } else {
      Serial.println(F("[CAL ERR] Invalid circumference. Valid range: 0.5m to 4.0m."));
    }
  } else if (strcmp(upperCmd, "SET_PULSES") == 0 && cmd[i] == '=') {
    float p = strtof(&cmd[i + 1], nullptr);
    if (p >= 1.0f && p <= 32.0f) {
      cal.pulsesPerRev = p;
      saveCalibrationToFlash();
      Serial.printf("[CAL SAVED] Pulses per revolution = %.0f\n", cal.pulsesPerRev);
    } else {
      Serial.println(F("[CAL ERR] Invalid pulse count. Valid range: 1 to 32."));
    }
  } else if (strcmp(upperCmd, "RESET_WH") == 0) {
    cumulativeWh = 0.0f;
    lastSavedWh  = 0.0f;
    persistWhToFlash(0.0f);
    Serial.println(F("[ENERGY RESET] Cumulative Wh reset to 0.0 Wh in NVS."));
  } else if (strcmp(upperCmd, "REBOOT") == 0) {
    Serial.println(F("[SYS] Rebooting MCU on command..."));
    delay(200);
    ESP.restart();
  } else {
    Serial.printf("[CLI] Unknown command: '%s'. Valid: V=, I=, ZERO, RESET, STATUS, SET_WHEEL=, SET_PULSES=, RESET_WH, REBOOT, DIAG\n", cmd);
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
  Serial.println(F("   JC-APEX ELECTRATHON TELEMETRY TRANSMITTER (v3.0)     "));
  Serial.println(F("========================================================"));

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

  // Load Calibration and restore Wh state from NVS
  loadStateFromNVS();

  // Print Headroom analysis at boot
  float maxPackV = VOLT_SATURATION_PIN_VOLTS * cal.voltMultiplier;
  Serial.println(F("[ADC HEADROOM ANALYSIS]"));
  Serial.printf("  Divider: 820k / 47k (Nominal Multiplier: %.4f)\n", cal.voltMultiplier);
  Serial.printf("  ESP32-S3 Pin Saturation: %.2f V -> Max Measurable Pack: %.2f V\n",
                VOLT_SATURATION_PIN_VOLTS, maxPackV);
  if (maxPackV < 58.0f) {
    Serial.println(F("  [NOTICE] 48V pack at full charge (~57.6V) approaches saturation!"));
    Serial.println(F("  [RECOMMENDATION] Replace 47k resistor with 39k (820k/39k) for 63.8V headroom."));
  }

  // Hall Wheel Sensor Interrupt
  pinMode(PIN_HALL_SENSOR, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_HALL_SENSOR), onHallPulseISR, FALLING);

  // GPS Hardware UART1 (GPIO 15 RX only; TX=-1 preserves GPIO 17 OLED SDA)
  Serial1.setRxBufferSize(1024);
  Serial1.begin(GPS_BAUD_RATE, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);

  // Initialize LoRa SX1262 with robust retry logic
  initLoRaRadio();

  // Initialize Hardware Watchdog
  initHardwareWatchdog();

  lastTelemetryMs   = millis();
  lastEnergyIntegMs = millis();
  lastWhSaveMs      = millis();
  lastOledRefreshMs = millis();

  printCalibrationStatus();
}

void loop() {
  // 1. Kick Hardware Watchdog
  esp_task_wdt_reset();

  // 2. Service Non-blocking Interfaces
  serviceGPS();
  serviceSerialCLI();
  serviceUserButton();

  uint32_t nowMs = millis();

  // 3. Periodic High-Priority Sensor & Telemetry Cadence (5 Hz / 200 ms)
  if (nowMs - lastTelemetryMs >= TELEMETRY_INTERVAL_MS) {
    lastTelemetryMs = nowMs;

    updateElectricalSensors();
    updateWheelHallSpeed();
    transmitTelemetryPacket();
  }

  // 4. Rate-Limited OLED Display Refresh (3 Hz / 333 ms)
  if (nowMs - lastOledRefreshMs >= OLED_REFRESH_INTERVAL_MS) {
    lastOledRefreshMs = nowMs;
    renderOLED();
  }
}
