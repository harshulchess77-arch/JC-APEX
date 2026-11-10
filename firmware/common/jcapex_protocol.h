/**
 * ============================================================================
 * JC-APEX ELECTRATHON TELEMETRY SYSTEM — SHARED BINARY PROTOCOL v3.0
 * ============================================================================
 * Repository : https://github.com/harshulchess77-arch/JC-APEX
 * Target MCUs: Heltec WiFi LoRa 32 (V3) [ESP32-S3 + Semtech SX1262]
 * Interface  : 915.0 MHz LoRa RF Binary Packet (Packed, Little-Endian)
 * ============================================================================
 * 
 * PACKET BUDGET & AIRTIME ANALYSIS (Semtech SX1262 Standard):
 * ----------------------------------------------------------------------------
 * Total Packet Size: 40 BYTES (Strictly <= 40 byte target)
 * 
 * RF Parameters:
 *   Frequency     : 915.0 MHz
 *   Bandwidth (BW): 125.0 kHz
 *   Spreading (SF): 7 (Configurable to 8 or 9)
 *   Coding (CR)   : 4/5 (CR=1 in formulas)
 *   Preamble      : 8 symbols
 *   Header        : Explicit
 *   LowDataRateOpt: Disabled (SF7-SF10 at 125kHz)
 * 
 * Exact Airtime Calculation:
 *   Ts = 2^SF / BW = 2^7 / 125,000 = 1.024 ms per symbol
 *   T_preamble = (8 + 4.25) * 1.024 ms = 12.544 ms
 *   Payload Symbols:
 *     N_payload = 8 + max(ceil((8*40 - 4*7 + 28 + 16) / (4*7)) * 5, 0)
 *               = 8 + ceil(336 / 28) * 5
 *               = 8 + 12 * 5 = 68 symbols
 *   Total Symbols = 12.25 + 68 = 80.25 symbols
 *   Total Airtime (SF7) = 80.25 * 1.024 ms = 82.176 ms (~82.2 ms)
 * 
 * Transmit Duty Cycles:
 *   - At 5 Hz (200 ms cadence): 82.2 ms / 200 ms = 41.1% channel duty cycle
 *   - At 2 Hz (500 ms cadence): 82.2 ms / 500 ms = 16.4% channel duty cycle
 * 
 * SF8 / SF9 Note:
 *   - SF8 Airtime = ~158.2 ms (Requires TX rate <= 3 Hz to avoid RF collision)
 *   - SF9 Airtime = ~289.8 ms (Requires TX rate <= 1.5 Hz to avoid RF collision)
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

#define JCAPEX_MAGIC_BYTE0      0x4A  // 'J'
#define JCAPEX_MAGIC_BYTE1      0x43  // 'C'
#define JCAPEX_PROTOCOL_VERSION 0x03  // v3.0

#define JCAPEX_PACKET_SIZE      40    // Total wire payload size in bytes
#define JCAPEX_CRC_INIT         0xFFFF
#define JCAPEX_CRC_POLY         0x1021 // CRC16-CCITT polynomial (X^16 + X^12 + X^5 + 1)

// Status Flags Bitmask (uint8_t)
#define JCAPEX_FLAG_GPS_VALID       (1u << 0) // Valid 2D/3D fix within freshness window
#define JCAPEX_FLAG_VOLT_CLIPPED    (1u << 1) // ADC reading > 2.90V (potential saturation)
#define JCAPEX_FLAG_CURR_SATURATED  (1u << 2) // Current exceeded sensor or clamp limit
#define JCAPEX_FLAG_ZERO_VALID      (1u << 3) // Current sensor zeroed against verified baseline
#define JCAPEX_FLAG_HALL_VALID      (1u << 4) // Hall sensor receiving clean pulses
#define JCAPEX_FLAG_LOW_VOLTAGE     (1u << 5) // Pack voltage below race alarm threshold (<42.0V)
#define JCAPEX_FLAG_REGEN_ACTIVE    (1u << 6) // Current polarity is negative (regeneration)
#define JCAPEX_FLAG_SENSOR_FAULT    (1u << 7) // Generic sensor anomaly or disconnected divider

// ============================================================================
// 2. PACKED WIRE FORMAT (40 BYTES, LITTLE-ENDIAN)
// ============================================================================

#pragma pack(push, 1)
typedef struct {
    uint8_t  magic[2];       // [0..1]   0x4A, 0x43 ('J', 'C')
    uint8_t  version;        // [2]      Protocol version (0x03)
    uint16_t seq;            // [3..4]   Packet sequence counter (0..65535)
    uint16_t boot_count;     // [5..6]   Transmitter NVS boot/brownout counter
    uint32_t uptime_ms;      // [7..10]  Transmitter millis() uptime
    uint32_t gps_utc_time;   // [11..14] GPS UTC time as HHMMSScc (e.g. 14301550 = 14:30:15.50)
    int32_t  lat;            // [15..18] Latitude in 1e-7 deg (e.g. 342849120 = 34.2849120 N)
    int32_t  lng;            // [19..22] Longitude in 1e-7 deg (e.g. -837645120 = -83.7645120 W)
    uint16_t gps_speed;      // [23..24] GPS Ground Speed in 0.01 mph (e.g. 2542 = 25.42 mph)
    uint16_t hall_speed;     // [25..26] Hall Wheel Speed in 0.01 mph (e.g. 2550 = 25.50 mph)
    uint16_t volts;          // [27..28] Pack Voltage in 0.01 V (e.g. 5240 = 52.40 V)
    int16_t  amps;           // [29..30] Pack Current in 0.01 A (e.g. 1250 = 12.50 A, signed)
    uint16_t watts;          // [31..32] Electrical Power in 0.1 W (e.g. 6550 = 655.0 W)
    uint16_t wh;             // [33..34] Cumulative Energy in 0.1 Wh (e.g. 1500 = 150.0 Wh)
    uint8_t  sats;           // [35]     GPS Satellites tracked
    uint8_t  hdop;           // [36]     GPS Horizontal Dilution of Precision in 0.1 units
    uint8_t  status_flags;   // [37]     System health & sensor status bitmask
    uint16_t crc16;          // [38..39] CRC16-CCITT across bytes 0..37 (computed with crc16=0)
} JCApexPacket;
#pragma pack(pop)

// Compile-time assertion of exact wire size
#if defined(__cplusplus)
static_assert(sizeof(JCApexPacket) == JCAPEX_PACKET_SIZE, "JCApexPacket wire size must be exactly 40 bytes");
#endif

// ============================================================================
// 3. HIGH-LEVEL UNPACKED TELEMETRY REPRESENTATION
// ============================================================================

typedef struct {
    uint16_t seq;
    uint16_t boot_count;
    uint32_t uptime_ms;
    uint32_t gps_utc_time;
    double   lat;            // Degrees (-90.0 .. +90.0)
    double   lng;            // Degrees (-180.0 .. +180.0)
    float    gps_speed_mph;  // mph
    float    hall_speed_mph; // mph
    float    volts;          // Volts
    float    amps;           // Amps (positive = discharge, negative = regen)
    float    watts;          // Watts
    float    wh;             // Watt-hours cumulative
    uint8_t  sats;           // Satellite count
    float    hdop;           // HDOP dilution of precision
    uint8_t  status_flags;   // Bitmask of JCAPEX_FLAG_*
    int16_t  rssi;           // Received Signal Strength (dBm) - filled by RX
    float    snr;            // Signal-to-Noise Ratio (dB) - filled by RX
} JCApexTelemetry;

// Decode validation error codes
typedef enum {
    JCAPEX_DECODE_OK              =  0,
    JCAPEX_DECODE_ERR_NULL_BUF    = -1,
    JCAPEX_DECODE_ERR_BAD_LEN     = -2,
    JCAPEX_DECODE_ERR_BAD_MAGIC   = -3,
    JCAPEX_DECODE_ERR_BAD_VERSION = -4,
    JCAPEX_DECODE_ERR_BAD_CRC     = -5,
} JCApexDecodeResult;

// ============================================================================
// 4. CRC16-CCITT UTILITY FUNCTIONS
// ============================================================================

/**
 * Standard CRC16-CCITT calculation (Poly: 0x1021, Init: 0xFFFF).
 * Deterministic and fast on any 8, 16, or 32-bit architecture.
 */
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
// 5. ENCODE & PACK FUNCTION
// ============================================================================

/**
 * Packs high-level engineering readings into the 40-byte wire packet with
 * strict saturation bounds and Little-Endian CRC16-CCITT.
 */
static inline size_t jcapex_pack(const JCApexTelemetry* telem, uint8_t* out_buffer, size_t max_len) {
    if (!telem || !out_buffer || max_len < sizeof(JCApexPacket)) {
        return 0;
    }

    JCApexPacket pkt;
    memset(&pkt, 0, sizeof(pkt));

    // 1. Header
    pkt.magic[0] = JCAPEX_MAGIC_BYTE0;
    pkt.magic[1] = JCAPEX_MAGIC_BYTE1;
    pkt.version  = JCAPEX_PROTOCOL_VERSION;
    pkt.seq      = telem->seq;
    pkt.boot_count = telem->boot_count;
    pkt.uptime_ms  = telem->uptime_ms;
    pkt.gps_utc_time = telem->gps_utc_time;

    // 2. Fixed-point Coordinates (1e-7 deg = ~1.1 cm resolution)
    double lat = telem->lat;
    if (lat < -90.0) lat = -90.0;
    if (lat > 90.0) lat = 90.0;
    pkt.lat = (int32_t)round(lat * 1e7);

    double lng = telem->lng;
    if (lng < -180.0) lng = -180.0;
    if (lng > 180.0) lng = 180.0;
    pkt.lng = (int32_t)round(lng * 1e7);

    // 3. Speeds (0.01 mph units, clamped to [0, 655.35])
    float g_spd = telem->gps_speed_mph;
    if (g_spd < 0.0f) g_spd = 0.0f;
    if (g_spd > 655.35f) g_spd = 655.35f;
    pkt.gps_speed = (uint16_t)roundf(g_spd * 100.0f);

    float h_spd = telem->hall_speed_mph;
    if (h_spd < 0.0f) h_spd = 0.0f;
    if (h_spd > 655.35f) h_spd = 655.35f;
    pkt.hall_speed = (uint16_t)roundf(h_spd * 100.0f);

    // 4. Electricals
    float v = telem->volts;
    if (v < 0.0f) v = 0.0f;
    if (v > 655.35f) v = 655.35f;
    pkt.volts = (uint16_t)roundf(v * 100.0f);

    float a = telem->amps;
    if (a < -327.68f) a = -327.68f;
    if (a > 327.67f) a = 327.67f;
    pkt.amps = (int16_t)roundf(a * 100.0f);

    float w = telem->watts;
    if (w < 0.0f) w = 0.0f;
    if (w > 6553.5f) w = 6553.5f;
    pkt.watts = (uint16_t)roundf(w * 10.0f);

    float energy = telem->wh;
    if (energy < 0.0f) energy = 0.0f;
    if (energy > 6553.5f) energy = 6553.5f;
    pkt.wh = (uint16_t)roundf(energy * 10.0f);

    // 5. GPS metadata & Status
    pkt.sats = telem->sats;
    float hd = telem->hdop;
    if (hd < 0.0f) hd = 0.0f;
    if (hd > 25.5f) hd = 25.5f;
    pkt.hdop = (uint8_t)roundf(hd * 10.0f);

    pkt.status_flags = telem->status_flags;

    // 6. Compute CRC16 over all bytes excluding the crc16 field itself
    const size_t crc_payload_len = offsetof(JCApexPacket, crc16);
    pkt.crc16 = jcapex_compute_crc16((const uint8_t*)&pkt, crc_payload_len);

    memcpy(out_buffer, &pkt, sizeof(pkt));
    return sizeof(pkt);
}

// ============================================================================
// 6. DECODE & VALIDATE FUNCTION
// ============================================================================

/**
 * Validates wire buffer length, magic bytes, version, and CRC16-CCITT.
 * Unpacks fixed-point integers into engineering floats/doubles.
 */
static inline JCApexDecodeResult jcapex_unpack(const uint8_t* buffer, size_t length, JCApexTelemetry* out_telem) {
    if (!buffer || !out_telem) {
        return JCAPEX_DECODE_ERR_NULL_BUF;
    }
    if (length != sizeof(JCApexPacket)) {
        return JCAPEX_DECODE_ERR_BAD_LEN;
    }

    const JCApexPacket* pkt = (const JCApexPacket*)buffer;

    // Check magic
    if (pkt->magic[0] != JCAPEX_MAGIC_BYTE0 || pkt->magic[1] != JCAPEX_MAGIC_BYTE1) {
        return JCAPEX_DECODE_ERR_BAD_MAGIC;
    }

    // Check version
    if (pkt->version != JCAPEX_PROTOCOL_VERSION) {
        return JCAPEX_DECODE_ERR_BAD_VERSION;
    }

    // Verify CRC16
    const size_t crc_payload_len = offsetof(JCApexPacket, crc16);
    uint16_t calculated_crc = jcapex_compute_crc16(buffer, crc_payload_len);
    if (calculated_crc != pkt->crc16) {
        return JCAPEX_DECODE_ERR_BAD_CRC;
    }

    // Unpack fields
    out_telem->seq            = pkt->seq;
    out_telem->boot_count     = pkt->boot_count;
    out_telem->uptime_ms      = pkt->uptime_ms;
    out_telem->gps_utc_time   = pkt->gps_utc_time;
    out_telem->lat            = (double)pkt->lat / 1e7;
    out_telem->lng            = (double)pkt->lng / 1e7;
    out_telem->gps_speed_mph  = (float)pkt->gps_speed / 100.0f;
    out_telem->hall_speed_mph = (float)pkt->hall_speed / 100.0f;
    out_telem->volts          = (float)pkt->volts / 100.0f;
    out_telem->amps           = (float)pkt->amps / 100.0f;
    out_telem->watts          = (float)pkt->watts / 10.0f;
    out_telem->wh             = (float)pkt->wh / 10.0f;
    out_telem->sats           = pkt->sats;
    out_telem->hdop           = (float)pkt->hdop / 10.0f;
    out_telem->status_flags   = pkt->status_flags;

    return JCAPEX_DECODE_OK;
}

#ifdef __cplusplus
}
#endif

#endif // JCAPEX_PROTOCOL_H
