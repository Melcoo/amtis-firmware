#include <unity.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/ubx_protocol.h"
#include "telemetry_types.h"

namespace {

struct Capture {
    uint32_t telemetry_count = 0u;
    amtis::TelemetryRecordV2 last{};
    uint32_t ack_count = 0u;
    uint8_t ack_cls = 0u;
    uint8_t ack_id = 0u;
    bool ack_ok = false;
};

void on_telemetry(void* ctx, const amtis::TelemetryRecordV2& rec) {
    Capture* cap = static_cast<Capture*>(ctx);
    if (cap != nullptr) {
        cap->last = rec;
        cap->telemetry_count += 1u;
    }
}

void on_ack(void* ctx, uint8_t cls, uint8_t id, bool acked) {
    Capture* cap = static_cast<Capture*>(ctx);
    if (cap != nullptr) {
        cap->ack_count += 1u;
        cap->ack_cls = cls;
        cap->ack_id = id;
        cap->ack_ok = acked;
    }
}

uint8_t hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return static_cast<uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<uint8_t>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<uint8_t>(c - 'A' + 10);
    }
    return 0u;
}

std::vector<uint8_t> parse_hex(const char* hex) {
    std::vector<uint8_t> out;
    const size_t n = std::strlen(hex);
    out.reserve(n / 2u);
    for (size_t i = 0u; i + 1u < n; i += 2u) {
        const uint8_t hi = hex_nibble(hex[i]);
        const uint8_t lo = hex_nibble(hex[i + 1u]);
        out.push_back(static_cast<uint8_t>((static_cast<uint32_t>(hi) << 4) |
                                           static_cast<uint32_t>(lo)));
    }
    return out;
}

void append_frame(std::vector<uint8_t>& out, uint8_t cls, uint8_t id,
                  const uint8_t* payload, size_t len) {
    out.push_back(0xB5u);
    out.push_back(0x62u);
    uint8_t a = 0u;
    uint8_t b = 0u;
    auto add = [&out, &a, &b](uint8_t v) {
        a = static_cast<uint8_t>(a + v);
        b = static_cast<uint8_t>(b + a);
        out.push_back(v);
    };
    add(cls);
    add(id);
    add(static_cast<uint8_t>(len & 0xFFu));
    add(static_cast<uint8_t>((len >> 8u) & 0xFFu));
    for (size_t i = 0u; i < len; ++i) {
        add(payload[i]);
    }
    out.push_back(a);
    out.push_back(b);
}

int64_t civil_days(int y, int m, int d) {
    return amtis::days_from_civil(static_cast<int32_t>(y), static_cast<uint8_t>(m),
                                  static_cast<uint8_t>(d));
}

bool utc_ms(int y, int mo, int d, int hh, int mm, int ss, int32_t nano, uint64_t& out) {
    return amtis::ubx_utc_to_unix_ms(static_cast<uint16_t>(y), static_cast<uint8_t>(mo),
                                     static_cast<uint8_t>(d), static_cast<uint8_t>(hh),
                                     static_cast<uint8_t>(mm), static_cast<uint8_t>(ss), nano,
                                     out);
}

const char* kCfgValsetFrameHex =
    "b562068a2c000003000021001120040100213064000200213001000100524000c201000100741001"
    "020074100007009120013a6a";

const char* kNavPvtFrameHex =
    "b56201075c00e8030000ea0701010000000700000000000000000321000cd830a40c68ba441b084c"
    "0100084c0100dc050000000000000000000000000000000000003430000040548900000000000000"
    "00007b000000000000000000000000000000396e";

const char* kTelemetryRawHex =
    "00a8da769b01000068ba441bd830a40c084c0100d204282396007b001d0c4977";

const char* kNoiseNmea = "$GNGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";

void test_build_m10_valset_frame_matches_contract() {
    const std::vector<uint8_t> expected = parse_hex(kCfgValsetFrameHex);
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(expected.size()));

    uint8_t out[64] = {};
    const size_t n = amtis::build_m10_valset_frame(out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(n));
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), out, expected.size());

    TEST_ASSERT_EQUAL_UINT8(0xB5u, out[0]);
    TEST_ASSERT_EQUAL_UINT8(0x62u, out[1]);
    TEST_ASSERT_EQUAL_UINT8(0x06u, out[2]);
    TEST_ASSERT_EQUAL_UINT8(0x8Au, out[3]);
    TEST_ASSERT_EQUAL_UINT8(44u, out[4]);
    TEST_ASSERT_EQUAL_UINT8(0u, out[5]);
    TEST_ASSERT_EQUAL_UINT8(0u, out[6]);
    TEST_ASSERT_EQUAL_UINT8(0x03u, out[7]);
    TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(out[7] & 0x04u));

    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(
                                     amtis::build_m10_valset_frame(nullptr, sizeof(out))));
    uint8_t too_small[51] = {};
    TEST_ASSERT_EQUAL_UINT32(
        0u, static_cast<uint32_t>(amtis::build_m10_valset_frame(too_small, sizeof(too_small))));
}

void test_build_m10_valset_is_not_legacy_cfg() {
    uint8_t out[64] = {};
    const size_t n = amtis::build_m10_valset_frame(out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(n));
    TEST_ASSERT_EQUAL_UINT8(0x06u, out[2]);
    TEST_ASSERT_EQUAL_UINT8(0x8Au, out[3]);
    TEST_ASSERT_EQUAL_UINT8(0u, out[6]);
    TEST_ASSERT_EQUAL_UINT8(0u, out[8]);
    TEST_ASSERT_EQUAL_UINT8(0u, out[9]);
}

void test_nav_pvt_decodes_to_contract_record() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);
    const std::vector<uint8_t> raw = parse_hex(kTelemetryRawHex);
    TEST_ASSERT_EQUAL_UINT32(100u, static_cast<uint32_t>(frame.size()));
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(raw.size()));

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(frame.data(), frame.size());

    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_MEMORY(raw.data(), &cap.last, raw.size());
    TEST_ASSERT_EQUAL_UINT64(1767225600000ULL, cap.last.unix_ms);
    TEST_ASSERT_EQUAL_INT32(457489000, cap.last.lat_e7);
    TEST_ASSERT_EQUAL_INT32(212087000, cap.last.lon_e7);
    TEST_ASSERT_EQUAL_INT32(85000, cap.last.alt_mm);
    TEST_ASSERT_EQUAL_UINT16(1234u, cap.last.speed_cms);
    TEST_ASSERT_EQUAL_UINT16(9000u, cap.last.heading_cdeg);
    TEST_ASSERT_EQUAL_UINT16(150u, cap.last.hacc_cm);
    TEST_ASSERT_EQUAL_UINT16(123u, cap.last.pdop_c);
    TEST_ASSERT_EQUAL_UINT8(29u, cap.last.fix_flags);
    TEST_ASSERT_EQUAL_UINT8(12u, cap.last.sats);
    TEST_ASSERT_EQUAL_UINT32(0u, parser.uart_rx_drops());
}

void test_nav_pvt_decodes_with_single_byte_fragmentation() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);
    const std::vector<uint8_t> raw = parse_hex(kTelemetryRawHex);

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    for (size_t i = 0u; i < frame.size(); ++i) {
        parser.feed_byte(frame[i]);
    }

    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_MEMORY(raw.data(), &cap.last, raw.size());
    TEST_ASSERT_EQUAL_UINT32(0u, parser.uart_rx_drops());
}

void test_resync_after_repeated_sync_byte() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);
    const std::vector<uint8_t> raw = parse_hex(kTelemetryRawHex);

    std::vector<uint8_t> stream;
    stream.push_back(0xB5u);
    stream.insert(stream.end(), frame.begin(), frame.end());

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(stream.data(), stream.size());

    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_MEMORY(raw.data(), &cap.last, raw.size());
    TEST_ASSERT_EQUAL_UINT32(0u, parser.uart_rx_drops());
}

void test_resync_after_nmea_noise() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);
    const std::vector<uint8_t> raw = parse_hex(kTelemetryRawHex);

    const std::string noise(kNoiseNmea);
    std::vector<uint8_t> stream;
    stream.reserve(noise.size() + frame.size());
    for (size_t i = 0u; i < noise.size(); ++i) {
        stream.push_back(static_cast<uint8_t>(noise[i]));
    }
    stream.insert(stream.end(), frame.begin(), frame.end());

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(stream.data(), stream.size());

    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_MEMORY(raw.data(), &cap.last, raw.size());
    TEST_ASSERT_EQUAL_UINT32(0u, parser.uart_rx_drops());
}

void test_bad_fletcher_checksum_is_dropped() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);

    std::vector<uint8_t> bad = frame;
    bad.back() = static_cast<uint8_t>(bad.back() ^ 0xFFu);

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(bad.data(), bad.size());

    TEST_ASSERT_EQUAL_UINT32(0u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_UINT32(1u, parser.uart_rx_drops());

    parser.feed(frame.data(), frame.size());
    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_UINT32(1u, parser.uart_rx_drops());
}

void test_oversized_payload_is_dropped_and_counted() {
    const std::vector<uint8_t> frame = parse_hex(kNavPvtFrameHex);
    const std::vector<uint8_t> raw = parse_hex(kTelemetryRawHex);

    const uint8_t oversize_header[6] = {0xB5u, 0x62u, 0x01u, 0x07u, 0x81u, 0x00u};
    std::vector<uint8_t> stream(oversize_header, oversize_header + sizeof(oversize_header));
    for (uint32_t i = 0u; i < 131u; ++i) {
        stream.push_back(0x00u);
    }
    stream.insert(stream.end(), frame.begin(), frame.end());

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(stream.data(), stream.size());

    TEST_ASSERT_EQUAL_UINT32(1u, parser.uart_rx_drops());
    TEST_ASSERT_EQUAL_UINT32(1u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_MEMORY(raw.data(), &cap.last, raw.size());
}

void test_ack_ack_is_dispatched() {
    const uint8_t payload[2] = {0x06u, 0x8Au};
    std::vector<uint8_t> frame;
    const uint8_t ack_cls = 0x05u;
    const uint8_t ack_id = 0x01u;
    append_frame(frame, ack_cls, ack_id, payload, sizeof(payload));

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(frame.data(), frame.size());

    TEST_ASSERT_EQUAL_UINT32(0u, cap.telemetry_count);
    TEST_ASSERT_EQUAL_UINT32(1u, cap.ack_count);
    TEST_ASSERT_EQUAL_UINT8(0x06u, cap.ack_cls);
    TEST_ASSERT_EQUAL_UINT8(0x8Au, cap.ack_id);
    TEST_ASSERT_TRUE(cap.ack_ok);
    TEST_ASSERT_TRUE(parser.last_ack() == amtis::UbxAckState::ACK);
}

void test_ack_nak_is_dispatched() {
    const uint8_t payload[2] = {0x06u, 0x8Au};
    std::vector<uint8_t> frame;
    const uint8_t nak_cls = 0x05u;
    const uint8_t nak_id = 0x00u;
    append_frame(frame, nak_cls, nak_id, payload, sizeof(payload));

    Capture cap;
    amtis::UbxParser parser(amtis::UbxParseCallbacks{&on_telemetry, &on_ack, &cap});
    parser.feed(frame.data(), frame.size());

    TEST_ASSERT_EQUAL_UINT32(1u, cap.ack_count);
    TEST_ASSERT_FALSE(cap.ack_ok);
    TEST_ASSERT_TRUE(parser.last_ack() == amtis::UbxAckState::NAK);
}

void test_days_from_civil_leap_years() {
    TEST_ASSERT_EQUAL_INT64(0, civil_days(1970, 1, 1));
    TEST_ASSERT_EQUAL_INT64(11016, civil_days(2000, 2, 29));
    TEST_ASSERT_EQUAL_INT64(11017, civil_days(2000, 3, 1));
    TEST_ASSERT_EQUAL_INT64(19782, civil_days(2024, 2, 29));
    TEST_ASSERT_EQUAL_INT64(19783, civil_days(2024, 3, 1));
    TEST_ASSERT_EQUAL_INT64(47540, civil_days(2100, 2, 28));
    TEST_ASSERT_EQUAL_INT64(47541, civil_days(2100, 3, 1));
}

void test_utc_nano_negative_borrow() {
    const uint64_t base = 1767225600000ULL;
    uint64_t ms = 0u;

    TEST_ASSERT_TRUE(utc_ms(2026, 1, 1, 0, 0, 0, 0, ms));
    TEST_ASSERT_EQUAL_UINT64(base, ms);

    TEST_ASSERT_TRUE(utc_ms(2026, 1, 1, 0, 0, 0, -1, ms));
    TEST_ASSERT_EQUAL_UINT64(base - 1u, ms);

    TEST_ASSERT_TRUE(utc_ms(2026, 1, 1, 0, 0, 0, -1500000, ms));
    TEST_ASSERT_EQUAL_UINT64(base - 2u, ms);

    TEST_ASSERT_TRUE(utc_ms(2026, 1, 1, 0, 0, 0, 500000000, ms));
    TEST_ASSERT_EQUAL_UINT64(base + 500u, ms);

    TEST_ASSERT_FALSE(utc_ms(2026, 13, 1, 0, 0, 0, 0, ms));
    TEST_ASSERT_FALSE(utc_ms(2026, 1, 1, 24, 0, 0, 0, ms));
}

void verify_fletcher_checksum(const uint8_t* frame, size_t len) {
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(8u, static_cast<uint32_t>(len));
    uint8_t a = 0u;
    uint8_t b = 0u;
    for (size_t i = 2u; i + 2u < len; ++i) {
        a = static_cast<uint8_t>(a + frame[i]);
        b = static_cast<uint8_t>(b + a);
    }
    TEST_ASSERT_EQUAL_UINT8(a, frame[len - 2u]);
    TEST_ASSERT_EQUAL_UINT8(b, frame[len - 1u]);
}

void test_build_m10_valset_rate_variants() {
    uint8_t out_5hz[64] = {};
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(
                                       amtis::build_m10_valset_frame(out_5hz, sizeof(out_5hz), 200u)));
    TEST_ASSERT_EQUAL_UINT8(0xC8u, out_5hz[19]); // 200 LE low byte
    TEST_ASSERT_EQUAL_UINT8(0x00u, out_5hz[20]);
    verify_fletcher_checksum(out_5hz, 52u);

    uint8_t out_2hz[64] = {};
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(
                                       amtis::build_m10_valset_frame(out_2hz, sizeof(out_2hz), 500u)));
    TEST_ASSERT_EQUAL_UINT8(0xF4u, out_2hz[19]); // 500 = 0x01F4 LE
    TEST_ASSERT_EQUAL_UINT8(0x01u, out_2hz[20]);
    verify_fletcher_checksum(out_2hz, 52u);

    uint8_t out_1hz[64] = {};
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(
                                       amtis::build_m10_valset_frame(out_1hz, sizeof(out_1hz), 1000u)));
    TEST_ASSERT_EQUAL_UINT8(0xE8u, out_1hz[19]); // 1000 = 0x03E8 LE
    TEST_ASSERT_EQUAL_UINT8(0x03u, out_1hz[20]);
    verify_fletcher_checksum(out_1hz, 52u);

    uint8_t out_bad[64] = {};
    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(
                                      amtis::build_m10_valset_frame(out_bad, sizeof(out_bad), 0u)));
    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(
                                      amtis::build_m10_valset_frame(out_bad, sizeof(out_bad), 250u)));
    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(
                                      amtis::build_m10_valset_frame(out_bad, sizeof(out_bad), 50u)));
}

void test_gnss_rate_conversion_helpers() {
    TEST_ASSERT_EQUAL_UINT16(1000u, amtis::gnss_rate_hz_to_meas_ms(1u));
    TEST_ASSERT_EQUAL_UINT16(500u, amtis::gnss_rate_hz_to_meas_ms(2u));
    TEST_ASSERT_EQUAL_UINT16(200u, amtis::gnss_rate_hz_to_meas_ms(5u));
    TEST_ASSERT_EQUAL_UINT16(100u, amtis::gnss_rate_hz_to_meas_ms(10u));
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::gnss_rate_hz_to_meas_ms(3u));

    TEST_ASSERT_EQUAL_UINT8(10u, amtis::gnss_meas_ms_to_rate_hz(100u));
    TEST_ASSERT_EQUAL_UINT8(5u, amtis::gnss_meas_ms_to_rate_hz(200u));
    TEST_ASSERT_EQUAL_UINT8(2u, amtis::gnss_meas_ms_to_rate_hz(500u));
    TEST_ASSERT_EQUAL_UINT8(1u, amtis::gnss_meas_ms_to_rate_hz(1000u));
    TEST_ASSERT_EQUAL_UINT8(0u, amtis::gnss_meas_ms_to_rate_hz(250u));
}

} // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_build_m10_valset_frame_matches_contract);
    RUN_TEST(test_build_m10_valset_is_not_legacy_cfg);
    RUN_TEST(test_nav_pvt_decodes_to_contract_record);
    RUN_TEST(test_nav_pvt_decodes_with_single_byte_fragmentation);
    RUN_TEST(test_resync_after_repeated_sync_byte);
    RUN_TEST(test_resync_after_nmea_noise);
    RUN_TEST(test_bad_fletcher_checksum_is_dropped);
    RUN_TEST(test_oversized_payload_is_dropped_and_counted);
    RUN_TEST(test_ack_ack_is_dispatched);
    RUN_TEST(test_ack_nak_is_dispatched);
    RUN_TEST(test_days_from_civil_leap_years);
    RUN_TEST(test_utc_nano_negative_borrow);
    RUN_TEST(test_build_m10_valset_rate_variants);
    RUN_TEST(test_gnss_rate_conversion_helpers);
    return UNITY_END();
}