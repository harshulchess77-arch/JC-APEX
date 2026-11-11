/**
 * ============================================================================
 * JC-APEX TELEMETRY — TRANSMITTER (CAR NODE) v3.0 — FROZEN HARDWARE
 * ============================================================================
 * Board : Heltec WiFi LoRa 32 (V3) — ESP32-S3 + SX1262 + SSD1306
 * Sensors: 48V pack divider 820k/47k on GPIO19 (ADC2_CH8, ADC_11db)
 *          GPS module on UART1 (RX GPIO20, TX GPIO26) @ 115200 baud
 * Radio : SX1262 LoRa 905.2 MHz / BW 250 kHz / SF9 / CR 4/7 / sync 0x12
 * Packet: 40-byte binary JCApexPacket (see ../common/jcapex_protocol.h)
 *
 * SERIAL COMMANDS (USB 115200, newline terminated):
 *   STATUS | DIAG | REBOOT
 *   CALV <true_volts>   record calibration point at current reading
 *   CAL_LIST | CAL_DEL <n> | CAL_CLEAR | CAL_LEGACY | CAL_TABLE
 *
 * !!! NEVER transmit without an antenna attached (PA damage). !!!
 * ============================================================================
 */

#include <heltec_unofficial.h>
#include <TinyGPSPlus.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

#include "../common/jcapex_protocol.h"
#include "config.h"

// ---------------------------------------------------------------------------
// GLOBALS
// ---------------------------------------------------------------------------

HardwareSerial GPSSerial(1);
TinyGPSPlus gps;
Preferences prefs;

// --- ADC sampler (dedicated task, core 0) -----------------------------------
static volatile int32_t  adc_ring[ADC_RING_SIZE];
static volatile uint32_t adc_head = 0;
static volatile uint32_t adc_total = 0;
static volatile uint32_t adc_errors = 0;
static TaskHandle_t     adc_task_handle = NULL;

// --- GPS state ---------------------------------------------------------------
static char     gps_proto = 0;          // 0 unknown, 'N' NMEA, 'U' UBX
static bool     gps_ubx_nmea_sent = false;
static uint32_t gps_first_byte_ms = 0;
static bool     gps_nmea_seen = false;
static uint32_t nmea_sentences = 0;     // successfully parsed NMEA sentences
static double   odo_meters = 0.0;
static double   odo_last_lat = 0.0, odo_last_lng = 0.0;
static bool     odo_have_last = false;
static uint32_t nmea_rx_bytes = 0;

// --- TX state -----------------------------------------------------------------
static volatile bool tx_irq_flag = false;   // set by DIO1 ISR callback
static volatile bool tx_done = false;
static bool     tx_in_flight = false;
static uint32_t tx_start_ms = 0;
static uint16_t tx_seq = 0;
static uint32_t tx_ok = 0, tx_err = 0, tx_timeout = 0;
static int16_t  radio_state = 0;
static bool     radio_ok = false;

// --- Calibration ---------------------------------------------------------------
static JCApexCalTable cal_table;
static bool     cal_table_loaded = false;
static uint8_t  cal_mode = CAL_MODE_LEGACY;   // default: legacy formula
static uint8_t  cal_id_active = 0;

// --- System state --------------------------------------------------------------
static uint16_t boot_count = 0;
static bool     safe_mode = false;
static esp_reset_reason_t reset_reason = ESP_RST_UNKNOWN;
static const char* reset_reason_str = "UNKNOWN";
static uint8_t  oled_page = 0;
static uint32_t oled_last_update = 0;
static float    last_volts_display = 0.0f;
static uint16_t last_raw_mv_display = 0;

// --- Command line reader ---------------------------------------------------------
static char     cmd_buf[96];
static uint8_t  cmd_len = 0;

// --- Window stats (computed at TX time) -------------------------------------------
#define VOLT_WINDOW_MS   250
#define VOLT_WINDOW_SAMPLES ((VOLT_WINDOW_MS * ADC_SAMPLE_RATE_HZ) / 1000)
static int32_t  win_samples[VOLT_WINDOW_SAMPLES];

// ---------------------------------------------------------------------------
// SMALL UTILITIES
// ---------------------------------------------------------------------------

static const char* reset_reason_name(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "POWERON";
        case ESP_RST_EXT:      return "EXT";
        case ESP_RST_SW:       return "SW";
        case ESP_RST_PANIC:    return "PANIC";
        case ESP_RST_INT_WDT:  return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT:      return "WDT";
        case ESP_RST_DEEPSLEEP:return "DEEPSLEEP";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_SDIO:     return "SDIO";
        default:               return "UNKNOWN";
    }
}

// ---------------------------------------------------------------------------
// ADC SAMPLER TASK — runs on core 0, never starved by radio/OLED work
// ---------------------------------------------------------------------------
static void adc_sampler_task(void* arg) {
    (void)arg;
    // Subscribe this task to the task watchdog; it feeds every iteration.
    esp_task_wdt_add(NULL);
    while (true) {
        int32_t mv = analogReadMilliVolts(PIN_VOLTAGE_ADC);
        uint32_t h = adc_head;
        adc_ring[h] = mv;
        adc_head = (h + 1) % ADC_RING_SIZE;
        adc_total++;
        if (mv < 0) adc_errors++;
        esp_task_wdt_reset();
        // ~500 Hz: delay in microseconds keeps jitter low
        delayMicroseconds(ADC_SAMPLE_INTERVAL_US);
    }
}

// ---------------------------------------------------------------------------
// WINDOW STATS: copy -> sort -> Hampel reject -> mean/min/max
// ---------------------------------------------------------------------------
static int cmp_i32(const void* a, const void* b) {
    int32_t x = *(const int32_t*)a, y = *(const int32_t*)b;
    return (x > y) - (x < y);
}

static uint16_t compute_window_stats(uint32_t* out_count, bool* out_clip,
                                     uint16_t* out_min, uint16_t* out_max) {
    // Snapshot the most recent N samples (single producer -> head is the tail)
    uint32_t n = VOLT_WINDOW_SAMPLES;
    if (n > ADC_RING_SIZE) n = ADC_RING_SIZE;
    uint32_t head = adc_head;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = (head + ADC_RING_SIZE - 1 - i) % ADC_RING_SIZE;
        win_samples[i] = adc_ring[idx];
    }
    // valid samples only (analogReadMilliVolts returns -1 on error)
    uint32_t valid = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (win_samples[i] >= 0) win_samples[valid++] = win_samples[i];
    }
    if (valid < 4) { *out_count = valid; *out_clip = false; *out_min = 0; *out_max = 0; return 0; }

    // median via sort of a copy
    static int32_t sorted[VOLT_WINDOW_SAMPLES];
    memcpy(sorted, win_samples, valid * sizeof(int32_t));
    qsort(sorted, valid, sizeof(int32_t), cmp_i32);
    float median = (valid & 1) ? (float)sorted[valid / 2]
                               : (float)(sorted[valid / 2 - 1] + sorted[valid / 2]) / 2.0f;

    // Hampel: median absolute deviation, reject > 5*MAD (floor 25 mV to avoid
    // rejecting everything on a very quiet signal)
    static int32_t devs[VOLT_WINDOW_SAMPLES];
    for (uint32_t i = 0; i < valid; i++) {
        float d = fabsf((float)win_samples[i] - median);
        devs[i] = (int32_t)d;
    }
    qsort(devs, valid, sizeof(int32_t), cmp_i32);
    float mad = (valid & 1) ? (float)devs[valid / 2]
                            : (float)(devs[valid / 2 - 1] + devs[valid / 2]) / 2.0f;
    float thresh = 5.0f * mad;
    if (thresh < 25.0f) thresh = 25.0f;

    double sum = 0.0;
    uint32_t kept = 0;
    int32_t mn = INT32_MAX, mx = INT32_MIN;
    bool clip = false;
    for (uint32_t i = 0; i < valid; i++) {
        float d = fabsf((float)win_samples[i] - median);
        if (d > thresh) continue; // spike reject
        sum += (double)win_samples[i];
        kept++;
        if (win_samples[i] < mn) mn = win_samples[i];
        if (win_samples[i] > mx) mx = win_samples[i];
        if (win_samples[i] > JCAPEX_CLIP_PIN_MV) clip = true;
    }
    if (kept == 0) { // pathological: fall back to plain mean of valid
        for (uint32_t i = 0; i < valid; i++) sum += (double)win_samples[i];
        kept = valid; mn = sorted[0]; mx = sorted[valid - 1];
    }
    *out_count = (uint16_t)kept;
    *out_clip = clip;
    *out_min = (uint16_t)(mn < 0 ? 0 : mn);
    *out_max = (uint16_t)(mx < 0 ? 0 : mx);
    return (uint16_t)(sum / (double)kept);
}

// ---------------------------------------------------------------------------
// CALIBRATION (NVS-persisted table, wear-aware writes only on commands)
// ---------------------------------------------------------------------------

static void cal_load(void) {
    memset(&cal_table, 0, sizeof(cal_table));
    cal_table_loaded = false;
    if (prefs.getBytes(NVS_KEY_CAL_TABLE, &cal_table, sizeof(cal_table)) == sizeof(cal_table)) {
        if (jcapex_cal_valid(&cal_table)) {
            cal_table_loaded = true;
            cal_id_active = cal_table.cal_id;
        } else {
            Serial.println("[CAL] Stored table failed CRC/version check - using legacy");
        }
    }
    cal_mode = prefs.getUChar(NVS_KEY_CAL_MODE, CAL_MODE_LEGACY);
    if (cal_mode == CAL_MODE_TABLE && !cal_table_loaded) cal_mode = CAL_MODE_LEGACY;
}

static void cal_save(void) {
    if (safe_mode) { Serial.println("[CAL] NVS writes disabled in SAFE MODE"); return; }
    jcapex_cal_seal(&cal_table);
    prefs.putBytes(NVS_KEY_CAL_TABLE, &cal_table, sizeof(cal_table));
    prefs.putUChar(NVS_KEY_CAL_MODE, cal_mode);
}

/** Convert raw mean pin mV -> calibrated pack volts using active mode. */
static float voltage_from_raw_mv(uint16_t raw_mv, bool* used_table) {
    float pack_v = jcapex_raw_to_pack_v(raw_mv);
    if (used_table) *used_table = false;
    if (cal_mode == CAL_MODE_TABLE && cal_table_loaded) {
        float v = jcapex_cal_lookup(&cal_table, raw_mv);
        if (v >= 0.0f) { if (used_table) *used_table = true; return v; }
    }
    return jcapex_legacy_calibrate(pack_v);
}

// ---------------------------------------------------------------------------
// GPS HELPERS
// ---------------------------------------------------------------------------

static void gps_detect_byte(uint8_t b) {
    if (gps_proto != 0) return;
    if (!gps_first_byte_ms) gps_first_byte_ms = millis();
    static uint8_t ubx_sync_state = 0; // 0 none, 1 saw 0xB5
    if (ubx_sync_state == 1) {
        ubx_sync_state = 0;
        if (b == 0x62) {
            gps_proto = 'U';
            Serial.println("[GPS] Module detected: u-blox UBX binary");
            return;
        }
    }
    if (b == '$') {
        gps_proto = 'N';
        Serial.println("[GPS] Module detected: NMEA (ASCII sentences)");
    } else if (b == 0xB5) {
        ubx_sync_state = 1;
    }
}

/** Send volatile (RAM-layer only) UBX-CFG-MSG enabling all NMEA @1Hz on UART1.
 *  Never saved to module flash. Harmless if module is not u-blox. */
static void gps_ublox_enable_nmea(void) {
    // UBX-CFG-MSG: class 0x06 id 0x01 len 3 payload {0xF0,0x00,0x01}
    // msgClass=NMEA(0xF0) msgID=all(0x00) rate=1Hz (RAM layer only, volatile)
    uint8_t out[11] = {0xB5,0x62,0x06,0x01,0x03,0x00,0xF0,0x00,0x01,0x00,0x00};
    uint8_t ck_a = 0, ck_b = 0;
    for (uint8_t i = 2; i <= 8; i++) { ck_a += out[i]; ck_b += ck_a; }
    out[9] = ck_a; out[10] = ck_b;
    GPSSerial.write(out, sizeof(out));
    GPSSerial.flush();
    Serial.println("[GPS] u-blox detected: enabled NMEA output (volatile, RAM only)");
}

static void gps_service(void) {
    while (GPSSerial.available()) {
        uint8_t b = (uint8_t)GPSSerial.read();
        nmea_rx_bytes++;
        gps_detect_byte(b);
        if (b == '$') gps_nmea_seen = true;
        if (gps.encode(b)) nmea_sentences++;
    }
    // If u-blox in UBX-only mode: no '$' sentences after 10 s -> enable NMEA once
    if (gps_proto == 'U' && !gps_nmea_seen && !gps_ubx_nmea_sent &&
        gps_first_byte_ms && (millis() - gps_first_byte_ms) > 10000) {
        gps_ublox_enable_nmea();
        gps_ubx_nmea_sent = true;
    }
    if (gps_proto == 0 && gps_first_byte_ms && (millis() - gps_first_byte_ms) > 20000) {
        gps_proto = 'N'; // assume NMEA; most modules are
        Serial.println("[GPS] No banner seen; assuming NMEA");
    }
}

static bool gps_has_fix(void) {
    return gps.location.isValid() && gps.location.age() < GPS_FIX_MAX_AGE_MS;
}

static float gps_hdop(void) {
    return gps.hdop.isValid() ? gps.hdop.value() : 99.0f;
}

static uint8_t gps_sats(void) {
    return gps.satellites.isValid() ? (uint8_t)gps.satellites.value() : 0;
}

static float gps_speed_mph(void) {
    if (!gps.speed.isValid()) return 0.0f;
    float mph = gps.speed.mph();
    // treat <0.5 mph as 0 only when hdop is acceptable
    if (mph < GPS_SPEED_ZERO_MPH && gps_hdop() <= GPS_MAX_HDOP_VALID) mph = 0.0f;
    return mph;
}

static void gps_odometer_update(bool fix_valid, double lat, double lng) {
    if (!fix_valid) return;
    if (odo_have_last) {
        // haversine, meters
        double r = 6371000.0;
        double dlat = (lat - odo_last_lat) * M_PI / 180.0;
        double dlng = (lng - odo_last_lng) * M_PI / 180.0;
        double a = sin(dlat/2)*sin(dlat/2) +
                   cos(odo_last_lat*M_PI/180.0)*cos(lat*M_PI/180.0)*sin(dlng/2)*sin(dlng/2);
        odo_meters += r * 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
    }
    odo_last_lat = lat; odo_last_lng = lng; odo_have_last = true;
}

// ---------------------------------------------------------------------------
// RADIO
// ---------------------------------------------------------------------------

// DIO1 ISR: called on TX_DONE (and RX irqs if enabled). Keep it trivial.
static void IRAM_ATTR dio1_isr(void) {
    tx_irq_flag = true;
}

static int16_t radio_init_once(void) {
    ConfigLoRa_t cfg;   // RadioLib 7.x: frequency in MHz, bandwidth in kHz
    cfg.frequency       = LORA_FREQ_MHZ;
    cfg.bandwidth       = LORA_BANDWIDTH_KHZ;
    cfg.spreadingFactor = LORA_SPREADING_FACTOR;
    cfg.codingRate      = LORA_CODING_RATE;
    cfg.syncWord        = LORA_SYNC_WORD;
    cfg.power           = LORA_TX_POWER_DBM;
    cfg.preambleLength  = LORA_PREAMBLE_LEN;
    return radio.begin(cfg);
}

static bool radio_init_with_retries(void) {
    int16_t state = RADIOLIB_ERR_NONE;
    for (int attempt = 0; attempt < RADIO_INIT_MAX_RETRIES; attempt++) {
        state = radio_init_once();
        if (state == RADIOLIB_ERR_NONE) { radio_ok = true; return true; }
        Serial.printf("[RADIO] init attempt %d failed: %d\n", attempt + 1, state);
        delay(RADIO_INIT_BACKOFF_MS << attempt); // exponential backoff
    }
    radio_ok = false;
    return false;
}

static void radio_reinit(void) {
    Serial.println("[RADIO] re-initializing...");
    radio_ok = false;
    tx_in_flight = false;
    if (radio_init_with_retries()) {
        radio.setDio1Action(dio1_isr);
        Serial.println("[RADIO] recovered");
    } else {
        Serial.println("[RADIO] permanent failure - will retry on next TX");
    }
}

// ---------------------------------------------------------------------------
// TELEMETRY PACKET BUILD + TX
// ---------------------------------------------------------------------------

static void build_packet(uint8_t* out, uint16_t raw_mv, uint16_t volts_x100,
                         uint16_t vmin_x100, uint16_t vmax_x100, uint16_t sample_count,
                         bool adc_fault, bool volt_clipped, bool gps_valid, bool gps_stale,
                         float volts_real) {
    static JCApexPacket p; // static: avoid stack churn
    memset(&p, 0, sizeof(p));
    p.seq        = tx_seq++;
    p.boot       = boot_count;
    p.uptime_ms  = millis();

    // GPS UTC HHMMSScc
    if (gps.time.isValid()) {
        p.gps_utc = (uint32_t)gps.time.hour() * 1000000UL +
                    (uint32_t)gps.time.minute() * 10000UL +
                    (uint32_t)gps.time.second() * 100UL +
                    (uint32_t)gps.time.centisecond();
    }

    if (gps_valid) {
        p.lat = (int32_t)lrint(gps.location.lat() * 1e7);
        p.lng = (int32_t)lrint(gps.location.lng() * 1e7);
    } else if (gps_stale && odo_have_last) {
        // stale: send last known position flagged as stale, never as live
        p.lat = (int32_t)lrint(odo_last_lat * 1e7);
        p.lng = (int32_t)lrint(odo_last_lng * 1e7);
    }

    p.speed   = (uint16_t)lrintf(gps_speed_mph() * 100.0f);
    uint32_t age_ms = gps.location.isValid() ? gps.location.age() : 0xFFFFFFFFUL;
    p.fix_age = (age_ms == 0xFFFFFFFFUL) ? 255 : (uint8_t)min(age_ms / 50UL, 255UL);
    p.hdop    = (uint8_t)lrintf(min(gps_hdop(), 25.4f) * 10.0f);
    p.sats    = gps_sats();

    p.volts = volts_x100;
    p.vmin  = vmin_x100;
    p.vmax  = vmax_x100;
    p.raw_mv = raw_mv;
    p.cal_id = cal_id_active;

    uint8_t flags = 0;
    if (gps_valid)  flags |= JCAPEX_FLAG_GPS_VALID;
    if (gps_stale)  flags |= JCAPEX_FLAG_GPS_STALE;
    if (volt_clipped) flags |= JCAPEX_FLAG_VOLT_CLIPPED;
    if (adc_fault)  flags |= JCAPEX_FLAG_ADC_FAULT;
    if (cal_mode == CAL_MODE_TABLE && cal_table_loaded) flags |= JCAPEX_FLAG_CALIBRATED;
    if (volts_real < VOLT_LOW_ALARM) flags |= JCAPEX_FLAG_LOW_VOLTAGE;
    if (safe_mode)  flags |= JCAPEX_FLAG_SAFE_MODE;
    p.flags = flags;

    (void)sample_count; // sample count reported on serial/OLED diagnostics
    jcapex_encode(&p, out, sizeof(JCApexPacket));
}

static void transmit_tick(void) {
    if (!radio_ok) { radio_reinit(); if (!radio_ok) return; }
    if (tx_in_flight) {
        if (tx_done || tx_irq_flag) {
            // TX_DONE seen
            tx_done = true; tx_in_flight = false; tx_ok++;
            tx_irq_flag = false;
            radio.standby();
        } else if ((millis() - tx_start_ms) > TX_TIMEOUT_MS) {
            tx_in_flight = false; tx_timeout++;
            Serial.println("[TX] timeout waiting for TX_DONE - re-init radio");
            radio_reinit();
            return;
        } else {
            return; // still transmitting (~240 ms)
        }
    }
    if (tx_in_flight) return;

    // --- sample window ---
    uint32_t count; bool clip; uint16_t vmin, vmax;
    uint16_t raw_mv = compute_window_stats(&count, &clip, &vmin, &vmax);
    bool adc_fault = (adc_errors > 0 && count == 0);
    if (count == 0) { raw_mv = 0; clip = false; vmin = vmax = 0; }

    bool used_table;
    float volts_f = voltage_from_raw_mv(raw_mv, &used_table);
    if (volts_f < 0.0f) volts_f = 0.0f;
    if (volts_f > 655.35f) volts_f = 655.35f;
    // window min/max in calibrated volts (scale raw min/max through same path)
    bool ut2; float vmin_f = voltage_from_raw_mv((uint16_t)(vmin ? vmin : raw_mv), &ut2);
    float vmax_f = voltage_from_raw_mv((uint16_t)(vmax ? vmax : raw_mv), &ut2);
    if (vmin_f < 0) vmin_f = 0; if (vmax_f < 0) vmax_f = 0;
    if (vmax_f > 655.35f) vmax_f = 655.35f; if (vmin_f > 655.35f) vmin_f = 655.35f;

    // --- GPS state ---
    bool has_fix = gps_has_fix();
    uint8_t sats = gps_sats();
    float hdop = gps_hdop();
    bool gps_valid = has_fix && sats >= GPS_MIN_SATS_VALID && hdop <= GPS_MAX_HDOP_VALID;
    bool gps_stale = !gps_valid && gps.location.isValid(); // has some fix data but degraded
    if (!gps.location.isValid()) gps_stale = false;

    double lat = gps.location.isValid() ? gps.location.lat() : 0.0;
    double lng = gps.location.isValid() ? gps.location.lng() : 0.0;
    gps_odometer_update(gps_valid, lat, lng);

    last_volts_display = volts_f;
    last_raw_mv_display = raw_mv;

    uint16_t volts_x100  = (uint16_t)lrintf(volts_f * 100.0f);
    uint16_t vmin_x100   = (uint16_t)lrintf(vmin_f * 100.0f);
    uint16_t vmax_x100   = (uint16_t)lrintf(vmax_f * 100.0f);

    uint8_t pkt[JCAPEX_PACKET_SIZE];
    build_packet(pkt, raw_mv, volts_x100, vmin_x100, vmax_x100,
                 (uint16_t)count, adc_fault, clip, gps_valid, gps_stale, volts_f);

    // clear done flag BEFORE transmit
    tx_irq_flag = false; tx_done = false;
    tx_start_ms = millis();
    tx_in_flight = true;
    int16_t st = radio.startTransmit(pkt, sizeof(pkt));
    if (st != RADIOLIB_ERR_NONE) {
        tx_in_flight = false; tx_err++;
        Serial.printf("[TX] startTransmit failed: %d\n", st);
        radio_reinit();
        return;
    }

    // console telemetry (compact, no heap String churn in hot path is N/A here
    // since this runs once per second)
    Serial.printf("TX seq=%u V=%.2f raw=%umV min=%.2f max=%.2f n=%u %s%s%s odo=%.1fm\n",
                  (unsigned)(tx_seq - 1), volts_f, (unsigned)raw_mv,
                  vmin_f, vmax_f, (unsigned)count,
                  gps_valid ? "GPS " : (gps_stale ? "GPS?" : "--- "),
                  clip ? "CLIP " : "", safe_mode ? "SAFE" : "");
}

// ---------------------------------------------------------------------------
// OLED (<= 2 Hz, never blocks sampling/GPS meaningfully)
// ---------------------------------------------------------------------------

static void oled_draw(void) {
    display.clear();
    display.setFont(ArialMT_Plain_10);

    // warning banner logic shared by both pages
    bool warn_clip = false, warn_gps = false, warn_adc = false, warn_radio = false;
    {
        uint32_t c; bool cl; uint16_t mn, mx;
        uint16_t rm = compute_window_stats(&c, &cl, &mn, &mx);
        warn_clip = cl;
        warn_adc = (adc_errors > 0 && c == 0);
        warn_gps = !(gps_has_fix() && gps_sats() >= GPS_MIN_SATS_VALID);
        warn_radio = !radio_ok;
        (void)rm;
    }

    if (safe_mode) {
        display.drawString(0, 0, "!!! SAFE MODE !!!");
    }

    if (oled_page == 0) {
        // ---- PAGE 1: volts + GPS + TX ----
        display.setFont(ArialMT_Plain_24);
        char vb[16];
        snprintf(vb, sizeof(vb), "%.1fV", last_volts_display);
        display.drawString(0, 0, vb);
        display.setFont(ArialMT_Plain_10);
        char line[24];
        snprintf(line, sizeof(line), "%s CAL=%s", cal_mode == CAL_MODE_TABLE ? "TBL" : "LEG",
                 cal_table_loaded ? "ok" : "no");
        display.drawString(0, 26, line);

        if (gps_has_fix()) {
            snprintf(line, sizeof(line), "GPS %d sats %.1fmph", (int)gps_sats(), gps_speed_mph());
        } else {
            snprintf(line, sizeof(line), "GPS WAIT");
        }
        display.drawString(0, 38, line);

        snprintf(line, sizeof(line), "TX %lu ok %lu err", (unsigned long)tx_ok, (unsigned long)tx_err);
        display.drawString(0, 50, line);
    } else {
        // ---- PAGE 2: diagnostics ----
        uint32_t c; bool cl; uint16_t mn, mx;
        uint16_t rm = compute_window_stats(&c, &cl, &mn, &mx);
        display.setFont(ArialMT_Plain_10);
        char line[24];
        snprintf(line, sizeof(line), "raw %umV n=%u", (unsigned)rm, (unsigned)c);
        display.drawString(0, 0, line);
        snprintf(line, sizeof(line), "cal %s id=%u", cal_mode == CAL_MODE_TABLE ? "TBL" : "LEG", cal_id_active);
        display.drawString(0, 12, line);
        snprintf(line, sizeof(line), "hdop %.1f age %lums", gps_hdop(),
                 (unsigned long)(gps.location.isValid() ? gps.location.age() : 0));
        display.drawString(0, 24, line);
        snprintf(line, sizeof(line), "txe %lu tmo %lu", (unsigned long)tx_err, (unsigned long)tx_timeout);
        display.drawString(0, 36, line);
        snprintf(line, sizeof(line), "boot %u rst %s", (unsigned)boot_count, reset_reason_str);
        display.drawString(0, 47, line);
    }

    // warning banners (bottom line)
    display.setFont(ArialMT_Plain_10);
    char warn[40] = "";
    if (warn_clip) strcat(warn, "CLIP ");
    if (warn_gps)  strcat(warn, "GPS! ");
    if (warn_adc)  strcat(warn, "ADC! ");
    if (warn_radio) strcat(warn, "RADIO! ");
    if (safe_mode) strcat(warn, "SAFE ");
    if (warn[0]) display.drawString(0, 56, warn);

    display.display();
}

// ---------------------------------------------------------------------------
// SERIAL COMMANDS (non-blocking line reader)
// ---------------------------------------------------------------------------

static void cmd_print_status(void) {
    Serial.println("===== JC-APEX TX STATUS =====");
    Serial.printf("uptime_ms=%lu boot=%u reset=%s safe_mode=%d\n",
                  (unsigned long)millis(), boot_count, reset_reason_str, safe_mode);
    Serial.printf("radio_ok=%d tx_ok=%lu tx_err=%lu tx_timeout=%lu\n",
                  radio_ok, (unsigned long)tx_ok, (unsigned long)tx_err,
                  (unsigned long)tx_timeout);
    Serial.printf("gps_proto=%c fix=%d sats=%d hdop=%.1f age=%lums speed=%.1f\n",
                  gps_proto ? gps_proto : '?', gps_has_fix(), (int)gps_sats(), gps_hdop(),
                  (unsigned long)(gps.location.isValid() ? gps.location.age() : 0),
                  gps_speed_mph());
    Serial.printf("odo_m=%.1f nmea_bytes=%lu nmea_sent=%lu\n", odo_meters,
                  (unsigned long)nmea_rx_bytes, (unsigned long)nmea_sentences);
    Serial.printf("adc_total=%lu adc_err=%lu head=%lu\n",
                  (unsigned long)adc_total, (unsigned long)adc_errors,
                  (unsigned long)adc_head);
    Serial.printf("cal_mode=%s table_loaded=%d cal_id=%u points=%u\n",
                  cal_mode == CAL_MODE_TABLE ? "TABLE" : "LEGACY",
                  cal_table_loaded, cal_id_active, cal_table.count);
    Serial.printf("packet=%d bytes airtime~%.0fms @%dms interval\n",
                  JCAPEX_PACKET_SIZE,
                  jcapex_airtime_ms(LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
                                    LORA_CODING_RATE, LORA_PREAMBLE_LEN,
                                    JCAPEX_PACKET_SIZE),
                  TX_INTERVAL_MS);
    Serial.println("================================");
}

static void cmd_calv(float true_volts) {
    if (safe_mode) { Serial.println("[CAL] disabled in SAFE MODE"); return; }
    if (true_volts < VOLT_MIN_REASONABLE || true_volts > VOLT_MAX_REASONABLE) {
        Serial.printf("[CAL] rejected: %.2fV outside %.0f..%.0fV\n",
                      true_volts, VOLT_MIN_REASONABLE, VOLT_MAX_REASONABLE);
        return;
    }
    uint32_t c; bool cl; uint16_t mn, mx;
    uint16_t raw_mv = compute_window_stats(&c, &cl, &mn, &mx);
    if (c < 8) { Serial.println("[CAL] not enough samples"); return; }

    // take a short fresh average for the point (more stable than window mean)
    double sum = 0; uint32_t n = 0;
    uint32_t head = adc_head;
    for (uint32_t i = 0; i < 100 && n < 50; i++) {
        int32_t v = adc_ring[(head + ADC_RING_SIZE - 1 - i) % ADC_RING_SIZE];
        if (v >= 0) { sum += v; n++; }
    }
    if (n == 0) { Serial.println("[CAL] ADC read failed"); return; }
    uint16_t pt_raw = (uint16_t)(sum / n);

    // residual vs legacy prediction at this raw value
    float pack_pred = jcapex_raw_to_pack_v(pt_raw);
    float legacy_pred = jcapex_legacy_calibrate(pack_pred);
    float residual = true_volts - legacy_pred;
    Serial.printf("[CAL] point raw=%umV true=%.2fV legacy_pred=%.2fV residual=%+.3fV\n",
                  pt_raw, true_volts, legacy_pred, residual);

    // insert sorted by raw_mv, replacing a point within 30 mV
    uint8_t pos = cal_table.count;
    for (uint8_t i = 0; i < cal_table.count; i++) {
        if (abs((int)cal_table.points[i].raw_mv - (int)pt_raw) < 30) {
            cal_table.points[i].raw_mv = pt_raw;
            cal_table.points[i].true_v_x100 = (uint16_t)lrintf(true_volts * 100.0f);
            cal_table.count = cal_table.count; // unchanged
            cal_save();
            Serial.printf("[CAL] updated point %u -> saved\n", i);
            return;
        }
        if (cal_table.points[i].raw_mv > pt_raw && pos == cal_table.count) pos = i;
    }
    if (cal_table.count >= JCAPEX_MAX_CAL_POINTS) {
        Serial.println("[CAL] table full (8 points); use CAL_DEL first");
        return;
    }
    for (uint8_t i = cal_table.count; i > pos; i--) cal_table.points[i] = cal_table.points[i-1];
    cal_table.points[pos].raw_mv = pt_raw;
    cal_table.points[pos].true_v_x100 = (uint16_t)lrintf(true_volts * 100.0f);
    cal_table.count++;
    cal_table.table_version = JCAPEX_CAL_TABLE_VERSION;
    cal_table.sampling_cfg_ver = JCAPEX_CAL_SAMPLING_CFG_VER;
    cal_table.cal_id = 1;
    jcapex_cal_seal(&cal_table);
    cal_table_loaded = jcapex_cal_valid(&cal_table);
    cal_id_active = cal_table.cal_id;
    cal_save();
    // print residuals of all points vs legacy
    Serial.println("[CAL] table now:");
    for (uint8_t i = 0; i < cal_table.count; i++) {
        float pv = jcapex_raw_to_pack_v(cal_table.points[i].raw_mv);
        float lp = jcapex_legacy_calibrate(pv);
        float tv = cal_table.points[i].true_v_x100 / 100.0f;
        Serial.printf("  #%u raw=%umV true=%.2f legacy=%.2f resid=%+.3f\n",
                      i, cal_table.points[i].raw_mv, tv, lp, tv - lp);
    }
}

static void cmd_cal_del(int n) {
    if (safe_mode) { Serial.println("[CAL] disabled in SAFE MODE"); return; }
    if (n < 0 || n >= cal_table.count) { Serial.println("[CAL] bad index"); return; }
    for (uint8_t i = n; i + 1 < cal_table.count; i++) cal_table.points[i] = cal_table.points[i+1];
    cal_table.count--;
    cal_save();
    Serial.printf("[CAL] deleted point %d, %u remain\n", n, cal_table.count);
}

static void handle_command(char* line) {
    // trim
    while (*line == ' ' || *line == '\t') line++;
    char* end = line + strlen(line);
    while (end > line && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
    if (!*line) return;

    if (!strcasecmp(line, "STATUS")) { cmd_print_status(); return; }
    if (!strcasecmp(line, "DIAG")) {
        // A/B: legacy vs table vs raw, side by side
        uint32_t c; bool cl; uint16_t mn, mx;
        uint16_t raw = compute_window_stats(&c, &cl, &mn, &mx);
        bool ut; float tv = -1;
        if (cal_table_loaded) tv = jcapex_cal_lookup(&cal_table, raw);
        float pack = jcapex_raw_to_pack_v(raw);
        float leg = jcapex_legacy_calibrate(pack);
        Serial.printf("DIAG raw=%umV pack_raw=%.3fV legacy=%.3fV table=%s%.3fV clip=%d cal_mode=%s\n",
                      raw, pack, leg, tv >= 0 ? "" : "n/a ", tv >= 0 ? tv : 0.0f,
                      cl, cal_mode == CAL_MODE_TABLE ? "TABLE" : "LEGACY");
        return;
    }
    if (!strcasecmp(line, "REBOOT")) { Serial.println("[CMD] rebooting"); delay(50); ESP.restart(); }
    if (!strcasecmp(line, "CAL_LEGACY")) {
        cal_mode = CAL_MODE_LEGACY; prefs.putUChar(NVS_KEY_CAL_MODE, cal_mode);
        Serial.println("[CAL] mode=LEGACY (baseline formula)"); return;
    }
    if (!strcasecmp(line, "CAL_TABLE")) {
        if (!cal_table_loaded) { Serial.println("[CAL] no valid table; run CALV points first"); return; }
        cal_mode = CAL_MODE_TABLE; prefs.putUChar(NVS_KEY_CAL_MODE, cal_mode);
        Serial.println("[CAL] mode=TABLE (piecewise calibration)"); return;
    }
    if (!strcasecmp(line, "CAL_CLEAR")) {
        if (safe_mode) { Serial.println("[CAL] disabled in SAFE MODE"); return; }
        memset(&cal_table, 0, sizeof(cal_table)); cal_table_loaded = false;
        cal_mode = CAL_MODE_LEGACY;
        prefs.remove(NVS_KEY_CAL_TABLE); prefs.putUChar(NVS_KEY_CAL_MODE, cal_mode);
        Serial.println("[CAL] table cleared, mode=LEGACY"); return;
    }
    if (!strncasecmp(line, "CALV ", 5)) {
        float v = strtof(line + 5, NULL);
        if (v > 0) cmd_calv(v); else Serial.println("[CAL] usage: CALV <true_volts>");
        return;
    }
    if (!strncasecmp(line, "CAL_DEL ", 8)) {
        cmd_cal_del(atoi(line + 8)); return;
    }
    if (!strncasecmp(line, "CAL_LIST", 8)) {
        Serial.printf("[CAL] mode=%s loaded=%d count=%u\n",
                      cal_mode == CAL_MODE_TABLE ? "TABLE" : "LEGACY",
                      cal_table_loaded, cal_table.count);
        for (uint8_t i = 0; i < cal_table.count; i++) {
            Serial.printf("  #%u raw=%umV true=%.2fV\n", i,
                          cal_table.points[i].raw_mv,
                          cal_table.points[i].true_v_x100 / 100.0f);
        }
        return;
    }
    Serial.printf("[CMD] unknown: %s\n", line);
}

static void serial_rx_service(void) {
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            if (cmd_len > 0) {
                cmd_buf[cmd_len] = 0;
                handle_command(cmd_buf);
                cmd_len = 0;
            }
        } else if (cmd_len < sizeof(cmd_buf) - 1) {
            cmd_buf[cmd_len++] = c;
        } else {
            cmd_len = 0; // overflow: drop line
        }
    }
}

// ---------------------------------------------------------------------------
// BOOT COUNTER / SAFE MODE
// ---------------------------------------------------------------------------

static void boot_counter_update(void) {
    // Decaying counter of abnormal (non-poweron) resets. Power-on or deep
    // sleep resets decay it; WDT/panic/sw resets increment it. Crossing
    // SAFE_MODE_MAX_RESETS boots into SAFE MODE.
    uint8_t abnormal = prefs.getUChar("abnormal_resets", 0);
    if (reset_reason == ESP_RST_POWERON || reset_reason == ESP_RST_DEEPSLEEP) {
        abnormal = 0;
    } else {
        if (abnormal < 250) abnormal++;
    }
    prefs.putUChar("abnormal_resets", abnormal);
    if (abnormal >= SAFE_MODE_MAX_RESETS) {
        safe_mode = true;
        cal_mode = CAL_MODE_LEGACY;
        Serial.printf("[SAFE] %d abnormal resets -> SAFE MODE (legacy cal, NVS writes off)\n", abnormal);
    }

    boot_count = prefs.getUShort(NVS_KEY_BOOT_COUNT, 0);
    boot_count++;
    if (boot_count == 0) boot_count = 1; // wrap guard
    prefs.putUShort(NVS_KEY_BOOT_COUNT, boot_count);
}

// ---------------------------------------------------------------------------
// SETUP / LOOP
// ---------------------------------------------------------------------------

void setup() {
    heltec_setup(); // Serial 115200 + OLED init

    reset_reason = esp_reset_reason();
    reset_reason_str = reset_reason_name(reset_reason);

    Serial.println();
    Serial.println("==============================================");
    Serial.println(" JC-APEX TX v3.0 (frozen hardware)");
    Serial.printf(" reset=%s\n", reset_reason_str);

    // --- NVS: boot counter + safe mode + calibration ---
    prefs.begin(NVS_NAMESPACE, false);
    boot_counter_update();
    cal_load();

    // --- GPS UART1: enlarge RX buffer BEFORE begin (115200 baud) ---
    GPSSerial.setRxBufferSize(GPS_RX_BUFFER_SIZE);
    GPSSerial.begin(GPS_BAUD, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);

    // --- ADC: 12-bit, 11 dB attenuation on GPIO19 ---
    analogReadResolution(12);
    analogSetPinAttenuation(PIN_VOLTAGE_ADC, ADC_ATTEN);

    // --- Watchdog: subscribe loopTask ---
    enableLoopWDT();

    // --- Sampler task on core 0 ---
    xTaskCreatePinnedToCore(adc_sampler_task, "adc_samp", 3072, NULL, 2, &adc_task_handle, 0);

    // --- Radio init with retries ---
    Serial.println("[RADIO] initializing SX1262...");
    if (!radio_init_with_retries()) {
        // permanent failure: show error on OLED, print, reboot after delay
        display.clear();
        display.setFont(ArialMT_Plain_16);
        display.drawString(0, 0, "RADIO INIT FAIL");
        display.setFont(ArialMT_Plain_10);
        display.drawString(0, 24, "rebooting...");
        display.display();
        Serial.printf("[RADIO] FATAL init failure, rebooting in %d ms\n", RADIO_REBOOT_DELAY_MS);
        delay(RADIO_REBOOT_DELAY_MS);
        ESP.restart();
    }
    radio.setDio1Action(dio1_isr);
    Serial.println("[RADIO] ready");

    // airtime report
    float at_ms = jcapex_airtime_ms(LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
                                    LORA_CODING_RATE, LORA_PREAMBLE_LEN,
                                    JCAPEX_PACKET_SIZE);
    Serial.printf("[RF] %d-byte packet airtime ~%.1f ms, interval %d ms, duty ~%.1f%%\n",
                  JCAPEX_PACKET_SIZE, at_ms, TX_INTERVAL_MS,
                  jcapex_duty_pct(at_ms, TX_INTERVAL_MS));

    Serial.println("TX ready. Commands: STATUS DIAG CALV CAL_LIST CAL_DEL CAL_CLEAR CAL_LEGACY CAL_TABLE REBOOT");
}

void loop() {
    heltec_loop();          // button + power management
    feedLoopWDT();

    gps_service();
    serial_rx_service();

    static uint32_t last_tx = 0;
    if (millis() - last_tx >= TX_INTERVAL_MS) {
        last_tx = millis();
        transmit_tick();
    }

    if (millis() - oled_last_update >= OLED_UPDATE_INTERVAL_MS) {
        oled_last_update = millis();
        oled_draw();
    }

    delay(1); // yield; keep loop non-blocking
}
