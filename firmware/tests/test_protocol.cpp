/**
 * ============================================================================
 * JC-APEX PROTOCOL UNIT TESTS (HOST-SIDE v3.0 FROZEN-HARDWARE SPEC)
 * ============================================================================
 * Compiles on Windows/Linux/macOS with MSVC (cl.exe), g++, or clang++.
 * Verifies round-trip packet encode/decode (40-byte compact wire format),
 * CRC16-CCITT calculations, single-bit corruption rejection, boundary checks,
 * piecewise-linear calibration interpolation/extrapolation, link tracking,
 * and LoRa airtime / duty-cycle math.
 * ============================================================================
 */

#include <iostream>
#include <iomanip>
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

static bool approx_equal(float a, float b, float epsilon = 0.05f) {
    return std::fabs(a - b) <= epsilon;
}

// ----------------------------------------------------------------------------
// Test 1: 40-Byte Wire Packet Round-Trip
// ----------------------------------------------------------------------------
static bool test_packet_encode_decode() {
    std::cout << "[RUN] test_packet_encode_decode...\n";

    JCApexPacket tx;
    memset(&tx, 0, sizeof(tx));
    tx.seq       = 1042;
    tx.boot      = 3;
    tx.uptime_ms = 128450;
    tx.gps_utc   = 14321050; // 14:32:10.50
    tx.lat       = 342849120; // 34.2849120 deg * 1e7
    tx.lng       = -837645120; // -83.7645120 deg * 1e7
    tx.speed     = 2485;     // 24.85 mph
    tx.fix_age   = 10;       // 10 * 50ms = 500ms
    tx.hdop      = 11;       // 1.1
    tx.sats      = 12;
    tx.volts     = 5245;     // 52.45 V
    tx.vmin      = 5180;     // 51.80 V
    tx.vmax      = 5290;     // 52.90 V
    tx.raw_mv    = 2845;     // 2845 mV
    tx.cal_id    = 1;
    tx.flags     = JCAPEX_FLAG_GPS_VALID | JCAPEX_FLAG_CALIBRATED;

    uint8_t buffer[64];
    memset(buffer, 0, sizeof(buffer));
    JCApexResult enc_res = jcapex_encode(&tx, buffer, sizeof(buffer));
    TEST_ASSERT(enc_res == JCAPEX_OK, "Packet encode must return JCAPEX_OK");

    // Verify wire format header
    TEST_ASSERT(buffer[0] == JCAPEX_MAGIC0, "Magic byte 0 must be 'J'");
    TEST_ASSERT(buffer[1] == JCAPEX_MAGIC1, "Magic byte 1 must be 'C'");
    TEST_ASSERT(buffer[2] == JCAPEX_PROTOCOL_VERSION, "Protocol version match");

    // Decode back
    JCApexPacket rx;
    memset(&rx, 0, sizeof(rx));
    JCApexResult dec_res = jcapex_decode(buffer, JCAPEX_PACKET_SIZE, &rx);
    TEST_ASSERT(dec_res == JCAPEX_OK, "Packet decode must return JCAPEX_OK");

    TEST_ASSERT(rx.seq == tx.seq, "Sequence number match");
    TEST_ASSERT(rx.boot == tx.boot, "Boot counter match");
    TEST_ASSERT(rx.uptime_ms == tx.uptime_ms, "Uptime match");
    TEST_ASSERT(rx.gps_utc == tx.gps_utc, "GPS UTC match");
    TEST_ASSERT(rx.lat == tx.lat, "Latitude match");
    TEST_ASSERT(rx.lng == tx.lng, "Longitude match");
    TEST_ASSERT(rx.speed == tx.speed, "Speed match");
    TEST_ASSERT(rx.fix_age == tx.fix_age, "Fix age match");
    TEST_ASSERT(rx.hdop == tx.hdop, "HDOP match");
    TEST_ASSERT(rx.sats == tx.sats, "Sats match");
    TEST_ASSERT(rx.volts == tx.volts, "Volts match");
    TEST_ASSERT(rx.vmin == tx.vmin, "Vmin match");
    TEST_ASSERT(rx.vmax == tx.vmax, "Vmax match");
    TEST_ASSERT(rx.raw_mv == tx.raw_mv, "Raw mV match");
    TEST_ASSERT(rx.cal_id == tx.cal_id, "Cal ID match");
    TEST_ASSERT(rx.flags == tx.flags, "Flags match");

    std::cout << "  [PASS] 40-byte wire packet round-trip verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 2: Single-Bit Corruption Rejection (All 320 Bits)
// ----------------------------------------------------------------------------
static bool test_crc_bit_flips() {
    std::cout << "[RUN] test_crc_bit_flips...\n";

    JCApexPacket tx;
    memset(&tx, 0, sizeof(tx));
    tx.seq   = 500;
    tx.volts = 4800;

    uint8_t original[JCAPEX_PACKET_SIZE];
    JCApexResult enc_res = jcapex_encode(&tx, original, sizeof(original));
    TEST_ASSERT(enc_res == JCAPEX_OK, "Encode ok");

    uint32_t rejections = 0;
    for (size_t byte_idx = 0; byte_idx < JCAPEX_PACKET_SIZE; byte_idx++) {
        for (int bit = 0; bit < 8; bit++) {
            uint8_t corrupted[JCAPEX_PACKET_SIZE];
            memcpy(corrupted, original, JCAPEX_PACKET_SIZE);
            corrupted[byte_idx] ^= (uint8_t)(1u << bit);

            JCApexPacket rx;
            JCApexResult res = jcapex_decode(corrupted, JCAPEX_PACKET_SIZE, &rx);

            if (byte_idx < 2 && (corrupted[0] != JCAPEX_MAGIC0 || corrupted[1] != JCAPEX_MAGIC1)) {
                TEST_ASSERT(res == JCAPEX_ERR_BAD_MAGIC, "Bad magic rejected");
            } else if (byte_idx == 2 && corrupted[2] != JCAPEX_PROTOCOL_VERSION) {
                TEST_ASSERT(res == JCAPEX_ERR_BAD_VERSION, "Bad version rejected");
            } else {
                TEST_ASSERT(res == JCAPEX_ERR_BAD_CRC, "Corrupted CRC rejected");
            }
            rejections++;
        }
    }

    TEST_ASSERT(rejections == JCAPEX_PACKET_SIZE * 8, "All 320 single-bit flips tested");
    std::cout << "  [PASS] Single-bit corruption detection verified (" << rejections << " flips rejected).\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 3: Length & Buffer Boundary Protection
// ----------------------------------------------------------------------------
static bool test_boundary_protection() {
    std::cout << "[RUN] test_boundary_protection...\n";

    JCApexPacket tx;
    memset(&tx, 0, sizeof(tx));
    uint8_t buffer[JCAPEX_PACKET_SIZE];
    jcapex_encode(&tx, buffer, sizeof(buffer));

    // Null checks
    JCApexPacket rx;
    TEST_ASSERT(jcapex_decode(nullptr, JCAPEX_PACKET_SIZE, &rx) == JCAPEX_ERR_NULL, "Null buffer rejected");
    TEST_ASSERT(jcapex_decode(buffer, JCAPEX_PACKET_SIZE, nullptr) == JCAPEX_ERR_NULL, "Null out rejected");
    TEST_ASSERT(jcapex_encode(nullptr, buffer, sizeof(buffer)) == JCAPEX_ERR_NULL, "Null in rejected");
    TEST_ASSERT(jcapex_encode(&tx, nullptr, sizeof(buffer)) == JCAPEX_ERR_NULL, "Null out buffer rejected");

    // Undersized buffer for encode
    TEST_ASSERT(jcapex_encode(&tx, buffer, JCAPEX_PACKET_SIZE - 1) == JCAPEX_ERR_BAD_LEN, "Encode undersize rejected");

    // Corrupted packet lengths for decode
    for (size_t len = 0; len < JCAPEX_PACKET_SIZE; len++) {
        TEST_ASSERT(jcapex_decode(buffer, len, &rx) == JCAPEX_ERR_BAD_LEN, "Truncated decode rejected");
    }
    TEST_ASSERT(jcapex_decode(buffer, JCAPEX_PACKET_SIZE + 1, &rx) == JCAPEX_ERR_BAD_LEN, "Oversized decode rejected");

    std::cout << "  [PASS] Boundary protection verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 4: Piecewise-Linear Calibration Table Math
// ----------------------------------------------------------------------------
static bool test_calibration_table() {
    std::cout << "[RUN] test_calibration_table...\n";

    JCApexCalTable table;
    memset(&table, 0, sizeof(table));
    table.count = 4;
    table.table_version = JCAPEX_CAL_TABLE_VERSION;
    table.sampling_cfg_ver = JCAPEX_CAL_SAMPLING_CFG_VER;
    table.cal_id = 1;

    // 4 points (raw_mv -> true_v_x100)
    // 1626 mV -> 30.00 V (3000)
    // 2168 mV -> 40.00 V (4000)
    // 2602 mV -> 48.00 V (4800)
    // 2927 mV -> 54.00 V (5400)
    table.points[0] = { 1626, 3000 };
    table.points[1] = { 2168, 4000 };
    table.points[2] = { 2602, 4800 };
    table.points[3] = { 2927, 5400 };

    jcapex_cal_seal(&table);
    TEST_ASSERT(jcapex_cal_valid(&table), "Table CRC and header must be valid");

    // Exact node matches
    TEST_ASSERT(approx_equal(jcapex_cal_lookup(&table, 1626), 30.0f, 0.05f), "Node 0 match");
    TEST_ASSERT(approx_equal(jcapex_cal_lookup(&table, 2168), 40.0f, 0.05f), "Node 1 match");
    TEST_ASSERT(approx_equal(jcapex_cal_lookup(&table, 2602), 48.0f, 0.05f), "Node 2 match");
    TEST_ASSERT(approx_equal(jcapex_cal_lookup(&table, 2927), 54.0f, 0.05f), "Node 3 match");

    // Interior linear interpolation: midpoint between 40V and 48V
    // mid mV = (2168 + 2602) / 2 = 2385 -> 44.0V
    float v_mid = jcapex_cal_lookup(&table, 2385);
    TEST_ASSERT(approx_equal(v_mid, 44.0f, 0.1f), "Midpoint interpolation 44.0V match");

    // Extrapolation below node 0: 1084 mV -> approx 20.0 V
    float v_low = jcapex_cal_lookup(&table, 1084);
    TEST_ASSERT(approx_equal(v_low, 20.0f, 0.25f), "Lower extrapolation match");

    // Extrapolation above node 3: 3100 mV
    float v_high = jcapex_cal_lookup(&table, 3100);
    TEST_ASSERT(v_high > 54.0f && v_high < 60.0f, "Upper extrapolation reasonable");

    // Corrupted CRC check
    table.crc16 ^= 0x1234;
    TEST_ASSERT(!jcapex_cal_valid(&table), "Corrupted CRC fails validation");
    TEST_ASSERT(jcapex_cal_lookup(&table, 2602) < 0.0f, "Invalid table returns negative");

    std::cout << "  [PASS] Piecewise-linear calibration math verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 5: Link Tracking, Loss Percentage & Reboot Handling
// ----------------------------------------------------------------------------
static bool test_link_tracking() {
    std::cout << "[RUN] test_link_tracking...\n";

    JCApexLinkStats stats;
    jcapex_link_init(&stats);

    // Initial packet
    uint32_t gap0 = jcapex_link_feed(&stats, 100, 1);
    TEST_ASSERT(gap0 == 0, "First packet has no gap");
    TEST_ASSERT(stats.rx_ok == 1, "rx_ok == 1");
    TEST_ASSERT(stats.expected == 1, "expected == 1");
    TEST_ASSERT(approx_equal(jcapex_link_loss_pct(&stats), 0.0f), "0% loss initially");

    // Consecutive packets: 101, 102
    jcapex_link_feed(&stats, 101, 1);
    jcapex_link_feed(&stats, 102, 1);
    TEST_ASSERT(stats.rx_ok == 3, "rx_ok == 3");
    TEST_ASSERT(stats.gaps == 0, "No gaps yet");
    TEST_ASSERT(approx_equal(jcapex_link_loss_pct(&stats), 0.0f), "0% loss");

    // Packet drop: skip 103, arrive at 104 (1 missing)
    uint32_t gap1 = jcapex_link_feed(&stats, 104, 1);
    TEST_ASSERT(gap1 == 1, "Gap of 1 detected");
    TEST_ASSERT(stats.gaps == 1, "Total gaps == 1");
    TEST_ASSERT(stats.expected == 5, "Total expected == 5");
    TEST_ASSERT(approx_equal(jcapex_link_loss_pct(&stats), 20.0f), "20% loss (1/5)");

    // Transmitter reboot: boot counter increments to 2, sequence restarts at 0
    uint32_t gap_reboot = jcapex_link_feed(&stats, 0, 2);
    TEST_ASSERT(gap_reboot == 0, "Reboot epoch reset creates no false loss");
    TEST_ASSERT(stats.rx_reboots == 1, "Reboot detected");
    TEST_ASSERT(stats.boot == 2, "Boot counter updated to 2");

    // 16-bit sequence wraparound test: from 65534 to 1 (missing 65535 and 0 -> 2 lost)
    jcapex_link_init(&stats);
    jcapex_link_feed(&stats, 65534, 1);
    uint32_t wrap_gap = jcapex_link_feed(&stats, 1, 1);
    TEST_ASSERT(wrap_gap == 2, "16-bit sequence wraparound correctly calculated 2 lost");

    std::cout << "  [PASS] Link tracking, loss percentage & reboot handling verified.\n";
    return true;
}

// ----------------------------------------------------------------------------
// Test 6: Legacy Voltage Conversion & LoRa Airtime Math
// ----------------------------------------------------------------------------
static bool test_legacy_math_and_airtime() {
    std::cout << "[RUN] test_legacy_math_and_airtime...\n";

    // Divider check: 820k / 47k divider ratio ~= 18.4468
    float raw_pack_v = jcapex_raw_to_pack_v(2600); // 2.6V on pin -> ~47.96V
    TEST_ASSERT(approx_equal(raw_pack_v, 47.96f, 0.1f), "Divider ratio conversion");

    // Legacy calibration formula: pack_v * 1.083333 - 0.425
    float legacy_v = jcapex_legacy_calibrate(raw_pack_v);
    float expected_v = (raw_pack_v * 1.083333f) - 0.425f;
    TEST_ASSERT(approx_equal(legacy_v, expected_v, 0.01f), "Legacy formula matches director baseline");

    // LoRa Airtime math for SX1262: 40 bytes @ 905.2MHz, BW=250kHz, SF9, CR=4/7 (cr_den=7)
    // Preamble = 8 -> 12.25 symbols * 2.048ms = 25.088ms
    // Payload = 40B -> ceil((320 - 36 + 28 + 16) / 36) * 7 + 8 = 10 * 7 + 8 = 78 symbols * 2.048ms = 159.744ms
    // Total airtime = 25.088 + 159.744 = 184.832 ms
    float airtime_40b = jcapex_airtime_ms(250.0f, 9, 7, 8, 40);
    TEST_ASSERT(approx_equal(airtime_40b, 184.83f, 0.5f), "Airtime for 40B @ SF9/BW250/CR4/7 should be ~184.8ms");

    // Duty cycle at 1000ms interval: ~18.5%
    float duty_1s = jcapex_duty_pct(airtime_40b, 1000);
    TEST_ASSERT(approx_equal(duty_1s, 18.48f, 0.5f), "Duty cycle ~18.5% @ 1Hz");

    // Duty cycle at 1500ms interval: ~12.3%
    float duty_1_5s = jcapex_duty_pct(airtime_40b, 1500);
    TEST_ASSERT(approx_equal(duty_1_5s, 12.32f, 0.5f), "Duty cycle ~12.3% @ 1.5s");

    std::cout << "  [PASS] Legacy math and LoRa airtime verified (Airtime=" 
              << airtime_40b << " ms, Duty@1s=" << duty_1s << "%).\n";
    return true;
}

// ----------------------------------------------------------------------------
// Main Runner
// ----------------------------------------------------------------------------
int main() {
    std::cout << "========================================================\n";
    std::cout << "JC-APEX PROTOCOL v3.0 HOST UNIT TEST SUITE (FROZEN HW)\n";
    std::cout << "========================================================\n";

    bool all_ok = true;
    all_ok &= test_packet_encode_decode();
    all_ok &= test_crc_bit_flips();
    all_ok &= test_boundary_protection();
    all_ok &= test_calibration_table();
    all_ok &= test_link_tracking();
    all_ok &= test_legacy_math_and_airtime();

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
