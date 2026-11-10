/**
 * ============================================================================
 * JC-APEX PROTOCOL UNIT TESTS (HOST-SIDE)
 * ============================================================================
 * Compiles on Windows/Linux/macOS with g++, clang++, or MSVC (cl.exe).
 * Verifies round-trip encode/decode, CRC calculation & corruption rejection,
 * truncated frames, invalid magic/version, and field limits.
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

// Tolerance helper for float comparison
static bool approx_equal(double a, double b, double epsilon = 0.015) {
    return std::fabs(a - b) <= epsilon;
}

// ----------------------------------------------------------------------------
// Test 1: Full Round-Trip Encode and Decode
// ----------------------------------------------------------------------------
static bool test_round_trip() {
    std::cout << "[RUN] test_round_trip...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    tx.seq            = 1042;
    tx.boot_count     = 3;
    tx.uptime_ms      = 128450;
    tx.gps_utc_time   = 14321050; // 14:32:10.50 UTC
    tx.lat            = 34.2849120;
    tx.lng            = -83.7645120;
    tx.gps_speed_mph  = 24.85f;
    tx.hall_speed_mph = 24.90f;
    tx.volts          = 52.45f;
    tx.amps           = 14.32f;
    tx.watts          = 751.1f;
    tx.wh             = 42.6f;
    tx.sats           = 11;
    tx.hdop           = 1.1f;
    tx.status_flags   = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_ZERO_VALID | JCAPEX_FLAG_HALL_VALID;

    uint8_t buffer[64];
    size_t packed_len = jcapex_pack(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(packed_len == JCAPEX_PACKET_SIZE, "Packed size must be exactly 40 bytes");

    JCApexTelemetry rx;
    memset(&rx, 0, sizeof(rx));
    JCApexDecodeResult res = jcapex_unpack(buffer, packed_len, &rx);
    TEST_ASSERT(res == JCAPEX_DECODE_OK, "Unpack must return OK");

    TEST_ASSERT(rx.seq == tx.seq, "Sequence match");
    TEST_ASSERT(rx.boot_count == tx.boot_count, "Boot count match");
    TEST_ASSERT(rx.uptime_ms == tx.uptime_ms, "Uptime ms match");
    TEST_ASSERT(rx.gps_utc_time == tx.gps_utc_time, "GPS UTC time match");
    TEST_ASSERT(approx_equal(rx.lat, tx.lat, 0.0000002), "Latitude match within 1e-7 deg");
    TEST_ASSERT(approx_equal(rx.lng, tx.lng, 0.0000002), "Longitude match within 1e-7 deg");
    TEST_ASSERT(approx_equal(rx.gps_speed_mph, tx.gps_speed_mph, 0.02), "GPS speed match");
    TEST_ASSERT(approx_equal(rx.hall_speed_mph, tx.hall_speed_mph, 0.02), "Hall speed match");
    TEST_ASSERT(approx_equal(rx.volts, tx.volts, 0.02), "Volts match");
    TEST_ASSERT(approx_equal(rx.amps, tx.amps, 0.02), "Amps match");
    TEST_ASSERT(approx_equal(rx.watts, tx.watts, 0.15), "Watts match");
    TEST_ASSERT(approx_equal(rx.wh, tx.wh, 0.15), "Wh match");
    TEST_ASSERT(rx.sats == tx.sats, "Satellites match");
    TEST_ASSERT(approx_equal(rx.hdop, tx.hdop, 0.15), "HDOP match");
    TEST_ASSERT(rx.status_flags == tx.status_flags, "Status flags match");

    std::cout << "  [PASS] Round trip verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 2: Field Limits and Boundary Clamping
// ----------------------------------------------------------------------------
static bool test_field_limits() {
    std::cout << "[RUN] test_field_limits...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    // Test extreme values (both upper limits and negative values)
    tx.seq            = 65535;
    tx.boot_count     = 65535;
    tx.uptime_ms      = 0xFFFFFFFF;
    tx.gps_utc_time   = 99999999;
    tx.lat            = 120.0;     // Exceeds +90 -> should clamp to 90.0
    tx.lng            = -200.0;    // Exceeds -180 -> should clamp to -180.0
    tx.gps_speed_mph  = 700.0f;    // Exceeds 655.35 -> clamp
    tx.hall_speed_mph = -5.0f;     // Negative speed -> clamp to 0.0
    tx.volts          = 700.0f;    // Exceeds 655.35 -> clamp
    tx.amps           = -400.0f;   // Below -327.68 -> clamp
    tx.watts          = 7000.0f;   // Exceeds 6553.5 -> clamp
    tx.wh             = -10.0f;    // Negative Wh -> clamp to 0.0
    tx.sats           = 255;
    tx.hdop           = 30.0f;     // Exceeds 25.5 -> clamp
    tx.status_flags   = 0xFF;

    uint8_t buffer[64];
    size_t len = jcapex_pack(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(len == JCAPEX_PACKET_SIZE, "Pack len ok");
    TEST_ASSERT(len == JCAPEX_PACKET_SIZE, "Pack size ok");

    JCApexTelemetry rx;
    JCApexDecodeResult res = jcapex_unpack(buffer, len, &rx);
    TEST_ASSERT(res == JCAPEX_DECODE_OK, "Unpack ok");

    TEST_ASSERT(rx.seq == 65535, "Seq max");
    TEST_ASSERT(rx.boot_count == 65535, "Boot max");
    TEST_ASSERT(approx_equal(rx.lat, 90.0, 0.0001), "Latitude clamped to +90");
    TEST_ASSERT(approx_equal(rx.lng, -180.0, 0.0001), "Longitude clamped to -180");
    TEST_ASSERT(approx_equal(rx.gps_speed_mph, 655.35, 0.02), "GPS speed clamped");
    TEST_ASSERT(approx_equal(rx.hall_speed_mph, 0.0, 0.01), "Hall speed clamped to 0");
    TEST_ASSERT(approx_equal(rx.volts, 655.35, 0.02), "Volts clamped to 655.35");
    TEST_ASSERT(approx_equal(rx.amps, -327.68, 0.02), "Amps clamped to -327.68");
    TEST_ASSERT(approx_equal(rx.watts, 6553.5, 0.2), "Watts clamped to 6553.5");
    TEST_ASSERT(approx_equal(rx.wh, 0.0, 0.02), "Wh clamped to 0.0");
    TEST_ASSERT(rx.sats == 255, "Sats 255");
    TEST_ASSERT(approx_equal(rx.hdop, 25.5, 0.15), "HDOP clamped to 25.5");

    std::cout << "  [PASS] Field limit clamps verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 3: CRC Failure Detection on Bit Flips
// ----------------------------------------------------------------------------
static bool test_crc_failure() {
    std::cout << "[RUN] test_crc_failure...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    tx.volts = 48.2f;
    tx.amps  = 10.0f;

    uint8_t original[64];
    size_t len = jcapex_pack(&tx, original, sizeof(original));
    TEST_ASSERT(len == JCAPEX_PACKET_SIZE, "Pack size ok");

    // Corrupt every single byte, 1 bit at a time, across the entire packet
    // Every single single-bit corruption must be rejected by CRC check!
    for (size_t byte_idx = 0; byte_idx < JCAPEX_PACKET_SIZE; byte_idx++) {
        for (int bit = 0; bit < 8; bit++) {
            uint8_t corrupted[64];
            memcpy(corrupted, original, len);
            corrupted[byte_idx] ^= (1 << bit);

            JCApexTelemetry rx;
            JCApexDecodeResult res = jcapex_unpack(corrupted, len, &rx);

            if (byte_idx < 2 && (corrupted[0] != JCAPEX_MAGIC_BYTE0 || corrupted[1] != JCAPEX_MAGIC_BYTE1)) {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_MAGIC, "Magic mismatch caught");
            } else if (byte_idx == 2 && corrupted[2] != JCAPEX_PROTOCOL_VERSION) {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_VERSION, "Version mismatch caught");
            } else {
                TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_CRC, "CRC mismatch caught");
            }
        }
    }

    std::cout << "  [PASS] Single-bit corruption detection verified (all " 
              << (JCAPEX_PACKET_SIZE * 8) << " bit flips rejected).\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 4: Truncated and Corrupted Frame Lengths
// ----------------------------------------------------------------------------
static bool test_truncated_frames() {
    std::cout << "[RUN] test_truncated_frames...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    uint8_t buffer[64];
    size_t len = jcapex_pack(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(len == JCAPEX_PACKET_SIZE, "Pack len ok");

    // Any length != 39 must be rejected with BAD_LEN
    for (size_t short_len = 0; short_len < JCAPEX_PACKET_SIZE; short_len++) {
        JCApexTelemetry rx;
        JCApexDecodeResult res = jcapex_unpack(buffer, short_len, &rx);
        TEST_ASSERT(res == JCAPEX_DECODE_ERR_BAD_LEN, "Truncated frame rejected");
    }

    // Length > 39 must also be rejected
    JCApexTelemetry rx;
    JCApexDecodeResult res_over = jcapex_unpack(buffer, JCAPEX_PACKET_SIZE + 5, &rx);
    TEST_ASSERT(res_over == JCAPEX_DECODE_ERR_BAD_LEN, "Oversized frame rejected");

    // NULL pointers
    TEST_ASSERT(jcapex_unpack(nullptr, 39, &rx) == JCAPEX_DECODE_ERR_NULL_BUF, "Null buffer rejected");
    TEST_ASSERT(jcapex_unpack(buffer, 39, nullptr) == JCAPEX_DECODE_ERR_NULL_BUF, "Null telem rejected");

    std::cout << "  [PASS] Frame length boundary protection verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 5: Magic & Version Integrity
// ----------------------------------------------------------------------------
static bool test_magic_and_version() {
    std::cout << "[RUN] test_magic_and_version...\n";

    JCApexTelemetry tx;
    memset(&tx, 0, sizeof(tx));
    uint8_t buffer[64];
    size_t len = jcapex_pack(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(len == JCAPEX_PACKET_SIZE, "Pack len ok");

    // Corrupt magic byte 0
    buffer[0] = 0x00;
    JCApexTelemetry rx;
    TEST_ASSERT(jcapex_unpack(buffer, len, &rx) == JCAPEX_DECODE_ERR_BAD_MAGIC, "Bad magic[0] caught");

    // Restore magic 0, corrupt magic byte 1
    buffer[0] = JCAPEX_MAGIC_BYTE0;
    buffer[1] = 0xFF;
    TEST_ASSERT(jcapex_unpack(buffer, len, &rx) == JCAPEX_DECODE_ERR_BAD_MAGIC, "Bad magic[1] caught");

    // Restore magic 1, corrupt version
    buffer[1] = JCAPEX_MAGIC_BYTE1;
    buffer[2] = 0x99;
    TEST_ASSERT(jcapex_unpack(buffer, len, &rx) == JCAPEX_DECODE_ERR_BAD_VERSION, "Bad version caught");

    std::cout << "  [PASS] Magic and version integrity verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Main Runner
// ----------------------------------------------------------------------------
int main() {
    std::cout << "========================================================\n";
    std::cout << "JC-APEX PROTOCOL v3.0 HOST UNIT TEST SUITE\n";
    std::cout << "========================================================\n";

    bool all_ok = true;
    all_ok &= test_round_trip();
    all_ok &= test_field_limits();
    all_ok &= test_crc_failure();
    all_ok &= test_truncated_frames();
    all_ok &= test_magic_and_version();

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
