/**
 * ============================================================================
 * JC-APEX TELEMETRY — RECEIVER (PIT/GATEWAY NODE) v3.0 — FROZEN HARDWARE
 * ============================================================================
 * Board : Heltec WiFi LoRa 32 (V3) — ESP32-S3 + SX1262 + SSD1306
 * Radio : SX1262 LoRa 905.2 MHz / BW 250 kHz / SF9 / CR 4/7 / sync 0x12
 * Link  : interrupt-driven RX (DIO1) -> validate -> JSON lines @115200
 *         to the Python gateway + 1 Hz STATUS heartbeat + OLED status.
 *
 * GATEWAY CONTRACT (gateway/run_bridge.py):
 *   Telemetry line: {"id":seq,"seq":n,"volts":V,"lat":..,"lng":..,
 *                    "sats":n,"speed_g":mph,"rssi":dBm,"snr":dB,
 *                    "boot":n,"uptime_ms":ms,"flags":n,"loss_pct":f,
 *                    "hdop":f,"fix_age_ms":ms,"vmin":V,"vmax":V,
 *                    "raw_mv":mV,"quality":0-100,"cal_id":n,"utc":n,"t_ms":ms}
 *   Heartbeat line: {"type":"status","link":bool,"last_rx_age_ms":ms,
 *                    "ok":n,"bad":n,"loss_pct":f,"rssi":dBm,"snr":dB}
 *
 * SERIAL COMMANDS: STATUS | SIM | SIM_OFF | REBOOT
 *
 * !!! NEVER transmit without an antenna attached (PA damage). !!!
 * ============================================================================
 */

#include <heltec_unofficial.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

#include "../common/jcapex_protocol.h"
#include "config.h"

// ---------------------------------------------------------------------------
// GLOBALS
// ---------------------------------------------------------------------------

Preferences prefs;

// --- Radio RX state ---------------------------------------------------------
static volatile bool dio1_flag = false;
static bool     rx_in_progress = false;
static uint8_t  rx_buf[RX_BUFFER_SIZE];
static float    last_rssi = 0.0f, last_snr = 0.0f;
static uint32_t last_packet_ms = 0;
static uint32_t radio_init_ms = 0;
static uint32_t radio_reinits = 0;

// --- Link stats ---------------------------------------------------------------
static JCApexLinkStats link_stats;
static uint32_t reject_bad_len = 0, reject_bad_magic = 0,
                 reject_bad_version = 0, reject_bad_crc = 0;
static uint32_t version_mismatch_seen = 0;

// --- Last decoded packet (for OLED/heartbeat) ----------------------------------
static JCApexPacket last_pkt;
static bool     have_pkt = false;
static float    last_volts = 0.0f, last_speed = 0.0f;
static uint8_t  last_sats = 0, last_flags = 0;
static uint8_t  last_quality = 0;

// --- System --------------------------------------------------------------------
static uint16_t boot_count = 0;
static bool     safe_mode = false;
static const char* reset_reason_str = "UNKNOWN";
static esp_reset_reason_t reset_reason = ESP_RST_UNKNOWN;
static uint8_t  oled_page = 0;
static uint32_t oled_last_update = 0;

// --- Commands -------------------------------------------------------------------
static char     cmd_buf[96];
static uint8_t  cmd_len = 0;

// --- Simulation ------------------------------------------------------------------
static bool     sim_mode = false;
static uint32_t sim_seq = SIM_SEQ_START;
static uint32_t sim_last_ms = 0;
static int32_t  sim_lat_x1e7 = 339500000;   // demo coords (overridable)
static int32_t  sim_lng_x1e7 = -84550000;

// ---------------------------------------------------------------------------
// UTILITIES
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
// RADIO
// ---------------------------------------------------------------------------

static void IRAM_ATTR dio1_isr(void) {
    dio1_flag = true;
}

static int16_t radio_init_once(void) {
    ConfigLoRa_t cfg;   // RadioLib 7.x: frequency in MHz, bandwidth in kHz
    cfg.frequency       = LORA_FREQ_MHZ;
    cfg.bandwidth       = LORA_BANDWIDTH_KHZ;
    cfg.spreadingFactor = LORA_SPREADING_FACTOR;
    cfg.codingRate      = LORA_CODING_RATE;
    cfg.syncWord        = LORA_SYNC_WORD;
    cfg.power           = 0;               // RX node: PA off-ish (0 dBm max)
    cfg.preambleLength  = LORA_PREAMBLE_LEN;
    return radio.begin(cfg);
}

static bool radio_reinit(void) {
    int16_t state = RADIOLIB_ERR_NONE;
    for (int i = 0; i < RADIO_INIT_MAX_RETRIES; i++) {
        state = radio_init_once();
        if (state == RADIOLIB_ERR_NONE) {
            radio.setDio1Action(dio1_isr);
            rx_in_progress = false;
            radio_reinits++;
            radio_init_ms = millis();
            Serial.printf("[RADIO] init ok (reinit #%lu)\n", (unsigned long)radio_reinits);
            return true;
        }
        Serial.printf("[RADIO] init attempt %d failed: %d\n", i + 1, state);
        delay(RADIO_INIT_BACKOFF_MS << i);
    }
    Serial.println("[RADIO] init failed permanently");
    return false;
}

static void radio_arm_rx(void) {
    // always re-arm after every packet/error; infinite timeout = stay in RX
    int16_t st = radio.startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF);
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("[RX] startReceive failed: %d - re-init\n", st);
        radio_reinit();
        radio_arm_rx();
    } else {
        rx_in_progress = true;
    }
}

// ---------------------------------------------------------------------------
// PACKET -> JSON (gateway contract; printf only, no heap String churn)
// ---------------------------------------------------------------------------

static uint8_t compute_quality(const JCApexPacket* p) {
    int q = 100;
    if (!(p->flags & JCAPEX_FLAG_GPS_VALID)) q -= 30;
    if (p->flags & JCAPEX_FLAG_GPS_STALE)  q -= 10;
    if (p->flags & JCAPEX_FLAG_VOLT_CLIPPED) q -= 15;
    if (p->flags & JCAPEX_FLAG_ADC_FAULT) q -= 25;
    if (p->hdop > 30) q -= 10; // hdop > 3.0
    if (q < 0) q = 0;
    return (uint8_t)q;
}

static void emit_data_json(const JCApexPacket* p, bool sim) {
    float volts   = p->volts / 100.0f;
    float vmin    = p->vmin  / 100.0f;
    float vmax    = p->vmax  / 100.0f;
    float lat     = p->lat / 1e7;
    float lng     = p->lng / 1e7;
    float speed   = p->speed / 100.0f;
    float hdop    = p->hdop / 10.0f;
    uint32_t fix_age_ms = (uint32_t)p->fix_age * 50UL;
    if (p->fix_age == 255) fix_age_ms = 0;
    uint32_t loss_x10 = (uint32_t)(jcapex_link_loss_pct(&link_stats) * 10.0f);

    Serial.printf(
        "{\"id\":%u,\"seq\":%u,\"boot\":%u,\"uptime_ms\":%lu,\"utc\":%lu,"
        "\"t_ms\":%lu,\"volts\":%.2f,\"lat\":%.7f,\"lng\":%.7f,\"sats\":%u,"
        "\"speed_g\":%.2f,\"hdop\":%.1f,\"fix_age_ms\":%lu,"
        "\"vmin\":%.2f,\"vmax\":%.2f,\"raw_mv\":%u,\"cal_id\":%u,"
        "\"flags\":%u,\"quality\":%u,\"loss_pct\":%.1f,"
        "\"rssi\":%.1f,\"snr\":%.1f%s}\n",
        (unsigned)p->seq, (unsigned)p->seq, (unsigned)p->boot,
        (unsigned long)p->uptime_ms, (unsigned long)p->gps_utc,
        (unsigned long)millis(),
        volts, lat, lng, (unsigned)p->sats, speed, hdop,
        (unsigned long)fix_age_ms,
        vmin, vmax, (unsigned)p->raw_mv, (unsigned)p->cal_id,
        (unsigned)p->flags, (unsigned)compute_quality(p),
        (float)loss_x10 / 10.0f,
        last_rssi, last_snr,
        sim ? ",\"sim\":true" : "");
}

static void emit_heartbeat(void) {
    bool link_up = (link_stats.rx_ok > 0) && ((millis() - last_packet_ms) < LINK_LOST_AGE_MS);
    uint32_t age = link_stats.rx_ok ? (millis() - last_packet_ms) : 0;
    Serial.printf(
        "{\"type\":\"status\",\"link\":%s,\"last_rx_age_ms\":%lu,"
        "\"ok\":%lu,\"bad\":%lu,\"loss_pct\":%.1f,"
        "\"rssi\":%.1f,\"snr\":%.1f,\"reinits\":%lu}\n",
        link_up ? "true" : "false",
        (unsigned long)age,
        (unsigned long)link_stats.rx_ok, (unsigned long)link_stats.rx_bad,
        jcapex_link_loss_pct(&link_stats),
        last_rssi, last_snr, (unsigned long)radio_reinits);
}

// ---------------------------------------------------------------------------
// RX ISR HANDLER (main loop context)
// ---------------------------------------------------------------------------

static void handle_rx_event(void) {
    dio1_flag = false;
    uint32_t irq = radio.getIrqFlags();
    if (irq & (1UL << RADIOLIB_IRQ_RX_DONE)) {
        size_t len = radio.getPacketLength(false);
        if (len > RX_BUFFER_SIZE) len = RX_BUFFER_SIZE;
        int16_t st = radio.readData(rx_buf, len);
        last_rssi = radio.getRSSI();
        last_snr  = radio.getSNR();
        last_packet_ms = millis();
        if (st == RADIOLIB_ERR_NONE) {
            JCApexPacket pkt;
            JCApexResult r = jcapex_decode(rx_buf, len, &pkt);
            if (r == JCAPEX_OK) {
                jcapex_link_feed(&link_stats, pkt.seq, pkt.boot);
                last_pkt = pkt;
                have_pkt = true;
                last_volts = pkt.volts / 100.0f;
                last_speed = pkt.speed / 100.0f;
                last_sats  = pkt.sats;
                last_flags = pkt.flags;
                last_quality = compute_quality(&pkt);
                emit_data_json(&pkt, false);
            } else {
                link_stats.rx_bad++;
                int idx = jcapex_reject_index(r);
                switch (idx) {
                    case JCAPEX_REJECT_BAD_LEN:     reject_bad_len++; break;
                    case JCAPEX_REJECT_BAD_MAGIC:   reject_bad_magic++; break;
                    case JCAPEX_REJECT_BAD_VERSION:
                        reject_bad_version++;
                        version_mismatch_seen++;
                        break;
                    case JCAPEX_REJECT_BAD_CRC:     reject_bad_crc++; break;
                }
#if RX_DEBUG_BANNERS
                Serial.printf("[RX] reject len=%u reason=%d\n", (unsigned)len, r);
#endif
            }
        }
    }
    // always re-arm (RX_DONE, CRC_ERR, TIMEOUT or header err all land here)
    radio_arm_rx();
}

// ---------------------------------------------------------------------------
// SIMULATION (test gateway + web without the car)
// ---------------------------------------------------------------------------

static void sim_tick(void) {
    if (!sim_mode) return;
    if (millis() - sim_last_ms < SIM_INTERVAL_MS) return;
    sim_last_ms = millis();

    static JCApexPacket p;
    memset(&p, 0, sizeof(p));
    p.seq = (uint16_t)sim_seq++;
    p.boot = 1;
    p.uptime_ms = millis();
    p.lat = (int32_t)sim_lat_x1e7;
    p.lng = (int32_t)sim_lng_x1e7;
    p.speed = 5500;                    // 55.00 mph demo
    p.fix_age = 2;                     // 100 ms
    p.hdop = 10;                       // 1.0
    p.sats = 9;
    p.volts = 5123;                    // 51.23 V
    p.vmin = 5110; p.vmax = 5135;
    p.raw_mv = 2778;
    p.cal_id = 1;
    p.flags = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_CALIBRATED;
    jcapex_encode(&p, rx_buf, sizeof(rx_buf));
    // reuse the real emit path for identical formatting
    JCApexPacket dec;
    jcapex_decode(rx_buf, JCAPEX_PACKET_SIZE, &dec);
    last_rssi = -65.0f; last_snr = 7.5f;
    have_pkt = true; last_pkt = dec;
    last_volts = dec.volts / 100.0f; last_speed = dec.speed / 100.0f;
    last_sats = dec.sats; last_flags = dec.flags;
    last_quality = compute_quality(&dec);
    emit_data_json(&dec, true);
}

// ---------------------------------------------------------------------------
// SERIAL COMMANDS
// ---------------------------------------------------------------------------

static void cmd_status(void) {
    Serial.println("===== JC-APEX RX STATUS =====");
    Serial.printf("uptime=%lums boot=%u reset=%s safe=%d\n",
                  (unsigned long)millis(), boot_count, reset_reason_str, safe_mode);
    Serial.printf("rx_ok=%lu rx_bad=%lu gaps=%lu loss=%.1f%% reboots=%lu reinits=%lu\n",
                  (unsigned long)link_stats.rx_ok, (unsigned long)link_stats.rx_bad,
                  (unsigned long)link_stats.gaps, jcapex_link_loss_pct(&link_stats),
                  (unsigned long)link_stats.rx_reboots, (unsigned long)radio_reinits);
    Serial.printf("rejects: len=%lu magic=%lu ver=%lu crc=%lu ver_mismatch=%lu\n",
                  (unsigned long)reject_bad_len, (unsigned long)reject_bad_magic,
                  (unsigned long)reject_bad_version, (unsigned long)reject_bad_crc,
                  (unsigned long)version_mismatch_seen);
    Serial.printf("last: V=%.2f spd=%.1f sats=%u rssi=%.1f snr=%.1f age=%lums flags=0x%02X q=%u\n",
                  last_volts, last_speed, last_sats, last_rssi, last_snr,
                  have_pkt ? (unsigned long)(millis() - last_packet_ms) : 0,
                  last_flags, last_quality);
    Serial.printf("sim=%d\n", sim_mode);
    Serial.println("================================");
}

static void handle_command(char* line) {
    while (*line == ' ' || *line == '\t') line++;
    char* end = line + strlen(line);
    while (end > line && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
    if (!*line) return;

    if (!strcasecmp(line, "STATUS")) { cmd_status(); return; }
    if (!strcasecmp(line, "SIM")) {
        sim_mode = true; sim_last_ms = 0;
        Serial.println("[SIM] ON - emitting fake telemetry (marked sim:true)");
        return;
    }
    if (!strcasecmp(line, "SIM_OFF")) {
        sim_mode = false;
        Serial.println("[SIM] OFF");
        return;
    }
    if (!strcasecmp(line, "REBOOT")) { Serial.println("[CMD] rebooting"); delay(50); ESP.restart(); }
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
            cmd_len = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// OLED
// ---------------------------------------------------------------------------

static void oled_draw(void) {
    display.clear();
    display.setFont(ArialMT_Plain_10);
    char line[26];
    uint32_t age = have_pkt ? (millis() - last_packet_ms) : 0xFFFFFFFFUL;
    bool link_lost = !have_pkt || age > LINK_LOST_AGE_MS;

    if (link_lost) {
        display.setFont(ArialMT_Plain_16);
        display.drawString(0, 8, "SIGNAL LOST");
        display.setFont(ArialMT_Plain_10);
        snprintf(line, sizeof(line), "age %lus", (unsigned long)(age / 1000));
        display.drawString(0, 30, line);
        snprintf(line, sizeof(line), "ok=%lu bad=%lu", (unsigned long)link_stats.rx_ok, (unsigned long)link_stats.rx_bad);
        display.drawString(0, 42, line);
    } else {
        // big RSSI
        display.setFont(ArialMT_Plain_24);
        snprintf(line, sizeof(line), "%.0f", last_rssi);
        display.drawString(0, 0, line);
        display.setFont(ArialMT_Plain_10);
        snprintf(line, sizeof(line), "dBm  snr %.1f", last_snr);
        display.drawString(0, 26, line);
        snprintf(line, sizeof(line), "age %lums loss %.1f%%", (unsigned long)age, jcapex_link_loss_pct(&link_stats));
        display.drawString(0, 38, line);
        snprintf(line, sizeof(line), "%.1fV %.0fmph %us", last_volts, last_speed, last_sats);
        display.drawString(0, 50, line);
    }

    // warnings
    char warn[40] = "";
    if (have_pkt && (last_flags & JCAPEX_FLAG_VOLT_CLIPPED)) strcat(warn, "CLIP ");
    if (have_pkt && (last_flags & JCAPEX_FLAG_GPS_STALE))   strcat(warn, "GPS-STALE ");
    if (have_pkt && (last_flags & JCAPEX_FLAG_SAFE_MODE))   strcat(warn, "SAFE ");
    if (version_mismatch_seen) strcat(warn, "VER! ");
    if (warn[0]) display.drawString(0, 56, warn);

    display.display();
}

// ---------------------------------------------------------------------------
// BOOT COUNTER / SAFE MODE
// ---------------------------------------------------------------------------

static void boot_counter_update(void) {
    uint8_t abnormal = prefs.getUChar(NVS_KEY_ABNORMAL_RESETS, 0);
    if (reset_reason == ESP_RST_POWERON || reset_reason == ESP_RST_DEEPSLEEP) {
        abnormal = 0;
    } else if (abnormal < 250) {
        abnormal++;
    }
    prefs.putUChar(NVS_KEY_ABNORMAL_RESETS, abnormal);
    if (abnormal >= 5) {
        safe_mode = true;
        Serial.printf("[SAFE] %d abnormal resets -> SAFE MODE\n", abnormal);
    }
    boot_count = prefs.getUShort(NVS_KEY_BOOT_COUNT, 0);
    boot_count++;
    if (boot_count == 0) boot_count = 1;
    prefs.putUShort(NVS_KEY_BOOT_COUNT, boot_count);
}

// ---------------------------------------------------------------------------
// SETUP / LOOP
// ---------------------------------------------------------------------------

void setup() {
    heltec_setup();
    reset_reason = esp_reset_reason();
    reset_reason_str = reset_reason_name(reset_reason);

    Serial.println();
    Serial.println("==============================================");
    Serial.println(" JC-APEX RX v3.0 (frozen hardware)");
    Serial.printf(" reset=%s\n", reset_reason_str);

    prefs.begin(NVS_NAMESPACE, false);
    boot_counter_update();
    jcapex_link_init(&link_stats);

    enableLoopWDT();

    Serial.println("[RADIO] initializing SX1262 (RX)...");
    if (!radio_reinit()) {
        display.clear();
        display.setFont(ArialMT_Plain_16);
        display.drawString(0, 0, "RADIO INIT FAIL");
        display.setFont(ArialMT_Plain_10);
        display.drawString(0, 24, "rebooting...");
        display.display();
        delay(RADIO_REBOOT_DELAY_MS);
        ESP.restart();
    }
    radio_arm_rx();

    float at_ms = jcapex_airtime_ms(LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
                                    LORA_CODING_RATE, LORA_PREAMBLE_LEN,
                                    JCAPEX_PACKET_SIZE);
    Serial.printf("[RF] RX armed, packet %dB airtime ~%.1fms\n",
                  JCAPEX_PACKET_SIZE, at_ms);
    Serial.println("RX ready. Commands: STATUS SIM SIM_OFF REBOOT");
}

void loop() {
    heltec_loop();
    feedLoopWDT();

    serial_rx_service();

    if (dio1_flag) {
        handle_rx_event();
    }

    // self-heal: never had a link and no radio activity for a long time
    if (link_stats.rx_ok == 0 && (millis() - radio_init_ms) > RX_NOLINK_REINIT_MS) {
        Serial.println("[RX] no link ever + no activity - re-init radio");
        radio_reinit();
        radio_arm_rx();
    }

    sim_tick();

    static uint32_t last_hb = 0;
    if (millis() - last_hb >= HEARTBEAT_INTERVAL_MS) {
        last_hb = millis();
        emit_heartbeat();
    }

    if (millis() - oled_last_update >= OLED_UPDATE_INTERVAL_MS) {
        oled_last_update = millis();
        oled_draw();
    }

    delay(1);
}
