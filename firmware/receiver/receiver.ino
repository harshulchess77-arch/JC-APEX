/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY SYSTEM — RECEIVER (RX) FIRMWARE v3.0
 * ============================================================================
 * Target MCU : Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Interface  : USB-C Serial JSON Stream (115200 baud) for Python Pit Gateway
 * Onboard UI : SSD1306 128x64 OLED Pit Monitor
 * RF Link    : 915.0 MHz | BW 125 kHz | SF7 | CR 4/5 | Sync 0x12
 * ============================================================================
 */

#include <Arduino.h>
#include <Wire.h>
#include <RadioLib.h>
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

// State Flags
volatile bool packetReadyFlag     = false;
bool          oledReady           = false;
bool          simulationMode      = false;

// Statistics & Health Counters
uint32_t totalPacketsOk           = 0;
uint32_t badCrcCount              = 0;
uint32_t badLenCount              = 0;
uint32_t badVersionCount          = 0;
uint32_t badMagicCount            = 0;
uint32_t badRadioReadCount        = 0;
uint32_t lostPacketCount          = 0;
uint32_t txRebootCount            = 0;
uint32_t radioSelfHealCount       = 0;

uint32_t lastPacketRxMs           = 0;
uint32_t lastHeartbeatMs          = 0;
uint32_t lastOledRefreshMs        = 0;
uint32_t lastRadioHealCheckMs     = 0;

// Tracking sequence numbers for gap/loss calculation
uint16_t lastSeqNumber            = 0;
uint16_t lastBootCounter          = 0;
bool     firstPacketReceived      = false;

// Last decoded telemetry frame
JCApexTelemetry lastKnownTelem;

// Non-blocking Serial Command Buffer
char     serialLineBuffer[48];
uint8_t  serialLinePos            = 0;

// Forward Declarations
void     initOLED();
void     updateOLED();
void     showFatalErrorOLED(const char* title, int errorCode);
void     processIncomingPacket(const uint8_t* buffer, size_t length);
void     emitHeartbeatStatus();
void     serviceSimulationEngine();

// ============================================================================
// 2. INTERRUPT SERVICE ROUTINES (ISRs)
// ============================================================================

void IRAM_ATTR onPacketReceivedISR() {
  packetReadyFlag = true;
}

// ============================================================================
// 3. HARDWARE WATCHDOG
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
  esp_task_wdt_add(NULL);
}

// ============================================================================
// 4. OLED PIT-LANE DISPLAY ENGINE
// ============================================================================

void initOLED() {
  pinMode(PIN_VEXT, OUTPUT);
  digitalWrite(PIN_VEXT, LOW); // Enable 3.3V power to OLED
  delay(50);

  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setClock(OLED_I2C_CLOCK); // 400 kHz Fast I2C

  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledReady = true;
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("JC-APEX PIT RECEIVER"));
    display.setCursor(0, 14);
    display.println(F("Firmware v3.0 Race"));
    display.setCursor(0, 28);
    display.println(F("Waiting for Car TX..."));
    display.display();
  }
}

void showFatalErrorOLED(const char* title, int errorCode) {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("!!! RECEIVER ERROR !!!"));
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  display.setCursor(0, 16);
  display.println(title);
  display.setCursor(0, 30);
  display.printf("Error Code: %d\n", errorCode);
  display.setCursor(0, 44);
  display.println(F("Rebooting in 5s..."));
  display.display();
}

void updateOLED() {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  uint32_t nowMs = millis();
  bool linkActive = (totalPacketsOk > 0) && (nowMs - lastPacketRxMs <= LINK_TIMEOUT_MS);
  float lossPct = (totalPacketsOk + lostPacketCount > 0) ?
                  ((float)lostPacketCount * 100.0f) / (float)(totalPacketsOk + lostPacketCount) : 0.0f;

  if (simulationMode) {
    // Simulation Banner
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("SIM MODE | PKT #%u", lastKnownTelem.seq);
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    display.setCursor(0, 12);
    display.printf("%5.1fV | %5.2fA | %.0fWh", lastKnownTelem.volts, lastKnownTelem.amps, lastKnownTelem.wh_total);

    display.setCursor(0, 24);
    display.setTextSize(2);
    if (lastKnownTelem.watts >= 1000.0f) {
      display.printf("%.2f kW", lastKnownTelem.watts / 1000.0f);
    } else {
      display.printf("%.0f W", lastKnownTelem.watts);
    }

    display.setTextSize(1);
    display.setCursor(0, 43);
    display.printf("Hall:%.1f | GPS:%.1fmph", lastKnownTelem.hall_speed_mph, lastKnownTelem.gps_speed_mph);

    display.setCursor(0, 55);
    display.printf("SIM OK:%lu | LOSS:0%%", totalPacketsOk);
    display.display();
    return;
  }

  if (linkActive) {
    // ------------------------------------------------------------------------
    // LINK ACTIVE: REAL-TIME RACE MONITOR
    // ------------------------------------------------------------------------
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("RX #%u | %ddBm | L:%.0f%%", lastKnownTelem.seq, lastKnownTelem.rssi, lossPct);
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    // Row 1: Electricals
    display.setCursor(0, 12);
    display.printf("%5.1fV | %5.2fA | %.0fWh", lastKnownTelem.volts, lastKnownTelem.amps, lastKnownTelem.wh_total);

    // Row 2: Power (Large text)
    display.setCursor(0, 24);
    display.setTextSize(2);
    if (lastKnownTelem.watts >= 1000.0f) {
      display.printf("%.2f kW", lastKnownTelem.watts / 1000.0f);
    } else {
      display.printf("%.0f W", lastKnownTelem.watts);
    }

    // Row 3: Kinematics
    display.setTextSize(1);
    display.setCursor(0, 43);
    display.printf("Hall:%.1f | GPS:%.1fmph", lastKnownTelem.hall_speed_mph, lastKnownTelem.gps_speed_mph);

    // Row 4: Quality & Flags
    display.setCursor(0, 55);
    display.printf("SNR:%.1fdB | OK:%lu", lastKnownTelem.snr, totalPacketsOk);
    if (lastKnownTelem.status_flags & JCAPEX_FLAG_VOLT_CLIPPED) {
      display.setCursor(102, 55);
      display.print(F("[CLIP]"));
    }

  } else {
    // ------------------------------------------------------------------------
    // LINK LOST / OUT OF RANGE STATE
    // ------------------------------------------------------------------------
    uint32_t ageSeconds = (totalPacketsOk > 0) ? (nowMs - lastPacketRxMs) / 1000UL : 0;

    display.setTextSize(1);
    display.setCursor(0, 0);
    display.printf("PIT MONITOR | LOSS:%.1f%%", lossPct);
    display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

    display.setCursor(0, 14);
    display.setTextSize(2);
    display.println(F("SIGNAL LOST"));

    display.setTextSize(1);
    display.setCursor(0, 34);
    if (totalPacketsOk == 0) {
      display.println(F("Awaiting first TX..."));
    } else {
      display.printf("Silent for: %lu seconds\n", ageSeconds);
      display.setCursor(0, 45);
      display.printf("Last: %.1fV | %.1fA | %.0fWh",
                     lastKnownTelem.volts, lastKnownTelem.amps, lastKnownTelem.wh_total);
    }

    display.setCursor(0, 55);
    display.printf("Total OK:%lu | Bad:%lu",
                   totalPacketsOk, (badCrcCount + badLenCount + badVersionCount + badMagicCount));
  }

  display.display();
}

// ============================================================================
// 5. PACKET DECODE & SERIAL PUBLISHING
// ============================================================================

void processIncomingPacket(const uint8_t* buffer, size_t length) {
  JCApexTelemetry telem;
  memset(&telem, 0, sizeof(telem));

  JCApexDecodeResult res = jcapex_unpack(buffer, length, &telem);

  if (res != JCAPEX_DECODE_OK) {
    switch (res) {
      case JCAPEX_DECODE_ERR_BAD_CRC:     badCrcCount++; break;
      case JCAPEX_DECODE_ERR_BAD_LEN:     badLenCount++; break;
      case JCAPEX_DECODE_ERR_BAD_VERSION: badVersionCount++; break;
      case JCAPEX_DECODE_ERR_BAD_MAGIC:   badMagicCount++; break;
      default: break;
    }
    return;
  }

  // Extract RF signal metrics from SX1262
  telem.rssi = (int16_t)roundf(radio.getRSSI());
  telem.snr  = radio.getSNR();

  uint32_t nowMs = millis();
  totalPacketsOk++;
  lastPacketRxMs = nowMs;

  // Sequence Gap and Packet Loss Detection
  if (!firstPacketReceived) {
    firstPacketReceived = true;
    lastSeqNumber       = telem.seq;
    lastBootCounter     = telem.boot_count;
  } else if (telem.boot_count != lastBootCounter) {
    // Transmitter rebooted: update boot tracking without penalizing sequence gap
    txRebootCount++;
    lastBootCounter = telem.boot_count;
    lastSeqNumber   = telem.seq;
  } else {
    // Normal sequence increment check
    uint16_t expectedSeq = (lastSeqNumber + 1) & 0xFFFF;
    if (telem.seq > expectedSeq) {
      uint16_t gap = telem.seq - expectedSeq;
      lostPacketCount += gap;
    }
    lastSeqNumber = telem.seq;
  }

  float lossPct = (totalPacketsOk + lostPacketCount > 0) ?
                  ((float)lostPacketCount * 100.0f) / (float)(totalPacketsOk + lostPacketCount) : 0.0f;

  lastKnownTelem = telem;

  // Serialize high-speed JSON for Python Pit Gateway
  // Format maintains 100% backward compatibility with all legacy gateway keys,
  // and adds v3.0 extended diagnostics keys for trace packets.
  char jsonBuf[512];
  snprintf(jsonBuf, sizeof(jsonBuf),
           "{\"id\":%u,\"amps\":%.2f,\"volts\":%.2f,\"watts\":%.1f,\"wh\":%.1f,"
           "\"speed_h\":%.1f,\"speed_g\":%.1f,\"lat\":%.6f,\"lng\":%.6f,\"sats\":%u,"
           "\"rssi\":%d,\"snr\":%.1f,\"seq\":%u,\"boot\":%u,\"uptime_ms\":%lu,"
           "\"utc\":%lu,\"hdop\":%.1f,\"flags\":%u,\"loss_pct\":%.1f,\"rx_ms\":%lu,"
           "\"raw_v_mv\":%.1f,\"raw_i_mv\":%.1f,\"v_min\":%.2f,\"v_max\":%.2f,"
           "\"i_peak\":%.2f,\"i_rms\":%.2f,\"ah\":%.3f,\"odo_m\":%.1f,"
           "\"speed_fused\":%.1f,\"speed_conf\":%.1f,\"temp\":%d,\"quality\":%u}\n",
           telem.seq,
           telem.amps,
           telem.volts,
           telem.watts,
           telem.wh_total,
           telem.hall_speed_mph,
           telem.gps_speed_mph,
           telem.lat,
           telem.lng,
           telem.sats,
           telem.rssi,
           telem.snr,
           telem.seq,
           telem.boot_count,
           telem.uptime_ms,
           telem.gps_utc_time,
           telem.hdop,
           telem.status_flags,
           lossPct,
           nowMs,
           telem.raw_v_mv,
           telem.raw_i_mv,
           telem.v_min,
           telem.v_max,
           telem.i_peak,
           telem.i_rms,
           telem.ah_total,
           telem.odo_meters,
           telem.fused_speed_mph,
           telem.speed_sigma_mph,
           telem.temp_c,
           telem.quality_score);

  Serial.print(jsonBuf);
}

// ============================================================================
// 6. 1 Hz GATEWAY HEARTBEAT STATUS EMISSION
// ============================================================================

void emitHeartbeatStatus() {
  uint32_t nowMs = millis();
  bool linkActive = (totalPacketsOk > 0) && (nowMs - lastPacketRxMs <= LINK_TIMEOUT_MS);
  uint32_t ageMs  = (totalPacketsOk > 0) ? (nowMs - lastPacketRxMs) : 0;
  int currentRssi = linkActive ? lastKnownTelem.rssi : 0;
  float currentSnr = linkActive ? lastKnownTelem.snr : 0.0f;
  float lossPct   = (totalPacketsOk + lostPacketCount > 0) ?
                    ((float)lostPacketCount * 100.0f) / (float)(totalPacketsOk + lostPacketCount) : 0.0f;
  uint32_t totalBad = badCrcCount + badLenCount + badVersionCount + badMagicCount + badRadioReadCount;

  char hbBuf[256];
  snprintf(hbBuf, sizeof(hbBuf),
           "{\"type\":\"status\",\"link\":%s,\"last_rx_age_ms\":%lu,\"ok\":%lu,"
           "\"bad\":%lu,\"loss_pct\":%.1f,\"rssi\":%d,\"snr\":%.1f}\n",
           linkActive ? "true" : "false",
           ageMs,
           totalPacketsOk,
           totalBad,
           lossPct,
           currentRssi,
           currentSnr);

  Serial.print(hbBuf);
}

// ============================================================================
// 7. RADIO INITIALIZATION & SELF-HEALING ENGINE
// ============================================================================

void initLoRaReceiver() {
  int state = -1;
  for (int attempt = 1; attempt <= LORA_INIT_MAX_ATTEMPTS; attempt++) {
    state = radio.begin(LORA_FREQUENCY_MHZ, LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
                        LORA_CODING_RATE, LORA_SYNC_WORD, LORA_TX_POWER_DBM, LORA_PREAMBLE_LEN);
    if (state == RADIOLIB_ERR_NONE) break;
    Serial.printf("{\"error\":\"LORA_INIT_RETRY\",\"attempt\":%d,\"code\":%d}\n", attempt, state);
    delay(200 * attempt);
  }

  if (state == RADIOLIB_ERR_NONE) {
    radio.setDio1Action(onPacketReceivedISR);
    radio.startReceive();
    Serial.println(F("{\"info\":\"LORA_RECEIVER_READY\",\"freq\":915.0,\"bw\":125.0,\"sf\":7}"));
  } else {
    Serial.printf("{\"error\":\"LORA_INIT_FATAL\",\"code\":%d}\n", state);
    showFatalErrorOLED("LORA INIT FAILED", state);
    delay(5000);
    ESP.restart();
  }
}

void checkRadioHealth() {
  uint32_t nowMs = millis();
  // If link has been silent for a long time, refresh continuous receive to prevent silicon hangs
  if (nowMs - lastPacketRxMs > RADIO_SELF_HEAL_MS) {
    radioSelfHealCount++;
    radio.standby();
    delay(5);
    radio.startReceive();
    lastRadioHealCheckMs = nowMs;
  }
}

// ============================================================================
// 8. TEST SIMULATION ENGINE (BENCH TESTING WITHOUT HARDWARE)
// ============================================================================

void serviceSimulationEngine() {
  static uint32_t lastSimFrameMs = 0;
  static uint16_t simSeq = 0;
  static float simAngle = 0.0f;

  uint32_t nowMs = millis();
  if (nowMs - lastSimFrameMs < 200UL) return; // 5 Hz
  lastSimFrameMs = nowMs;

  simSeq++;
  simAngle += 0.08f;
  if (simAngle > 6.283185f) simAngle -= 6.283185f;

  float spd = 24.0f + 6.0f * sinf(simAngle);
  float amps = 10.0f + 16.0f * (0.5f + 0.5f * sinf(simAngle));
  float volts = 52.5f - (0.07f * amps);
  float watts = volts * amps;
  float wh = watts * ((float)simSeq * 0.2f / 3600.0f);
  double lat = 34.149200 + 0.001200 * sin(simAngle);
  double lng = -83.816400 + 0.001800 * cos(simAngle);

  lastKnownTelem.seq            = simSeq;
  lastKnownTelem.boot_count     = 1;
  lastKnownTelem.uptime_ms      = nowMs;
  lastKnownTelem.gps_utc_time   = 14350000;
  lastKnownTelem.lat            = lat;
  lastKnownTelem.lng            = lng;
  lastKnownTelem.gps_speed_mph  = spd - 0.2f;
  lastKnownTelem.hall_speed_mph  = spd;
  lastKnownTelem.fused_speed_mph = spd;
  lastKnownTelem.speed_sigma_mph = 0.4f;
  lastKnownTelem.volts           = volts;
  lastKnownTelem.v_min           = volts - 0.2f;
  lastKnownTelem.v_max           = volts + 0.2f;
  lastKnownTelem.amps            = amps;
  lastKnownTelem.i_peak          = amps * 1.15f;
  lastKnownTelem.i_rms           = amps;
  lastKnownTelem.watts           = watts;
  lastKnownTelem.wh_total        = wh;
  lastKnownTelem.ah_total        = amps * ((float)simSeq * 0.2f / 3600.0f);
  lastKnownTelem.odo_meters      = (double)simSeq * 5.0;
  lastKnownTelem.sats            = 10;
  lastKnownTelem.hdop            = 1.1f;
  lastKnownTelem.temp_c          = 28;
  lastKnownTelem.quality_score   = 99;
  lastKnownTelem.raw_v_mv        = (volts / 18.447f) * 1000.0f;
  lastKnownTelem.raw_i_mv        = 1650.0f + (amps * 14.14f);
  lastKnownTelem.status_flags    = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_ZERO_VALID | JCAPEX_FLAG_HALL_VALID;
  lastKnownTelem.rssi            = -74;
  lastKnownTelem.snr             = 9.5f;

  totalPacketsOk++;
  lastPacketRxMs = nowMs;

  char jsonBuf[512];
  snprintf(jsonBuf, sizeof(jsonBuf),
           "{\"id\":%u,\"amps\":%.2f,\"volts\":%.2f,\"watts\":%.1f,\"wh\":%.1f,"
           "\"speed_h\":%.1f,\"speed_g\":%.1f,\"lat\":%.6f,\"lng\":%.6f,\"sats\":%u,"
           "\"rssi\":%d,\"snr\":%.1f,\"seq\":%u,\"boot\":%u,\"uptime_ms\":%lu,"
           "\"utc\":%lu,\"hdop\":%.1f,\"flags\":%u,\"loss_pct\":0.0,\"rx_ms\":%lu,"
           "\"raw_v_mv\":%.1f,\"raw_i_mv\":%.1f,\"v_min\":%.2f,\"v_max\":%.2f,"
           "\"i_peak\":%.2f,\"i_rms\":%.2f,\"ah\":%.3f,\"odo_m\":%.1f,"
           "\"speed_fused\":%.1f,\"speed_conf\":%.1f,\"temp\":%d,\"quality\":%u}\n",
           simSeq, amps, volts, watts, wh, spd, spd - 0.2f, lat, lng, 10,
           -74, 9.5f, simSeq, 1, nowMs, 14350000UL, 1.1f, lastKnownTelem.status_flags, nowMs,
           lastKnownTelem.raw_v_mv, lastKnownTelem.raw_i_mv, lastKnownTelem.v_min, lastKnownTelem.v_max,
           lastKnownTelem.i_peak, lastKnownTelem.i_rms, lastKnownTelem.ah_total, lastKnownTelem.odo_meters,
           lastKnownTelem.fused_speed_mph, lastKnownTelem.speed_sigma_mph, lastKnownTelem.temp_c, lastKnownTelem.quality_score);

  Serial.print(jsonBuf);
}

// ============================================================================
// 9. SERIAL COMMAND PARSER
// ============================================================================

void executeCommand(char* cmd) {
  while (*cmd == ' ' || *cmd == '\t') cmd++;
  int len = strlen(cmd);
  while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\r' || cmd[len - 1] == '\n')) {
    cmd[--len] = '\0';
  }
  if (len == 0) return;

  for (int i = 0; cmd[i]; i++) cmd[i] = (char)toupper((unsigned char)cmd[i]);

  if (strcmp(cmd, "SIM") == 0) {
    simulationMode = true;
    Serial.println(F("{\"info\":\"SIMULATION_MODE_ENABLED\"}"));
  } else if (strcmp(cmd, "SIM_OFF") == 0) {
    simulationMode = false;
    Serial.println(F("{\"info\":\"SIMULATION_MODE_DISABLED\"}"));
  } else if (strcmp(cmd, "REBOOT") == 0) {
    Serial.println(F("{\"info\":\"REBOOTING\"}"));
    delay(200);
    ESP.restart();
  } else if (strcmp(cmd, "STATUS") == 0) {
    uint32_t nowMs = millis();
    bool linkActive = (totalPacketsOk > 0) && (nowMs - lastPacketRxMs <= LINK_TIMEOUT_MS);
    float lossPct = (totalPacketsOk + lostPacketCount > 0) ?
                    ((float)lostPacketCount * 100.0f) / (float)(totalPacketsOk + lostPacketCount) : 0.0f;
    Serial.printf("{\"status\":\"ok\",\"firmware\":\"v3.0-rc1\",\"link\":%s,\"ok\":%lu,\"loss_pct\":%.1f,"
                  "\"bad_crc\":%lu,\"bad_len\":%lu,\"bad_ver\":%lu,\"bad_magic\":%lu,\"reboots\":%lu,\"heals\":%lu}\n",
                  linkActive ? "true" : "false", totalPacketsOk, lossPct,
                  badCrcCount, badLenCount, badVersionCount, badMagicCount, txRebootCount, radioSelfHealCount);
  } else {
    Serial.printf("{\"error\":\"UNKNOWN_COMMAND\",\"cmd\":\"%s\"}\n", cmd);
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
// 10. SETUP & MAIN EXECUTION
// ============================================================================

void setup() {
  Serial.begin(SERIAL_GATEWAY_BAUD);
  delay(300);

  Serial.println(F("{\"info\":\"JC_APEX_RECEIVER_BOOTING\",\"version\":\"v3.0-rc1\"}"));

  initOLED();
  initLoRaReceiver();
  initHardwareWatchdog();

  lastHeartbeatMs      = millis();
  lastOledRefreshMs    = millis();
  lastRadioHealCheckMs = millis();
}

void loop() {
  // 1. Kick Hardware Watchdog
  esp_task_wdt_reset();

  // 2. Service USB Serial Commands (SIM, SIM_OFF, STATUS, REBOOT)
  serviceSerialCLI();

  // 3. Service Incoming Radio Packets (Interrupt-driven flag)
  if (packetReadyFlag) {
    packetReadyFlag = false;

    uint8_t rxBuffer[128];
    int state = radio.readData(rxBuffer, sizeof(rxBuffer));
    if (state == RADIOLIB_ERR_NONE) {
      size_t packetLen = radio.getPacketLength();
      processIncomingPacket(rxBuffer, packetLen);
    } else {
      badRadioReadCount++;
    }

    // Always re-arm continuous receive
    radio.startReceive();
  }

  // 4. Test Simulation Mode generator (if enabled)
  if (simulationMode) {
    serviceSimulationEngine();
  }

  uint32_t nowMs = millis();

  // 5. Emit 1 Hz Pit Gateway Heartbeat Line
  if (nowMs - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS) {
    lastHeartbeatMs = nowMs;
    emitHeartbeatStatus();
  }

  // 6. Refresh OLED Pit Monitor (4 Hz / 250 ms)
  if (nowMs - lastOledRefreshMs >= OLED_REFRESH_INTERVAL_MS) {
    lastOledRefreshMs = nowMs;
    updateOLED();
  }

  // 7. Periodic Radio Health Check (self-heal stale silicon state machine)
  if (nowMs - lastRadioHealCheckMs >= RADIO_SELF_HEAL_MS) {
    lastRadioHealCheckMs = nowMs;
    checkRadioHealth();
  }
}
