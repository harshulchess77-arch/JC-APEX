/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY SYSTEM — SHARED PROTOCOL & MATH ENGINE (v3.1)
 * ============================================================================
 * Repository : https://github.com/harshulchess77-arch/JC-APEX
 * Target MCUs: Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Interface  : 915.0 MHz LoRa RF Binary Packet (Packed, Little-Endian)
 * ============================================================================
 * 
 * PACKET TIERS & AIRTIME (Semtech SX1262 Standard):
 * ----------------------------------------------------------------------------
 * 1. Compact Packet (v3.0): 40 BYTES -> Airtime = 82.2 ms at SF7 (Duty = 41.1% @ 5Hz)
 * 2. Full Traceability Packet (v3.1): 80 BYTES -> Airtime = 140.3 ms at SF7 (Duty = 42.1% @ 3Hz)
 * 
 * Both wire formats are auto-detected by receiver length and share the same
 * CRC16-CCITT algorithm and header magic ('J', 'C').
 * ============================================================================
 */

#ifndef JCAPEX_PROTOCOL_H
#define JCAPEX_PROTOCOL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 1. PROTOCOL CONSTANTS & VERSIONS
// ============================================================================

#define JCAPEX_MAGIC_BYTE0          0x4A  // 'J'
#define JCAPEX_MAGIC_BYTE1          0x43  // 'C'
#define JCAPEX_PROTOCOL_VERSION     0x03  // v3.0 / v3.1
#define JCAPEX_SAMPLING_CFG_VERSION 0x01  // Locked sampling schedule version

#define JCAPEX_PACKET_COMPACT_SIZE  40    // 40 bytes (standard)
#define JCAPEX_PACKET_TRACE_SIZE    80    // 80 bytes (traceability & race analytics)

#define JCAPEX_CRC_INIT             0xFFFF
#define JCAPEX_CRC_POLY             0x1021 // CRC16-CCITT polynomial (X^16 + X^12 + X^5 + 1)

#define JCAPEX_MAX_CAL_POINTS       8

// Status Flags Bitmask (uint16_t)
#define JCAPEX_FLAG_GPS_VALID       (1u << 0)  // Valid 2D/3D fix within 5s freshness window
#define JCAPEX_FLAG_VOLT_CLIPPED    (1u << 1)  // ADC reading > 2.90V (potential saturation)
#define JCAPEX_FLAG_CURR_SATURATED  (1u << 2)  // Current exceeded sensor or clamp limit
#define JCAPEX_FLAG_ZERO_VALID      (1u << 3)  // Current sensor zeroed against verified baseline
#define JCAPEX_FLAG_HALL_VALID      (1u << 4)  // Hall sensor receiving clean pulses
#define JCAPEX_FLAG_LOW_VOLTAGE     (1u << 5)  // Pack voltage below alarm threshold (<42.0V)
#define JCAPEX_FLAG_REGEN_ACTIVE    (1u << 6)  // Current polarity is negative (regeneration)
#define JCAPEX_FLAG_SENSOR_FAULT    (1u << 7)  // Generic sensor anomaly or disconnected divider
#define JCAPEX_FLAG_SAFE_MODE       (1u << 8)  // Boot-loop protection active (Safe Mode)
#define JCAPEX_FLAG_CAL_ACTIVE      (1u << 9)  // Multi-point calibration table active
#define JCAPEX_FLAG_WHEEL_SLIP      (1u << 10) // Hall and GPS speed disagree beyond slip threshold
#define JCAPEX_FLAG_SOC_DRIFT       (1u << 11) // Voltage-derived SoC and Coulomb counting diverge

// ============================================================================
// 2. MULTI-POINT CALIBRATION TABLE STRUCTS
// ============================================================================

#pragma pack(push, 1)
typedef struct {
    float raw_mv;    // Measured pin/sensor millivolts
    float true_val;  // True reference physical quantity (Volts or Amps)
} JCApexCalPoint;

typedef struct {
    uint8_t        point_count;         // Number of valid points (2..8)
    uint8_t        version;             // Table schema/calibration version
    uint8_t        sampling_cfg_ver;    // Required sampling configuration version
    uint8_t        reserved;
    JCApexCalPoint points[JCAPEX_MAX_CAL_POINTS];
    uint16_t       crc16;               // CRC16 over table bytes prior to crc16
} JCApexCalTable;

// ============================================================================
// 3. PACKED WIRE FORMATS
// ============================================================================

// COMPACT PACKET (40 BYTES, LITTLE-ENDIAN)
typedef struct {
    uint8_t  magic[2];       // [0..1]   0x4A, 0x43 ('J', 'C')
    uint8_t  version;        // [2]      Protocol version (0x03)
    uint16_t seq;            // [3..4]   Packet sequence counter (0..65535)
    uint16_t boot_count;     // [5..6]   Transmitter NVS boot/brownout counter
    uint32_t uptime_ms;      // [7..10]  Transmitter millis() uptime
    uint32_t gps_utc_time;   // [11..14] GPS UTC time as HHMMSScc (e.g. 14301550)
    int32_t  lat;            // [15..18] Latitude in 1e-7 deg
    int32_t  lng;            // [19..22] Longitude in 1e-7 deg
    uint16_t gps_speed;      // [23..24] GPS Ground Speed in 0.01 mph
    uint16_t hall_speed;     // [25..26] Hall Wheel Speed in 0.01 mph
    uint16_t volts;          // [27..28] Pack Voltage in 0.01 V
    int16_t  amps;           // [29..30] Pack Current in 0.01 A (signed)
    uint16_t watts;          // [31..32] Electrical Power in 0.1 W
    uint16_t wh;             // [33..34] Cumulative Energy in 0.1 Wh
    uint8_t  sats;           // [35]     GPS Satellites tracked
    uint8_t  hdop;           // [36]     GPS Horizontal Dilution of Precision in 0.1 units
    uint8_t  status_flags;   // [37]     Status bitmask (low 8 bits)
    uint16_t crc16;          // [38..39] CRC16-CCITT across bytes 0..37
} JCApexCompactPacket;

// FULL TRACEABILITY PACKET (80 BYTES, LITTLE-ENDIAN)
typedef struct {
    uint8_t  magic[2];       // [0..1]   0x4A, 0x43 ('J', 'C')
    uint8_t  version;        // [2]      Protocol version (0x03)
    uint16_t seq;            // [3..4]   Packet sequence counter
    uint16_t boot_count;     // [5..6]   Transmitter NVS boot counter
    uint32_t uptime_ms;      // [7..10]  Transmitter millis()
    uint32_t t_start_us;     // [11..14] Sample window start microsecond timestamp
    uint32_t t_end_us;       // [15..18] Sample window end microsecond timestamp
    uint16_t raw_v_mv;       // [19..20] Raw mean battery pin millivolts
    uint16_t raw_i_mv;       // [21..22] Raw mean current sensor pin millivolts
    uint16_t sample_count;   // [23..24] High-rate ADC samples taken in this window
    uint8_t  cal_version;    // [25]     Calibration table version ID
    uint8_t  sampling_cfg;   // [26]     Sampling configuration version ID
    uint16_t zero_offset_mv; // [27..28] Zero baseline offset in effect (pin mV)
    int32_t  lat;            // [29..32] Latitude in 1e-7 deg
    int32_t  lng;            // [33..36] Longitude in 1e-7 deg
    uint16_t gps_speed;      // [37..38] GPS speed in 0.01 mph
    uint16_t hall_speed;     // [39..40] Hall speed in 0.01 mph
    uint16_t fused_speed;    // [41..42] Kalman/alpha-beta fused speed in 0.01 mph
    uint8_t  speed_sigma;    // [43]     Speed uncertainty 1-sigma in 0.1 mph
    uint16_t volts;          // [44..45] Calibrated pack voltage in 0.01 V
    uint16_t v_min;          // [46..47] Minimum pack voltage in window (0.01 V)
    uint16_t v_max;          // [48..49] Maximum pack voltage in window (0.01 V)
    int16_t  amps;           // [50..51] Calibrated signed current in 0.01 A
    int16_t  i_peak;         // [52..53] Peak transient current in window in 0.01 A
    uint16_t i_rms;          // [54..55] Current RMS in window in 0.01 A
    int16_t  watts;          // [56..57] Electrical power in 0.1 W
    uint32_t wh_total;       // [58..61] Cumulative energy in 0.1 Wh (total, never delta)
    uint32_t ah_total;       // [62..65] Cumulative charge in 0.001 Ah (total, never delta)
    uint32_t odo_pulses;     // [66..69] Cumulative raw Hall wheel pulse counter
    uint32_t odo_meters;     // [70..73] Cumulative distance in 0.1 meters
    uint8_t  sats;           // [74]     GPS Satellites
    uint8_t  hdop;           // [75]     GPS HDOP in 0.1 units
    int8_t   temp_c;         // [76]     ESP32 internal die temperature in deg C
    uint8_t  quality_score;  // [77]     Data Quality Score (0..100)
    uint16_t status_flags;   // [78..79] Status flags bitmask (16 bits)
    uint16_t crc16;          // [80..81] CRC16-CCITT across bytes 0..79
} JCApexTracePacket;
#pragma pack(pop)

// Compile-time assertions of wire sizes
#if defined(__cplusplus)
static_assert(sizeof(JCApexCompactPacket) == JCAPEX_PACKET_COMPACT_SIZE, "Compact wire size must be 40 bytes");
static_assert(sizeof(JCApexTracePacket) == 82, "Trace wire size must be 82 bytes");
#endif

// Backward compatibility alias:
typedef JCApexCompactPacket JCApexPacket;
#define JCAPEX_PACKET_SIZE  JCAPEX_PACKET_COMPACT_SIZE

// ============================================================================
// 4. UNIFIED ENGINEERING TELEMETRY DATA STRUCTURE
// ============================================================================

typedef struct {
    uint16_t seq;
    uint16_t boot_count;
    uint32_t uptime_ms;
    uint32_t t_start_us;
    uint32_t t_end_us;
    uint32_t gps_utc_time;

    // Raw trace fields
    float    raw_v_mv;
    float    raw_i_mv;
    uint16_t sample_count;
    uint8_t  cal_version;
    uint8_t  sampling_cfg;
    float    zero_offset_mv;

    // Kinematics & Coordinates
    double   lat;
    double   lng;
    float    gps_speed_mph;
    float    hall_speed_mph;
    float    fused_speed_mph;
    float    speed_sigma_mph;

    // Electricals
    float    volts;
    float    v_min;
    float    v_max;
    float    amps;
    float    i_peak;
    float    i_rms;
    float    watts;

    // Cumulative Accumulators (Strictly Totals, NEVER Deltas)
    double   wh_total;
    double   ah_total;
    uint32_t odo_pulses;
    double   odo_meters;
    uint32_t energy_windows;

    // Diagnostics & Health
    float    soc_pct;
    float    r_int_mohm;
    uint8_t  sats;
    float    hdop;
    int8_t   temp_c;
    uint8_t  quality_score;
    uint16_t status_flags;

    // Receiver RF Metrics
    int16_t  rssi;
    float    snr;
} JCApexTelemetry;

typedef enum {
    JCAPEX_DECODE_OK              =  0,
    JCAPEX_DECODE_ERR_NULL_BUF    = -1,
    JCAPEX_DECODE_ERR_BAD_LEN     = -2,
    JCAPEX_DECODE_ERR_BAD_MAGIC   = -3,
    JCAPEX_DECODE_ERR_BAD_VERSION = -4,
    JCAPEX_DECODE_ERR_BAD_CRC     = -5,
} JCApexDecodeResult;

// ============================================================================
// 5. CRC16-CCITT UTILITIES
// ============================================================================

static inline uint16_t jcapex_crc16_update(uint16_t crc, uint8_t byte) {
    crc ^= (uint16_t)byte << 8;
    for (uint8_t i = 0; i < 8; i++) {
        if (crc & 0x8000) {
            crc = (crc << 1) ^ JCAPEX_CRC_POLY;
        } else {
            crc = crc << 1;
        }
    }
    return crc;
}

static inline uint16_t jcapex_compute_crc16(const uint8_t* data, size_t length) {
    uint16_t crc = JCAPEX_CRC_INIT;
    for (size_t i = 0; i < length; i++) {
        crc = jcapex_crc16_update(crc, data[i]);
    }
    return crc;
}

// ============================================================================
// 6. PIECEWISE LINEAR CALIBRATION INTERPOLATION
// ============================================================================

/**
 * Validates calibration table CRC.
 */
static inline bool jcapex_validate_cal_table(const JCApexCalTable* table) {
    if (!table || table->point_count < 2 || table->point_count > JCAPEX_MAX_CAL_POINTS) {
        return false;
    }
    if (table->sampling_cfg_ver != JCAPEX_SAMPLING_CFG_VERSION) {
        return false;
    }
    size_t crc_payload = offsetof(JCApexCalTable, crc16);
    uint16_t calc_crc = jcapex_compute_crc16((const uint8_t*)table, crc_payload);
    return (calc_crc == table->crc16);
}

/**
 * Piecewise linear interpolation and bounded extrapolation.
 */
static inline float jcapex_interpolate_cal(const JCApexCalTable* table, float raw_mv, float default_slope) {
    if (!table || !jcapex_validate_cal_table(table)) {
        return raw_mv * default_slope;
    }

    uint8_t n = table->point_count;

    // Extrapolation below first point: use slope of first interval
    if (raw_mv <= table->points[0].raw_mv) {
        float dx = table->points[1].raw_mv - table->points[0].raw_mv;
        if (fabsf(dx) < 1e-4f) return table->points[0].true_val;
        float slope = (table->points[1].true_val - table->points[0].true_val) / dx;
        return table->points[0].true_val + slope * (raw_mv - table->points[0].raw_mv);
    }

    // Extrapolation above last point: use slope of last interval
    if (raw_mv >= table->points[n - 1].raw_mv) {
        float dx = table->points[n - 1].raw_mv - table->points[n - 2].raw_mv;
        if (fabsf(dx) < 1e-4f) return table->points[n - 1].true_val;
        float slope = (table->points[n - 1].true_val - table->points[n - 2].true_val) / dx;
        return table->points[n - 1].true_val + slope * (raw_mv - table->points[n - 1].raw_mv);
    }

    // Interior piecewise interpolation
    for (uint8_t i = 0; i < n - 1; i++) {
        if (raw_mv >= table->points[i].raw_mv && raw_mv <= table->points[i + 1].raw_mv) {
            float dx = table->points[i + 1].raw_mv - table->points[i].raw_mv;
            if (fabsf(dx) < 1e-4f) return table->points[i].true_val;
            float slope = (table->points[i + 1].true_val - table->points[i].true_val) / dx;
            return table->points[i].true_val + slope * (raw_mv - table->points[i].raw_mv);
        }
    }

    return raw_mv * default_slope;
}

// ============================================================================
// 7. ENCODE FUNCTIONS (COMPACT & TRACE)
// ============================================================================

static inline size_t jcapex_pack_compact(const JCApexTelemetry* telem, uint8_t* out_buffer, size_t max_len) {
    if (!telem || !out_buffer || max_len < sizeof(JCApexCompactPacket)) {
        return 0;
    }

    JCApexCompactPacket pkt;
    memset(&pkt, 0, sizeof(pkt));

    pkt.magic[0]     = JCAPEX_MAGIC_BYTE0;
    pkt.magic[1]     = JCAPEX_MAGIC_BYTE1;
    pkt.version      = JCAPEX_PROTOCOL_VERSION;
    pkt.seq          = telem->seq;
    pkt.boot_count   = telem->boot_count;
    pkt.uptime_ms    = telem->uptime_ms;
    pkt.gps_utc_time = telem->gps_utc_time;

    double lat = (telem->lat < -90.0) ? -90.0 : ((telem->lat > 90.0) ? 90.0 : telem->lat);
    pkt.lat = (int32_t)round(lat * 1e7);

    double lng = (telem->lng < -180.0) ? -180.0 : ((telem->lng > 180.0) ? 180.0 : telem->lng);
    pkt.lng = (int32_t)round(lng * 1e7);

    float g_spd = (telem->gps_speed_mph < 0.0f) ? 0.0f : ((telem->gps_speed_mph > 655.35f) ? 655.35f : telem->gps_speed_mph);
    pkt.gps_speed = (uint16_t)roundf(g_spd * 100.0f);

    float h_spd = (telem->hall_speed_mph < 0.0f) ? 0.0f : ((telem->hall_speed_mph > 655.35f) ? 655.35f : telem->hall_speed_mph);
    pkt.hall_speed = (uint16_t)roundf(h_spd * 100.0f);

    float v = (telem->volts < 0.0f) ? 0.0f : ((telem->volts > 655.35f) ? 655.35f : telem->volts);
    pkt.volts = (uint16_t)roundf(v * 100.0f);

    float a = (telem->amps < -327.68f) ? -327.68f : ((telem->amps > 327.67f) ? 327.67f : telem->amps);
    pkt.amps = (int16_t)roundf(a * 100.0f);

    float w = (telem->watts < 0.0f) ? 0.0f : ((telem->watts > 6553.5f) ? 6553.5f : telem->watts);
    pkt.watts = (uint16_t)roundf(w * 10.0f);

    float energy = (float)((telem->wh_total < 0.0) ? 0.0 : ((telem->wh_total > 6553.5) ? 6553.5 : telem->wh_total));
    pkt.wh = (uint16_t)roundf(energy * 10.0f);

    pkt.sats = telem->sats;
    float hd = (telem->hdop < 0.0f) ? 0.0f : ((telem->hdop > 25.5f) ? 25.5f : telem->hdop);
    pkt.hdop = (uint8_t)roundf(hd * 10.0f);

    pkt.status_flags = (uint8_t)(telem->status_flags & 0xFF);

    size_t crc_payload_len = offsetof(JCApexCompactPacket, crc16);
    pkt.crc16 = jcapex_compute_crc16((const uint8_t*)&pkt, crc_payload_len);

    memcpy(out_buffer, &pkt, sizeof(pkt));
    return sizeof(pkt);
}

static inline size_t jcapex_pack_trace(const JCApexTelemetry* telem, uint8_t* out_buffer, size_t max_len) {
    if (!telem || !out_buffer || max_len < sizeof(JCApexTracePacket)) {
        return 0;
    }

    JCApexTracePacket pkt;
    memset(&pkt, 0, sizeof(pkt));

    pkt.magic[0]       = JCAPEX_MAGIC_BYTE0;
    pkt.magic[1]       = JCAPEX_MAGIC_BYTE1;
    pkt.version        = JCAPEX_PROTOCOL_VERSION;
    pkt.seq            = telem->seq;
    pkt.boot_count     = telem->boot_count;
    pkt.uptime_ms      = telem->uptime_ms;
    pkt.t_start_us     = telem->t_start_us;
    pkt.t_end_us       = telem->t_end_us;

    pkt.raw_v_mv       = (uint16_t)roundf(telem->raw_v_mv);
    pkt.raw_i_mv       = (uint16_t)roundf(telem->raw_i_mv);
    pkt.sample_count   = telem->sample_count;
    pkt.cal_version    = telem->cal_version;
    pkt.sampling_cfg   = telem->sampling_cfg;
    pkt.zero_offset_mv = (uint16_t)roundf(telem->zero_offset_mv);

    double lat = (telem->lat < -90.0) ? -90.0 : ((telem->lat > 90.0) ? 90.0 : telem->lat);
    pkt.lat = (int32_t)round(lat * 1e7);

    double lng = (telem->lng < -180.0) ? -180.0 : ((telem->lng > 180.0) ? 180.0 : telem->lng);
    pkt.lng = (int32_t)round(lng * 1e7);

    pkt.gps_speed      = (uint16_t)roundf(telem->gps_speed_mph * 100.0f);
    pkt.hall_speed     = (uint16_t)roundf(telem->hall_speed_mph * 100.0f);
    pkt.fused_speed    = (uint16_t)roundf(telem->fused_speed_mph * 100.0f);
    pkt.speed_sigma    = (uint8_t)roundf(telem->speed_sigma_mph * 10.0f);

    pkt.volts          = (uint16_t)roundf(telem->volts * 100.0f);
    pkt.v_min          = (uint16_t)roundf(telem->v_min * 100.0f);
    pkt.v_max          = (uint16_t)roundf(telem->v_max * 100.0f);
    pkt.amps           = (int16_t)roundf(telem->amps * 100.0f);
    pkt.i_peak         = (int16_t)roundf(telem->i_peak * 100.0f);
    pkt.i_rms          = (uint16_t)roundf(telem->i_rms * 100.0f);
    pkt.watts          = (int16_t)roundf(telem->watts * 10.0f);

    pkt.wh_total       = (uint32_t)round(telem->wh_total * 10.0);
    pkt.ah_total       = (uint32_t)round(telem->ah_total * 1000.0);
    pkt.odo_pulses     = telem->odo_pulses;
    pkt.odo_meters     = (uint32_t)round(telem->odo_meters * 10.0);

    pkt.sats           = telem->sats;
    pkt.hdop           = (uint8_t)roundf(telem->hdop * 10.0f);
    pkt.temp_c         = telem->temp_c;
    pkt.quality_score  = telem->quality_score;
    pkt.status_flags   = telem->status_flags;

    size_t crc_payload_len = offsetof(JCApexTracePacket, crc16);
    pkt.crc16 = jcapex_compute_crc16((const uint8_t*)&pkt, crc_payload_len);

    memcpy(out_buffer, &pkt, sizeof(pkt));
    return sizeof(pkt);
}

// Default pack is compact for backwards compatibility with earlier tests:
static inline size_t jcapex_pack(const JCApexTelemetry* telem, uint8_t* out_buffer, size_t max_len) {
    return jcapex_pack_compact(telem, out_buffer, max_len);
}

// ============================================================================
// 8. UNIFIED DECODE FUNCTION (AUTO-DETECTS COMPACT VS TRACE BY LENGTH)
// ============================================================================

static inline JCApexDecodeResult jcapex_unpack(const uint8_t* buffer, size_t length, JCApexTelemetry* out_telem) {
    if (!buffer || !out_telem) {
        return JCAPEX_DECODE_ERR_NULL_BUF;
    }

    if (length == sizeof(JCApexCompactPacket)) {
        const JCApexCompactPacket* pkt = (const JCApexCompactPacket*)buffer;
        if (pkt->magic[0] != JCAPEX_MAGIC_BYTE0 || pkt->magic[1] != JCAPEX_MAGIC_BYTE1) {
            return JCAPEX_DECODE_ERR_BAD_MAGIC;
        }
        if (pkt->version != JCAPEX_PROTOCOL_VERSION) {
            return JCAPEX_DECODE_ERR_BAD_VERSION;
        }
        size_t crc_len = offsetof(JCApexCompactPacket, crc16);
        if (jcapex_compute_crc16(buffer, crc_len) != pkt->crc16) {
            return JCAPEX_DECODE_ERR_BAD_CRC;
        }

        memset(out_telem, 0, sizeof(JCApexTelemetry));
        out_telem->seq             = pkt->seq;
        out_telem->boot_count      = pkt->boot_count;
        out_telem->uptime_ms       = pkt->uptime_ms;
        out_telem->gps_utc_time    = pkt->gps_utc_time;
        out_telem->lat             = (double)pkt->lat / 1e7;
        out_telem->lng             = (double)pkt->lng / 1e7;
        out_telem->gps_speed_mph   = (float)pkt->gps_speed / 100.0f;
        out_telem->hall_speed_mph  = (float)pkt->hall_speed / 100.0f;
        out_telem->fused_speed_mph = out_telem->hall_speed_mph;
        out_telem->volts           = (float)pkt->volts / 100.0f;
        out_telem->v_min           = out_telem->volts;
        out_telem->v_max           = out_telem->volts;
        out_telem->amps            = (float)pkt->amps / 100.0f;
        out_telem->i_peak          = out_telem->amps;
        out_telem->i_rms           = fabsf(out_telem->amps);
        out_telem->watts           = (float)pkt->watts / 10.0f;
        out_telem->wh_total        = (double)pkt->wh / 10.0;
        out_telem->sats            = pkt->sats;
        out_telem->hdop            = (float)pkt->hdop / 10.0f;
        out_telem->status_flags    = pkt->status_flags;
        out_telem->quality_score   = 85;
        return JCAPEX_DECODE_OK;

    } else if (length == sizeof(JCApexTracePacket)) {
        const JCApexTracePacket* pkt = (const JCApexTracePacket*)buffer;
        if (pkt->magic[0] != JCAPEX_MAGIC_BYTE0 || pkt->magic[1] != JCAPEX_MAGIC_BYTE1) {
            return JCAPEX_DECODE_ERR_BAD_MAGIC;
        }
        if (pkt->version != JCAPEX_PROTOCOL_VERSION) {
            return JCAPEX_DECODE_ERR_BAD_VERSION;
        }
        size_t crc_len = offsetof(JCApexTracePacket, crc16);
        if (jcapex_compute_crc16(buffer, crc_len) != pkt->crc16) {
            return JCAPEX_DECODE_ERR_BAD_CRC;
        }

        memset(out_telem, 0, sizeof(JCApexTelemetry));
        out_telem->seq             = pkt->seq;
        out_telem->boot_count      = pkt->boot_count;
        out_telem->uptime_ms       = pkt->uptime_ms;
        out_telem->t_start_us      = pkt->t_start_us;
        out_telem->t_end_us        = pkt->t_end_us;
        out_telem->raw_v_mv        = (float)pkt->raw_v_mv;
        out_telem->raw_i_mv        = (float)pkt->raw_i_mv;
        out_telem->sample_count    = pkt->sample_count;
        out_telem->cal_version     = pkt->cal_version;
        out_telem->sampling_cfg    = pkt->sampling_cfg;
        out_telem->zero_offset_mv  = (float)pkt->zero_offset_mv;

        out_telem->lat             = (double)pkt->lat / 1e7;
        out_telem->lng             = (double)pkt->lng / 1e7;
        out_telem->gps_speed_mph   = (float)pkt->gps_speed / 100.0f;
        out_telem->hall_speed_mph  = (float)pkt->hall_speed / 100.0f;
        out_telem->fused_speed_mph = (float)pkt->fused_speed / 100.0f;
        out_telem->speed_sigma_mph = (float)pkt->speed_sigma / 10.0f;

        out_telem->volts           = (float)pkt->volts / 100.0f;
        out_telem->v_min           = (float)pkt->v_min / 100.0f;
        out_telem->v_max           = (float)pkt->v_max / 100.0f;
        out_telem->amps            = (float)pkt->amps / 100.0f;
        out_telem->i_peak          = (float)pkt->i_peak / 100.0f;
        out_telem->i_rms           = (float)pkt->i_rms / 100.0f;
        out_telem->watts           = (float)pkt->watts / 10.0f;

        out_telem->wh_total        = (double)pkt->wh_total / 10.0;
        out_telem->ah_total        = (double)pkt->ah_total / 1000.0;
        out_telem->odo_pulses      = pkt->odo_pulses;
        out_telem->odo_meters      = (double)pkt->odo_meters / 10.0;

        out_telem->sats            = pkt->sats;
        out_telem->hdop            = (float)pkt->hdop / 10.0f;
        out_telem->temp_c          = pkt->temp_c;
        out_telem->quality_score   = pkt->quality_score;
        out_telem->status_flags    = pkt->status_flags;
        return JCAPEX_DECODE_OK;
    }

    return JCAPEX_DECODE_ERR_BAD_LEN;
}

#ifdef __cplusplus
}
#endif

#endif // JCAPEX_PROTOCOL_H
