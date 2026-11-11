/**
 * ============================================================================
 * JC-APEX TELEMETRY — SHARED BINARY PROTOCOL & CALIBRATION MATH (v1.0-frozen)
 * ============================================================================
 * Target MCUs : Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * RF Link     : 905.2 MHz | BW 250 kHz | SF9 | CR 4/7 | Sync 0x12
 * Packet      : 40 bytes, packed, little-endian (ESP32-S3 is little-endian;
 *               the host tools assume LE as well)
 *
 * This header is shared by transmitter, receiver and the host-side g++ tests.
 * It has NO Arduino or RadioLib dependencies so it compiles on the host.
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
// 1. PROTOCOL CONSTANTS
// ============================================================================

#define JCAPEX_MAGIC0            0x4A   // 'J'
#define JCAPEX_MAGIC1            0x43   // 'C'
#define JCAPEX_PROTOCOL_VERSION  0x01   // frozen-hardware protocol v1
#define JCAPEX_PACKET_SIZE       40

#define JCAPEX_CRC_INIT          0xFFFF
#define JCAPEX_CRC_POLY          0x1021  // CRC16-CCITT

#define JCAPEX_MAX_CAL_POINTS    8

// Calibration table format versions
#define JCAPEX_CAL_TABLE_VERSION      0x01
#define JCAPEX_CAL_SAMPLING_CFG_VER   0x01  // bump if ADC sampling changes

// Legacy voltage calibration (director baseline formula, kept as default):
//   volts = raw_pack_volts * 1.083333 - 0.425
// where raw_pack_volts = pin_volts * (820k + 47k) / 47k
#define JCAPEX_LEGACY_SLOPE       1.083333f
#define JCAPEX_LEGACY_OFFSET      0.425f
#define JCAPEX_DIVIDER_RATIO      ((820000.0f + 47000.0f) / 47000.0f) // 18.4468085

// ADC clipping: GPIO19 has no cap and ~44k source impedance; at 11 dB the
// SX1262-less SAR ADC saturates near 3.1 V. Pin voltage above ~2.9 V means
// the reading may already be compressed by the ADC nonlinearity/saturation.
#define JCAPEX_CLIP_PIN_MV        2900

// Status flag bits (uint8_t in packet, uint16_t in telemetry struct)
#define JCAPEX_FLAG_GPS_VALID     (1u << 0)  // fresh fix (< 2 s) with enough sats
#define JCAPEX_FLAG_GPS_STALE     (1u << 1)  // last known fix is old / degraded
#define JCAPEX_FLAG_VOLT_CLIPPED  (1u << 2)  // pin voltage above clip threshold
#define JCAPEX_FLAG_ADC_FAULT     (1u << 3)  // analogRead returned an error
#define JCAPEX_FLAG_CALIBRATED    (1u << 4)  // multi-point cal table active
#define JCAPEX_FLAG_LOW_VOLTAGE   (1u << 5)  // pack below low-voltage threshold
#define JCAPEX_FLAG_SAFE_MODE     (1u << 6)  // boot-loop safe mode active
#define JCAPEX_FLAG_SIM           (1u << 7)  // (receiver-side use) simulated data

// ============================================================================
// 2. WIRE PACKET (40 BYTES, LITTLE-ENDIAN, PACKED)
// ============================================================================
//
//  off  size  field
//   0     2   magic 'J','C'
//   2     1   version (0x01)
//   3     2   seq            packet sequence (wraps at 65536)
//   5     2   boot           transmitter boot counter (wraps at 65536)
//   7     4   uptime_ms      transmitter millis()
//  11     4   gps_utc        GPS UTC time HHMMSScc (0 if invalid)
//  15     4   lat            latitude  * 1e7  (deg, int32)
//  19     4   lng            longitude * 1e7  (deg, int32)
//  23     2   speed          GPS ground speed * 100 (0.01 mph)
//  25     1   fix_age        GPS fix age in 50 ms units (0..255 -> 12.75 s)
//  26     1   hdop           GPS HDOP * 10    (0.1 units)
//  27     1   sats           satellites used in fix
//  28     2   volts          window-mean calibrated pack volts * 100 (0.01 V)
//  30     2   vmin           window min pack volts * 100
//  32     2   vmax           window max pack volts * 100
//  34     2   raw_mv         raw mean pin millivolts (for post-race re-cal)
//  36     1   cal_id         calibration table id/version in use
//  37     1   flags          JCAPEX_FLAG_* bitmask
//  38     2   crc16          CRC16-CCITT over bytes 0..37
//
#pragma pack(push, 1)
typedef struct {
    uint8_t  magic[2];      // 0..1
    uint8_t  version;       // 2
    uint16_t seq;           // 3..4
    uint16_t boot;          // 5..6
    uint32_t uptime_ms;     // 7..10
    uint32_t gps_utc;       // 11..14
    int32_t  lat;           // 15..18
    int32_t  lng;           // 19..22
    uint16_t speed;         // 23..24  0.01 mph
    uint8_t  fix_age;       // 25      50 ms units
    uint8_t  hdop;          // 26      0.1 units
    uint8_t  sats;          // 27
    uint16_t volts;         // 28..29  0.01 V
    uint16_t vmin;          // 30..31  0.01 V
    uint16_t vmax;          // 32..33  0.01 V
    uint16_t raw_mv;        // 34..35  pin millivolts
    uint8_t  cal_id;        // 36
    uint8_t  flags;         // 37
    uint16_t crc16;         // 38..39
} JCApexPacket;
#pragma pack(pop)

#if defined(__cplusplus)
static_assert(sizeof(JCApexPacket) == JCAPEX_PACKET_SIZE,
              "JCApexPacket must be exactly 40 bytes");
#endif

// ============================================================================
// 3. CALIBRATION TABLE (stored in NVS on the TX, mirrored in host tools)
// ============================================================================

#pragma pack(push, 1)
typedef struct {
    uint16_t raw_mv;     // mean pin millivolts at this point
    uint16_t true_v_x100;// true pack voltage * 100 (0.01 V)
} JCApexCalPoint;

typedef struct {
    uint8_t         count;            // valid points (>=2 to be usable)
    uint8_t         table_version;    // JCAPEX_CAL_TABLE_VERSION
    uint8_t         sampling_cfg_ver; // must equal JCAPEX_CAL_SAMPLING_CFG_VER
    uint8_t         cal_id;           // id sent in every packet
    JCApexCalPoint  points[JCAPEX_MAX_CAL_POINTS]; // sorted by raw_mv
    uint16_t        crc16;            // CRC16 over all preceding bytes
} JCApexCalTable;
#pragma pack(pop)

// ============================================================================
// 4. DECODE RESULT CODES
// ============================================================================

typedef enum {
    JCAPEX_OK              =  0,
    JCAPEX_ERR_NULL        = -1,
    JCAPEX_ERR_BAD_LEN     = -2,
    JCAPEX_ERR_BAD_MAGIC   = -3,
    JCAPEX_ERR_BAD_VERSION = -4,
    JCAPEX_ERR_BAD_CRC     = -5,
} JCApexResult;

// Categorized reject reasons for receiver stats
#define JCAPEX_REJECT_BAD_LEN     0
#define JCAPEX_REJECT_BAD_MAGIC   1
#define JCAPEX_REJECT_BAD_VERSION 2
#define JCAPEX_REJECT_BAD_CRC     3
#define JCAPEX_REJECT_COUNT       4

// ============================================================================
// 5. CRC16-CCITT
// ============================================================================

static inline uint16_t jcapex_crc16_update(uint16_t crc, uint8_t byte) {
    crc ^= (uint16_t)byte << 8;
    for (uint8_t i = 0; i < 8; i++) {
        crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ JCAPEX_CRC_POLY)
                             : (uint16_t)(crc << 1);
    }
    return crc;
}

static inline uint16_t jcapex_crc16(const uint8_t* data, size_t len) {
    uint16_t crc = JCAPEX_CRC_INIT;
    for (size_t i = 0; i < len; i++) {
        crc = jcapex_crc16_update(crc, data[i]);
    }
    return crc;
}

// ============================================================================
// 6. VOLTAGE MATH
// ============================================================================

/** Raw pin millivolts -> theoretical pack volts (no calibration). */
static inline float jcapex_raw_to_pack_v(uint32_t raw_mv) {
    return (float)raw_mv * (1.0f / 1000.0f) * JCAPEX_DIVIDER_RATIO;
}

/** Legacy director-baseline correction. */
static inline float jcapex_legacy_calibrate(float pack_v) {
    return pack_v * JCAPEX_LEGACY_SLOPE - JCAPEX_LEGACY_OFFSET;
}

// ============================================================================
// 7. CALIBRATION TABLE HELPERS
// ============================================================================

static inline size_t jcapex_cal_crc_offset(void) {
    return offsetof(JCApexCalTable, crc16);
}

static inline void jcapex_cal_seal(JCApexCalTable* t) {
    t->crc16 = jcapex_crc16((const uint8_t*)t, jcapex_cal_crc_offset());
}

static inline bool jcapex_cal_valid(const JCApexCalTable* t) {
    if (!t || t->count < 2 || t->count > JCAPEX_MAX_CAL_POINTS) return false;
    if (t->table_version != JCAPEX_CAL_TABLE_VERSION) return false;
    if (t->sampling_cfg_ver != JCAPEX_CAL_SAMPLING_CFG_VER) return false;
    return jcapex_crc16((const uint8_t*)t, jcapex_cal_crc_offset()) == t->crc16;
}

/**
 * Piecewise-linear interpolation over sorted cal points with slope-limited
 * extrapolation at both ends. Returns volts. Caller must ensure table valid.
 */
static inline float jcapex_cal_lookup(const JCApexCalTable* t, uint32_t raw_mv) {
    if (!jcapex_cal_valid(t)) return -1.0f;

    float x = (float)raw_mv;
    uint8_t n = t->count;

    if (x <= (float)t->points[0].raw_mv) {
        float dx = (float)t->points[1].raw_mv - (float)t->points[0].raw_mv;
        if (fabsf(dx) < 1e-3f) return t->points[0].true_v_x100 / 100.0f;
        float slope = ((float)t->points[1].true_v_x100 - (float)t->points[0].true_v_x100) / dx;
        return (t->points[0].true_v_x100 + slope * (x - (float)t->points[0].raw_mv)) / 100.0f;
    }
    if (x >= (float)t->points[n - 1].raw_mv) {
        float dx = (float)t->points[n - 1].raw_mv - (float)t->points[n - 2].raw_mv;
        if (fabsf(dx) < 1e-3f) return t->points[n - 1].true_v_x100 / 100.0f;
        float slope = ((float)t->points[n - 1].true_v_x100 - (float)t->points[n - 2].true_v_x100) / dx;
        return (t->points[n - 1].true_v_x100 + slope * (x - (float)t->points[n - 1].raw_mv)) / 100.0f;
    }
    for (uint8_t i = 0; i + 1 < n; i++) {
        float x0 = (float)t->points[i].raw_mv;
        float x1 = (float)t->points[i + 1].raw_mv;
        if (x >= x0 && x <= x1) {
            float dx = x1 - x0;
            if (fabsf(dx) < 1e-3f) return t->points[i].true_v_x100 / 100.0f;
            float slope = ((float)t->points[i + 1].true_v_x100 - (float)t->points[i].true_v_x100) / dx;
            return (t->points[i].true_v_x100 + slope * (x - x0)) / 100.0f;
        }
    }
    return -1.0f;
}

// ============================================================================
// 8. PACKET ENCODE / DECODE
// ============================================================================

static inline void jcapex_pkt_fill_crc(JCApexPacket* p) {
    p->crc16 = jcapex_crc16((const uint8_t*)p, offsetof(JCApexPacket, crc16));
}

/**
 * Encode a packet. All float fields are pre-scaled by the caller into the
 * integer wire fields of JCApexPacket. Returns JCAPEX_OK or error.
 */
static inline JCApexResult jcapex_encode(const JCApexPacket* in, uint8_t* out, size_t out_len) {
    if (!in || !out) return JCAPEX_ERR_NULL;
    if (out_len < sizeof(JCApexPacket)) return JCAPEX_ERR_BAD_LEN;
    JCApexPacket p = *in;
    p.magic[0] = JCAPEX_MAGIC0;
    p.magic[1] = JCAPEX_MAGIC1;
    p.version  = JCAPEX_PROTOCOL_VERSION;
    jcapex_pkt_fill_crc(&p);
    memcpy(out, &p, sizeof(p));
    return JCAPEX_OK;
}

/**
 * Validate + decode. Checks length, magic, version and CRC16.
 * On success out fields are copied into a caller-provided JCApexPacket.
 */
static inline JCApexResult jcapex_decode(const uint8_t* buf, size_t len, JCApexPacket* out) {
    if (!buf || !out) return JCAPEX_ERR_NULL;
    if (len != sizeof(JCApexPacket)) return JCAPEX_ERR_BAD_LEN;
    const JCApexPacket* p = (const JCApexPacket*)buf;
    if (p->magic[0] != JCAPEX_MAGIC0 || p->magic[1] != JCAPEX_MAGIC1) {
        return JCAPEX_ERR_BAD_MAGIC;
    }
    if (p->version != JCAPEX_PROTOCOL_VERSION) {
        return JCAPEX_ERR_BAD_VERSION;
    }
    uint16_t crc = jcapex_crc16(buf, offsetof(JCApexPacket, crc16));
    if (crc != p->crc16) {
        return JCAPEX_ERR_BAD_CRC;
    }
    memcpy(out, p, sizeof(*out));
    return JCAPEX_OK;
}

/** Map a decode error to a reject category index (0..3). */
static inline int jcapex_reject_index(JCApexResult r) {
    switch (r) {
        case JCAPEX_ERR_BAD_LEN:     return JCAPEX_REJECT_BAD_LEN;
        case JCAPEX_ERR_BAD_MAGIC:   return JCAPEX_REJECT_BAD_MAGIC;
        case JCAPEX_ERR_BAD_VERSION: return JCAPEX_REJECT_BAD_VERSION;
        case JCAPEX_ERR_BAD_CRC:     return JCAPEX_REJECT_BAD_CRC;
        default:                     return JCAPEX_REJECT_BAD_LEN;
    }
}

// ============================================================================
// 9. SEQUENCE / LINK TRACKING (shared by RX firmware and host tests)
// ============================================================================

typedef struct {
    uint16_t last_seq;       // last accepted sequence
    uint16_t boot;           // last accepted boot counter
    uint32_t rx_ok;          // good packets
    uint32_t rx_bad;         // rejected packets
    uint32_t rx_reboots;     // detected TX reboots (not counted as loss)
    uint32_t gaps;           // total missing sequence numbers
    uint32_t expected;       // seq numbers expected since first packet
    bool     have_last;
} JCApexLinkStats;

static inline void jcapex_link_init(JCApexLinkStats* s) {
    memset(s, 0, sizeof(*s));
}

/**
 * Feed a successfully decoded packet. Returns number of newly detected gaps
 * (missing seq numbers). Handles 16-bit wraparound. A change in boot_count
 * resets the sequence baseline and is counted as a reboot, not loss.
 */
static inline uint32_t jcapex_link_feed(JCApexLinkStats* s, uint16_t seq, uint16_t boot) {
    if (!s->have_last) {
        s->have_last = true;
        s->last_seq = seq;
        s->boot = boot;
        s->rx_ok = 1;
        s->expected = 1;
        return 0;
    }
    s->rx_ok++;
    if (boot != s->boot) {
        // TX rebooted: new boot epoch, sequence restarts. Not packet loss.
        s->rx_reboots++;
        s->boot = boot;
        s->last_seq = seq;
        s->expected++;
        return 0;
    }
    int32_t diff = (int32_t)((uint16_t)(seq - s->last_seq));
    if (diff <= 0) {
        // duplicate or out-of-order old packet: ignore for loss accounting
        return 0;
    }
    uint32_t missing = (uint32_t)diff - 1;
    s->gaps += missing;
    s->expected += (uint32_t)diff;
    s->last_seq = seq;
    return missing;
}

/** Packet loss percentage over the current link epoch stats. */
static inline float jcapex_link_loss_pct(const JCApexLinkStats* s) {
    if (s->expected == 0) return 0.0f;
    return 100.0f * (float)s->gaps / (float)s->expected;
}

// ============================================================================
// 10. LORA AIRTIME ESTIMATE (SX1262, explicit header, CRC on, no header CRC)
// ============================================================================

/**
 * Estimate time-on-air in milliseconds for a LoRa packet.
 *   freq ignored for timing; bw in kHz, sf 7..12, cr denominator 5..8 (4/x),
 *   preamble symbols, payload bytes, explicit header, CRC enabled.
 * Semtech/SX1262 formula with DE=0 (DR>0 optimisation off for these rates).
 */
static inline float jcapex_airtime_ms(float bw_khz, uint8_t sf, uint8_t cr_den,
                                      uint16_t preamble, uint16_t payload_len) {
    float tsym_ms = (float)(1u << sf) / (bw_khz * 1000.0f) * 1000.0f; // ms
    // payload symbols: 8 + max( ceil((8PL - 4SF + 28 + 16) / (4(SF-2DE))) * (CR+4), 0 )
    int32_t num = 8 * (int32_t)payload_len - 4 * (int32_t)sf + 28 + 16;
    int32_t den = 4 * ((int32_t)sf - 0); // DE = 0
    int32_t per = (num + den - 1) / den; // ceil
    if (per < 0) per = 0;
    // CR field + 4 equals the denominator (4/5->5 ... 4/8->8)
    float n_payload_sym = 8.0f + (float)per * (float)cr_den;
    float t_preamble = ((float)preamble + 4.25f) * tsym_ms;
    float t_payload  = n_payload_sym * tsym_ms;
    return t_preamble + t_payload;
}

/** Duty cycle percent for a packet sent every interval_ms. */
static inline float jcapex_duty_pct(float airtime_ms, uint32_t interval_ms) {
    if (interval_ms == 0) return 100.0f;
    return 100.0f * airtime_ms / (float)interval_ms;
}

#ifdef __cplusplus
}
#endif

#endif // JCAPEX_PROTOCOL_H
