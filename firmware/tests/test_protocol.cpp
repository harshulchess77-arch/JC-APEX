/**
 * ============================================================================
 * JC-APEX PROTOCOL UNIT TESTS (HOST-SIDE v3.1)
 * ============================================================================
 * Compiles on Windows/Linux/macOS with g++, clang++, or MSVC (cl.exe).
 * Verifies round-trip encode/decode (Compact 40B & Trace 82B), CRC calculation,
 * bit corruption rejection, piecewise calibration interpolation, and field clamps.
 * ============================================================================
 */

#include <iostream>
#include <iomanip>
#include <vector>
#include <cmath>
#include <cassert>
#include <cstring>

#include "../common/jcapex_protocol.h"

static int g_tests_run = 0;
static int g_tests_passed = 0;

#define TEST_ASSERT(cond, msg) do { \
    g_tests_run++; \
    if (cond) { \
        g_tests_passed++; \
    } else { \
        std::cerr << "[-] FAILED: " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
        return false; \
    } \
} while(0)

static bool approx_equal(double a, double b, double epsilon = 0.02) {
    return std::fabs(a - b) <= epsilon;
}

// ----------------------------------------------------------------------------
// Test 1: Compact (40-byte) Packet Round-Trip
// ----------------------------------------------------------------------------
static bool test_compact_round_trip() {
    std::cout << "[RUN] test_compact_round_trip...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    tx.seq            = 1042;
    tx.boot_count     = 3;
    tx.uptime_ms      = 128450;
    tx.gps_utc_time   = 14321050;
    tx.lat            = 34.2849120;
    tx.lng            = -83.7645120;
    tx.gps_speed_mph  = 24.85f;
    tx.hall_speed_mph = 24.90f;
    tx.volts          = 52.45f;
    tx.amps           = 14.32f;
    tx.watts          = 751.1f;
    tx.wh_total       = 42.6;
    tx.sats           = 11;
    tx.hdop           = 1.1f;
    tx.status_flags   = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_ZERO_VALID | JCAPEX_FLAG_HALL_VALID;

    uint8_t buffer[128];
    size_t packed_len = jcapex_pack_compact(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(packed_len == JCAPEX_PACKET_COMPACT_SIZE, "Compact size must be exactly 40 bytes");

    JCApexTelemetry rx;
    memset(&rx, 0, sizeof(rx));
    JCApexDecodeResult res = jcapex_unpack(buffer, packed_len, &rx);
    TEST_ASSERT(res == JCAPEX_DECODE_OK, "Unpack must return OK");

    TEST_ASSERT(rx.seq == tx.seq, "Sequence match");
    TEST_ASSERT(rx.boot_count == tx.boot_count, "Boot count match");
    TEST_ASSERT(approx_equal(rx.lat, tx.lat, 0.0000002), "Latitude match");
    TEST_ASSERT(approx_equal(rx.lng, tx.lng, 0.0000002), "Longitude match");
    TEST_ASSERT(approx_equal(rx.volts, tx.volts, 0.02), "Volts match");
    TEST_ASSERT(approx_equal(rx.amps, tx.amps, 0.02), "Amps match");
    TEST_ASSERT(approx_equal(rx.wh_total, tx.wh_total, 0.15), "Wh total match");

    std::cout << "  [PASS] Compact round trip verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 2: Full Traceability (82-byte) Packet Round-Trip
// ----------------------------------------------------------------------------
static bool test_trace_round_trip() {
    std::cout << "[RUN] test_trace_round_trip...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    tx.seq             = 5021;
    tx.boot_count      = 2;
    tx.uptime_ms       = 345000;
    tx.t_start_us      = 344800000;
    tx.t_end_us        = 345000000;
    tx.raw_v_mv        = 2845.0f;
    tx.raw_i_mv        = 1850.0f;
    tx.sample_count    = 100;
    tx.cal_version     = 1;
    tx.sampling_cfg    = JCAPEX_SAMPLING_CFG_VERSION;
    tx.zero_offset_mv  = 1607.0f;
    tx.lat             = 34.149200;
    tx.lng             = -83.816400;
    tx.gps_speed_mph   = 26.2f;
    tx.hall_speed_mph  = 26.5f;
    tx.fused_speed_mph = 26.4f;
    tx.speed_sigma_mph = 0.3f;
    tx.volts           = 52.48f;
    tx.v_min           = 51.80f;
    tx.v_max           = 52.90f;
    tx.amps            = 15.42f;
    tx.i_peak          = 28.50f;
    tx.i_rms           = 16.10f;
    tx.watts           = 809.2f;
    tx.wh_total        = 145.8;
    tx.ah_total        = 2.785;
    tx.odo_pulses      = 12450;
    tx.odo_meters      = 19297.5;
    tx.sats            = 12;
    tx.hdop            = 0.9f;
    tx.temp_c          = 42;
    tx.quality_score   = 95;
    tx.status_flags    = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_ZERO_VALID | JCAPEX_FLAG_CAL_ACTIVE;

    uint8_t buffer[128];
    size_t packed_len = jcapex_pack_trace(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(packed_len == sizeof(JCApexTracePacket), "Trace packet size must match struct");

    JCApexTelemetry rx;
    memset(&rx, 0, sizeof(rx));
    JCApexDecodeResult res = jcapex_unpack(buffer, packed_len, &rx);
    TEST_ASSERT(res == JCAPEX_DECODE_OK, "Unpack trace packet OK");

    TEST_ASSERT(rx.seq == tx.seq, "Seq match");
    TEST_ASSERT(rx.t_start_us == tx.t_start_us, "t_start_us match");
    TEST_ASSERT(rx.t_end_us == tx.t_end_us, "t_end_us match");
    TEST_ASSERT(approx_equal(rx.raw_v_mv, tx.raw_v_mv, 1.0), "raw_v_mv match");
    TEST_ASSERT(approx_equal(rx.raw_i_mv, tx.raw_i_mv, 1.0), "raw_i_mv match");
    TEST_ASSERT(rx.sample_count == tx.sample_count, "sample_count match");
    TEST_ASSERT(rx.cal_version == tx.cal_version, "cal_version match");
    TEST_ASSERT(approx_equal(rx.volts, tx.volts, 0.02), "volts match");
    TEST_ASSERT(approx_equal(rx.v_min, tx.v_min, 0.02), "v_min match");
    TEST_ASSERT(approx_equal(rx.v_max, tx.v_max, 0.02), "v_max match");
    TEST_ASSERT(approx_equal(rx.amps, tx.amps, 0.02), "amps match");
    TEST_ASSERT(approx_equal(rx.i_peak, tx.i_peak, 0.02), "i_peak match");
    TEST_ASSERT(approx_equal(rx.i_rms, tx.i_rms, 0.02), "i_rms match");
    TEST_ASSERT(approx_equal(rx.wh_total, tx.wh_total, 0.15), "wh_total match");
    TEST_ASSERT(approx_equal(rx.ah_total, tx.ah_total, 0.005), "ah_total match");
    TEST_ASSERT(rx.odo_pulses == tx.odo_pulses, "odo_pulses match");
    TEST_ASSERT(approx_equal(rx.odo_meters, tx.odo_meters, 0.2), "odo_meters match");
    TEST_ASSERT(rx.temp_c == tx.temp_c, "temp_c match");
    TEST_ASSERT(rx.quality_score == tx.quality_score, "quality_score match");

    std::cout << "  [PASS] Full trace packet round trip verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 3: Piecewise Linear Calibration Table Interpolation & Extrapolation
// ----------------------------------------------------------------------------
static bool test_calibration_interpolation() {
    std::cout << "[RUN] test_calibration_interpolation...\n";

    // Build a 5-point calibration table: (raw_mv -> true_volts)
    // 1626 mV -> 30.0 V
    // 2168 mV -> 40.0 V
    // 2602 mV -> 48.0 V
    // 2927 mV -> 54.0 V
    // 3144 mV -> 58.0 V
    JCApexCalTable table;
    memset(&table, 0, sizeof(table));
    table.point_count      = 5;
    table.version          = 1;
    table.sampling_cfg_ver = JCAPEX_SAMPLING_CFG_VERSION;

    table.points[0] = { 1626.0f, 30.0f };
    table.points[1] = { 2168.0f, 40.0f };
    table.points[2] = { 2602.0f, 48.0f };
    table.points[3] = { 2927.0f, 54.0f };
    table.points[4] = { 3144.0f, 58.0f };

    size_t crc_payload = offsetof(JCApexCalTable, crc16);
    table.crc16 = jcapex_compute_crc16((const uint8_t*)&table, crc_payload);

    TEST_ASSERT(jcapex_validate_cal_table(&table), "Table CRC must validate");

    // 1. Exact node points
    TEST_ASSERT(approx_equal(jcapex_interpolate_cal(&table, 1626.0f, 0.018f), 30.0f, 0.05), "Node 0 match");
    TEST_ASSERT(approx_equal(jcapex_interpolate_cal(&table, 2602.0f, 0.018f), 48.0f, 0.05), "Node 2 match");
    TEST_ASSERT(approx_equal(jcapex_interpolate_cal(&table, 3144.0f, 0.018f), 58.0f, 0.05), "Node 4 match");

    // 2. Midpoint interior interpolation (between 40V and 48V: mid mV = (2168+2602)/2 = 2385 -> 44.0V)
    float v_mid = jcapex_interpolate_cal(&table, 2385.0f, 0.018f);
    TEST_ASSERT(approx_equal(v_mid, 44.0f, 0.1), "Midpoint interpolation 44V match");

    // 3. Extrapolation below lowest point (1084 mV -> approx 20.0 V)
    float v_low = jcapex_interpolate_cal(&table, 1084.0f, 0.018f);
    TEST_ASSERT(approx_equal(v_low, 20.0f, 0.2), "Lower extrapolation match");

    // 4. Extrapolation above highest point (3252 mV -> approx 60.0 V)
    float v_high = jcapex_interpolate_cal(&table, 3252.0f, 0.018f);
    TEST_ASSERT(approx_equal(v_high, 60.0f, 0.3), "Upper extrapolation match");

    // 5. Corrupted CRC fallback test
    table.crc16 ^= 0xFFFF; // Corrupt CRC
    TEST_ASSERT(!jcapex_validate_cal_table(&table), "Corrupted table must fail validation");
    float v_fallback = jcapex_interpolate_cal(&table, 2602.0f, 0.0184468f);
    TEST_ASSERT(approx_equal(v_fallback, 2602.0f * 0.0184468f, 0.1), "Fallback slope used when table invalid");

    std::cout << "  [PASS] Piecewise linear calibration verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 4: CRC Rejection on Bit Flips
// ----------------------------------------------------------------------------
static bool test_crc_failure() {
    std::cout << "[RUN] test_crc_failure...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    tx.volts = 48.2f;
    tx.amps  = 10.0f;

    uint8_t original[128];
    size_t len = jcapex_pack_compact(&tx, original, sizeof(original));

    for (size_t byte_idx = 0; byte_idx < len; byte_idx++) {
        for (int bit = 0; bit < 8; bit++) {
            uint8_t corrupted[128];
            memcpy(corrupted, original, len);
            corrupted[byte_idx] ^= (1 << bit);

            JCApexTelemetry rx;
            JCApexDecodeResult res = jcapex_unpack(corrupted, len, &rx);

            if (byte_idx < 2 && (corrupted[0] != JCAPEX_MAGIC_BYTE0 || corrupted[1] != JCAPEX_MAGIC_BYTE1)) {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_MAGIC, "Magic mismatch");
            } else if (byte_idx == 2 && corrupted[2] != JCAPEX_PROTOCOL_VERSION) {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_VERSION, "Version mismatch");
            } else {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_CRC, "CRC mismatch");
            }
        }
    }

    std::cout << "  [PASS] Single-bit corruption detection verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Main Runner
// ----------------------------------------------------------------------------
int main() {
    std::cout << "========================================================\n";
    std::cout << "JC-APEX PROTOCOL v3.1 HOST UNIT TEST SUITE\n";
    std::cout << "========================================================\n";

    bool all_ok = true;
    all_ok &= test_compact_round_trip();
    all_ok &= test_trace_round_trip();
    all_ok &= test_calibration_interpolation();
    all_ok &= test_crc_failure();

    std::cout << "========================================================\n";
    std::cout << "SUMMARY: " << g_tests_passed << " / " << g_tests_run << " assertions passed.\n";
    if (all_ok && g_tests_run > 0 && g_tests_passed == g_tests_run) {
        std::cout << ">>> ALL HOST PROTOCOL TESTS PASSED CLEANLY <<<\n";
        return 0;
    } else {
        std::cerr << ">>> SOME TESTS FAILED <<<\n";
        return 1;
    }
}
