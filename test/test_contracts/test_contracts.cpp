#include <unity.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "board_pins.h"
#include "crc16.h"
#include "hal/hal_interfaces.h"
#include "telemetry_pack.h"
#include "telemetry_types.h"
#include "tiny_json.h"

namespace {

const tinyjson::Value& vectors() {
    static std::string text;
    static tinyjson::Value root;
    static bool loaded = false;
    if (!loaded) {
        const char* candidates[] = {
            "contracts/telemetry_v2_vectors.json",
            "../contracts/telemetry_v2_vectors.json",
            "../../contracts/telemetry_v2_vectors.json",
            "../../../contracts/telemetry_v2_vectors.json",
        };
        bool found = false;
        for (const char* path : candidates) {
            std::ifstream in(path, std::ios::binary);
            if (in.is_open()) {
                text.assign(std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>());
                found = true;
                break;
            }
        }
        if (!found) {
            TEST_FAIL_MESSAGE("telemetry_v2_vectors.json not found; tried contracts/, ../contracts/, ../../contracts/, ../../../contracts/");
        }
        try {
            root = tinyjson::parse(text);
        } catch (const std::exception& ex) {
            TEST_FAIL_MESSAGE(ex.what());
        }
        loaded = true;
    }
    return root;
}

const tinyjson::Value& field(const tinyjson::Value& obj, const char* key) {
    const tinyjson::Value* found = obj.find(key);
    if (found == nullptr) {
        TEST_FAIL_MESSAGE(key);
    }
    return *found;
}

std::int64_t ifield(const tinyjson::Value& obj, const char* key) {
    return field(obj, key).as_int();
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

std::vector<uint8_t> decode_hex(const std::string& hex) {
    if ((hex.size() % 2u) != 0u) {
        TEST_FAIL_MESSAGE("odd-length hex string in contract");
    }
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2u);
    for (std::size_t i = 0; i < hex.size(); i += 2u) {
        const int hi = hex_digit(hex[i]);
        const int lo = hex_digit(hex[i + 1u]);
        if (hi < 0 || lo < 0) {
            TEST_FAIL_MESSAGE("invalid hex digit in contract");
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<unsigned int>(p[0]) |
                                 (static_cast<unsigned int>(p[1]) << 8));
}

uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int32_t rd_i32(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32(p));
}

void fletcher(const uint8_t* data, std::size_t len, uint8_t& ck_a, uint8_t& ck_b) {
    uint32_t a = 0;
    uint32_t b = 0;
    for (std::size_t i = 0; i < len; ++i) {
        a += static_cast<uint32_t>(data[i]);
        b += a;
    }
    ck_a = static_cast<uint8_t>(a & 0xFFu);
    ck_b = static_cast<uint8_t>(b & 0xFFu);
}

amtis::TelemetryRecordV2 build_telemetry(const tinyjson::Value& inputs) {
    amtis::TelemetryRecordV2 r{};
    r.unix_ms = static_cast<uint64_t>(ifield(inputs, "unix_ms"));
    r.lat_e7 = static_cast<int32_t>(ifield(inputs, "lat_e7"));
    r.lon_e7 = static_cast<int32_t>(ifield(inputs, "lon_e7"));
    r.alt_mm = static_cast<int32_t>(ifield(inputs, "alt_mm"));
    r.speed_cms = amtis::gspeed_mms_to_cms_clamped(
        static_cast<int32_t>(ifield(inputs, "gSpeed_mms")));
    r.heading_cdeg = amtis::headmot_e5_to_cdeg_normalized(
        static_cast<int32_t>(ifield(inputs, "headMot_e5")));
    r.hacc_cm = amtis::hacc_mm_to_cm_clamped(
        static_cast<uint32_t>(ifield(inputs, "hAcc_mm")));
    r.pdop_c = amtis::pdop_clamped(static_cast<uint32_t>(ifield(inputs, "pDOP_c")));
    r.fix_flags = amtis::pack_fix_flags(
        ifield(inputs, "gnssFixOK") != 0,
        ifield(inputs, "diffSoln") != 0,
        ifield(inputs, "headVehValid") != 0,
        static_cast<uint8_t>(ifield(inputs, "fixType")));
    r.sats = static_cast<uint8_t>(ifield(inputs, "sats"));
    return r;
}

amtis::DiagRecordV2 build_diag(const tinyjson::Value& v) {
    amtis::DiagRecordV2 d{};
    d.unix_ms = static_cast<uint64_t>(ifield(v, "unix_ms"));
    d.mcu_temp_c = static_cast<int8_t>(ifield(v, "mcu_temp_c"));
    d.reset_reason = static_cast<uint8_t>(ifield(v, "reset_reason"));
    d.free_sram_kb = static_cast<uint16_t>(ifield(v, "free_sram_kb"));
    d.rb_high_water = static_cast<uint16_t>(ifield(v, "rb_high_water"));
    d.storage_max_write_ms = static_cast<uint16_t>(ifield(v, "storage_max_write_ms"));
    d.uart_rx_drops = static_cast<uint16_t>(ifield(v, "uart_rx_drops"));
    d.storage_write_errors = static_cast<uint16_t>(ifield(v, "storage_write_errors"));
    d.uptime_sec = static_cast<uint32_t>(ifield(v, "uptime_sec"));
    d.housing_temp_c = static_cast<int8_t>(ifield(v, "housing_temp_c"));
    const std::vector<uint8_t> dbg = decode_hex(field(v, "reserved_debug_hex").as_string());
    TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(dbg.size()));
    std::memcpy(d.reserved_debug, dbg.data(), 3);
    d.record_type = static_cast<uint8_t>(ifield(v, "record_type"));
    d.reserved_flags = static_cast<uint8_t>(ifield(v, "reserved_flags"));
    return d;
}

void test_crc_vectors() {
    const std::vector<tinyjson::Value>& cases =
        field(vectors(), "crc16_ccitt_false").as_array();
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(cases.size()));
    for (const tinyjson::Value& c : cases) {
        std::vector<uint8_t> data;
        const tinyjson::Value* ascii = c.find("input_ascii");
        if (ascii != nullptr) {
            const std::string& s = ascii->as_string();
            for (char ch : s) {
                data.push_back(static_cast<uint8_t>(ch));
            }
        } else {
            data = decode_hex(field(c, "input_hex").as_string());
        }
        const uint16_t computed = data.empty()
            ? amtis::crc16_ccitt_false(nullptr, 0)
            : amtis::crc16_ccitt_false(data.data(), data.size());
        TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(c, "expected")), computed);
    }
}

void test_header_vector() {
    const tinyjson::Value& h = field(vectors(), "file_header_v2");
    amtis::FileHeaderV2 header{};
    const std::string& magic = field(h, "magic").as_string();
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(magic.size()));
    std::memcpy(header.magic, magic.data(), 4);
    header.schema_ver = static_cast<uint8_t>(ifield(h, "schema_ver"));
    header.record_size = static_cast<uint8_t>(ifield(h, "record_size"));
    const std::vector<uint8_t> mac = decode_hex(field(h, "device_mac_hex").as_string());
    TEST_ASSERT_EQUAL_UINT32(6u, static_cast<uint32_t>(mac.size()));
    std::memcpy(header.device_mac, mac.data(), 6);
    header.boot_count = static_cast<uint32_t>(ifield(h, "boot_count"));
    header.start_unix_ms = static_cast<uint64_t>(ifield(h, "start_unix_ms"));
    header.fw_git_hash = static_cast<uint32_t>(ifield(h, "fw_git_hash"));
    header.boot_temp_c = static_cast<int8_t>(ifield(h, "boot_temp_c"));
    header.max_temp_c = static_cast<int8_t>(ifield(h, "max_temp_c"));
    amtis::seal_file_header(header);
    const std::vector<uint8_t> expected = decode_hex(field(h, "raw_hex").as_string());
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(expected.size()));
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), &header, 32);
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&header);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(bytes));
    const std::vector<uint8_t> crc_bytes = decode_hex(field(h, "crc16_hex").as_string());
    TEST_ASSERT_EQUAL_MEMORY(crc_bytes.data(), bytes + 30, 2);
}

void test_telemetry_vectors() {
    const std::vector<tinyjson::Value>& cases =
        field(vectors(), "telemetry_record_v2").as_array();
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(cases.size()));
    for (const tinyjson::Value& c : cases) {
        const tinyjson::Value& inputs = field(c, "inputs");
        const tinyjson::Value& expected = field(c, "expected");
        amtis::TelemetryRecordV2 r = build_telemetry(inputs);
        TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(expected, "speed_cms")), r.speed_cms);
        TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(expected, "heading_cdeg")), r.heading_cdeg);
        TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(expected, "hacc_cm")), r.hacc_cm);
        TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(expected, "pdop_c")), r.pdop_c);
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(ifield(expected, "fix_flags")), r.fix_flags);
        amtis::seal_telemetry_record(r);
        const std::vector<uint8_t> raw = decode_hex(field(c, "raw_hex").as_string());
        TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(raw.size()));
        TEST_ASSERT_EQUAL_MEMORY(raw.data(), &r, 32);
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&r);
        TEST_ASSERT_EQUAL_HEX8(0x00, bytes[28] & 0x80u);
        TEST_ASSERT_TRUE(amtis::verify_block_crc(bytes));
        TEST_ASSERT_FALSE(amtis::is_diag_block(bytes));
        const std::vector<uint8_t> crc_bytes = decode_hex(field(c, "crc16_hex").as_string());
        TEST_ASSERT_EQUAL_MEMORY(crc_bytes.data(), bytes + 30, 2);
    }
}

void test_clamp_edges() {
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::gspeed_mms_to_cms_clamped(INT32_MIN));
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::gspeed_mms_to_cms_clamped(-1));
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::gspeed_mms_to_cms_clamped(0));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::gspeed_mms_to_cms_clamped(INT32_MAX));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::gspeed_mms_to_cms_clamped(655350));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::gspeed_mms_to_cms_clamped(655360));
    TEST_ASSERT_EQUAL_UINT16(1234u, amtis::gspeed_mms_to_cms_clamped(12340));

    TEST_ASSERT_EQUAL_UINT16(0u, amtis::hacc_mm_to_cm_clamped(0u));
    TEST_ASSERT_EQUAL_UINT16(150u, amtis::hacc_mm_to_cm_clamped(1500u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::hacc_mm_to_cm_clamped(655350u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::hacc_mm_to_cm_clamped(655360u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::hacc_mm_to_cm_clamped(UINT32_MAX));

    TEST_ASSERT_EQUAL_UINT16(0u, amtis::pdop_clamped(0u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::pdop_clamped(65535u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::pdop_clamped(65536u));
    TEST_ASSERT_EQUAL_UINT16(65535u, amtis::pdop_clamped(UINT32_MAX));

    TEST_ASSERT_EQUAL_UINT16(12516u, amtis::headmot_e5_to_cdeg_normalized(INT32_MIN));
    TEST_ASSERT_EQUAL_UINT16(23483u, amtis::headmot_e5_to_cdeg_normalized(INT32_MAX));
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::headmot_e5_to_cdeg_normalized(0));
    TEST_ASSERT_EQUAL_UINT16(0u, amtis::headmot_e5_to_cdeg_normalized(36000000));
    TEST_ASSERT_EQUAL_UINT16(35999u, amtis::headmot_e5_to_cdeg_normalized(35999999));
    TEST_ASSERT_EQUAL_UINT16(35999u, amtis::headmot_e5_to_cdeg_normalized(-1));
    TEST_ASSERT_EQUAL_UINT16(35000u, amtis::headmot_e5_to_cdeg_normalized(-1000000));
    TEST_ASSERT_EQUAL_UINT16(9000u, amtis::headmot_e5_to_cdeg_normalized(9000000));

    TEST_ASSERT_EQUAL_HEX8(0x1Du, amtis::pack_fix_flags(true, false, true, 3));
    TEST_ASSERT_EQUAL_HEX8(0x3Fu, amtis::pack_fix_flags(true, true, true, 7));
    TEST_ASSERT_EQUAL_HEX8(0x3Fu, amtis::pack_fix_flags(true, true, true, 255));
    TEST_ASSERT_EQUAL_HEX8(0x00u, amtis::pack_fix_flags(false, false, false, 0));
    TEST_ASSERT_EQUAL_HEX8(0x38u, amtis::pack_fix_flags(false, false, false, 255));
}

void test_diag_vectors() {
    const std::vector<tinyjson::Value>& cases =
        field(vectors(), "diag_record_v2").as_array();
    TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(cases.size()));
    for (const tinyjson::Value& c : cases) {
        amtis::DiagRecordV2 d = build_diag(c);
        amtis::seal_diag_record(d);
        const std::vector<uint8_t> raw = decode_hex(field(c, "raw_hex").as_string());
        TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(raw.size()));
        TEST_ASSERT_EQUAL_MEMORY(raw.data(), &d, 32);
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&d);
        TEST_ASSERT_EQUAL_HEX8(0x80u, bytes[28] & 0x80u);
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(ifield(c, "record_type")), bytes[28]);
        TEST_ASSERT_TRUE(amtis::is_diag_block(bytes));
        TEST_ASSERT_TRUE(amtis::verify_block_crc(bytes));
        const std::vector<uint8_t> crc_bytes = decode_hex(field(c, "crc16_hex").as_string());
        TEST_ASSERT_EQUAL_MEMORY(crc_bytes.data(), bytes + 30, 2);
    }
}

void test_crc_corruption_and_discriminator() {
    const std::vector<tinyjson::Value>& telemetry =
        field(vectors(), "telemetry_record_v2").as_array();
    amtis::TelemetryRecordV2 r = build_telemetry(field(telemetry[0], "inputs"));
    amtis::seal_telemetry_record(r);
    uint8_t block[32];
    std::memcpy(block, &r, 32);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(block));
    TEST_ASSERT_FALSE(amtis::is_diag_block(block));
    block[10] = static_cast<uint8_t>(block[10] ^ 0xFFu);
    TEST_ASSERT_FALSE(amtis::verify_block_crc(block));

    const std::vector<tinyjson::Value>& diag =
        field(vectors(), "diag_record_v2").as_array();
    amtis::DiagRecordV2 d = build_diag(diag[0]);
    amtis::seal_diag_record(d);
    uint8_t diag_block[32];
    std::memcpy(diag_block, &d, 32);
    TEST_ASSERT_TRUE(amtis::is_diag_block(diag_block));
    TEST_ASSERT_TRUE(amtis::verify_block_crc(diag_block));

    uint8_t zeros[32] = {};
    TEST_ASSERT_FALSE(amtis::verify_block_crc(zeros));
    TEST_ASSERT_FALSE(amtis::is_diag_block(zeros));
    TEST_ASSERT_FALSE(amtis::verify_block_crc(nullptr));
    TEST_ASSERT_FALSE(amtis::is_diag_block(nullptr));
}

void test_seal_bit7() {
    amtis::TelemetryRecordV2 r{};
    r.unix_ms = 1767225600000ULL;
    r.fix_flags = 0x9D;
    amtis::seal_telemetry_record(r);
    TEST_ASSERT_EQUAL_HEX8(0x1Du, r.fix_flags);
    const uint8_t* rbytes = reinterpret_cast<const uint8_t*>(&r);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(rbytes));
    TEST_ASSERT_EQUAL_UINT16(amtis::crc16_ccitt_false(rbytes, 30), r.crc16);

    amtis::DiagRecordV2 d{};
    d.unix_ms = 1767225600000ULL;
    d.record_type = 0x01;
    amtis::seal_diag_record(d);
    TEST_ASSERT_EQUAL_HEX8(0x81u, d.record_type);
    const uint8_t* dbytes = reinterpret_cast<const uint8_t*>(&d);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(dbytes));
    TEST_ASSERT_EQUAL_UINT16(amtis::crc16_ccitt_false(dbytes, 30), d.crc16);

    amtis::FileHeaderV2 h{};
    h.header_crc16 = 0x1234;
    amtis::seal_file_header(h);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(reinterpret_cast<const uint8_t*>(&h)));
}

void test_ubx_vectors() {
    const std::vector<tinyjson::Value>& frames = field(vectors(), "ubx_vectors").as_array();
    TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(frames.size()));

    const tinyjson::Value& valset = frames[0];
    TEST_ASSERT_EQUAL_STRING("cfg_valset_m10", field(valset, "name").as_string().c_str());
    std::vector<uint8_t> frame = decode_hex(field(valset, "frame_hex").as_string());
    std::vector<uint8_t> payload = decode_hex(field(valset, "payload_hex").as_string());
    TEST_ASSERT_EQUAL_UINT32(52u, static_cast<uint32_t>(frame.size()));
    TEST_ASSERT_EQUAL_UINT32(44u, static_cast<uint32_t>(payload.size()));
    TEST_ASSERT_EQUAL_HEX8(0xB5u, frame[0]);
    TEST_ASSERT_EQUAL_HEX8(0x62u, frame[1]);
    TEST_ASSERT_EQUAL_HEX8(0x06u, frame[2]);
    TEST_ASSERT_EQUAL_HEX8(0x8Au, frame[3]);
    TEST_ASSERT_EQUAL_UINT16(44u, rd_u16(&frame[4]));
    TEST_ASSERT_EQUAL_MEMORY(payload.data(), &frame[6], 44);
    TEST_ASSERT_EQUAL_HEX8(0x00u, payload[0]);
    TEST_ASSERT_EQUAL_HEX8(0x03u, payload[1]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, payload[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, payload[3]);
    const std::vector<tinyjson::Value>& keys = field(valset, "keys").as_array();
    TEST_ASSERT_EQUAL_UINT32(7u, static_cast<uint32_t>(keys.size()));
    std::size_t off = 4;
    for (const tinyjson::Value& entry : keys) {
        const std::int64_t size = ifield(entry, "size");
        const std::int64_t value = ifield(entry, "value");
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(entry, "key")),
                                 rd_u32(&payload[off]));
        if (size == 1) {
            TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(value), payload[off + 4u]);
        } else if (size == 2) {
            TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(value), rd_u16(&payload[off + 4u]));
        } else if (size == 4) {
            TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(value), rd_u32(&payload[off + 4u]));
        } else {
            TEST_FAIL_MESSAGE("unexpected VALSET value size");
        }
        off += static_cast<std::size_t>(4 + size);
    }
    TEST_ASSERT_EQUAL_UINT32(44u, static_cast<uint32_t>(off));
    uint8_t ck_a = 0;
    uint8_t ck_b = 0;
    fletcher(&frame[2], 4u + 44u, ck_a, ck_b);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(valset, "ck_a")), ck_a);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(valset, "ck_b")), ck_b);
    TEST_ASSERT_EQUAL_HEX8(ck_a, frame[50]);
    TEST_ASSERT_EQUAL_HEX8(ck_b, frame[51]);

    const tinyjson::Value& pvt = frames[1];
    TEST_ASSERT_EQUAL_STRING("nav_pvt_timisoara_nominal", field(pvt, "name").as_string().c_str());
    frame = decode_hex(field(pvt, "frame_hex").as_string());
    payload = decode_hex(field(pvt, "payload_hex").as_string());
    TEST_ASSERT_EQUAL_UINT32(100u, static_cast<uint32_t>(frame.size()));
    TEST_ASSERT_EQUAL_UINT32(92u, static_cast<uint32_t>(payload.size()));
    TEST_ASSERT_EQUAL_HEX8(0xB5u, frame[0]);
    TEST_ASSERT_EQUAL_HEX8(0x62u, frame[1]);
    TEST_ASSERT_EQUAL_HEX8(0x01u, frame[2]);
    TEST_ASSERT_EQUAL_HEX8(0x07u, frame[3]);
    TEST_ASSERT_EQUAL_UINT16(92u, rd_u16(&frame[4]));
    TEST_ASSERT_EQUAL_MEMORY(payload.data(), &frame[6], 92);

    const tinyjson::Value& dec = field(pvt, "decoded");
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(dec, "itow")), rd_u32(&payload[0]));
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(dec, "year")), rd_u16(&payload[4]));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "month")), payload[6]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "day")), payload[7]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "hour")), payload[8]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "minute")), payload[9]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "second")), payload[10]);
    TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(ifield(dec, "valid")), payload[11]);
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "nano")), rd_i32(&payload[16]));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "fix_type")), payload[20]);
    TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(ifield(dec, "flags")), payload[21]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(dec, "num_sv")), payload[23]);
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "lon_e7")), rd_i32(&payload[24]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "lat_e7")), rd_i32(&payload[28]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "height_mm")), rd_i32(&payload[32]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "hmsl_mm")), rd_i32(&payload[36]));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(dec, "h_acc_mm")), rd_u32(&payload[40]));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(dec, "v_acc_mm")), rd_u32(&payload[44]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "vel_n_mms")), rd_i32(&payload[48]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "vel_e_mms")), rd_i32(&payload[52]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "vel_d_mms")), rd_i32(&payload[56]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "g_speed_mms")), rd_i32(&payload[60]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(dec, "head_mot_e5")), rd_i32(&payload[64]));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(dec, "s_acc_mm")), rd_u32(&payload[68]));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(dec, "head_acc_e5")), rd_u32(&payload[72]));
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(dec, "pdop_c")), rd_u16(&payload[76]));

    const tinyjson::Value& nominal =
        field(field(vectors(), "telemetry_record_v2").as_array()[0], "inputs");
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(nominal, "fixType")), payload[20]);
    const uint8_t pvt_flags = payload[21];
    const bool gnss_ok = (pvt_flags & 0x01u) != 0u;
    const bool diff_soln = (pvt_flags & 0x02u) != 0u;
    const bool head_veh = (pvt_flags & 0x20u) != 0u;
    TEST_ASSERT_TRUE(gnss_ok);
    TEST_ASSERT_FALSE(diff_soln);
    TEST_ASSERT_TRUE(head_veh);
    TEST_ASSERT_EQUAL_HEX8(0x1Du, amtis::pack_fix_flags(gnss_ok, diff_soln, head_veh, payload[20]));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(nominal, "sats")), payload[23]);
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(nominal, "lon_e7")), rd_i32(&payload[24]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(nominal, "lat_e7")), rd_i32(&payload[28]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(nominal, "alt_mm")), rd_i32(&payload[36]));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ifield(nominal, "hAcc_mm")), rd_u32(&payload[40]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(nominal, "gSpeed_mms")), rd_i32(&payload[60]));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(ifield(nominal, "headMot_e5")), rd_i32(&payload[64]));
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ifield(nominal, "pDOP_c")), rd_u16(&payload[76]));
    TEST_ASSERT_EQUAL_UINT64(1767225600000ULL, static_cast<uint64_t>(ifield(nominal, "unix_ms")));
    TEST_ASSERT_EQUAL_UINT16(2026u, rd_u16(&payload[4]));
    TEST_ASSERT_EQUAL_UINT8(1u, payload[6]);
    TEST_ASSERT_EQUAL_UINT8(1u, payload[7]);
    TEST_ASSERT_EQUAL_UINT8(0u, payload[8]);
    TEST_ASSERT_EQUAL_UINT8(0u, payload[9]);
    TEST_ASSERT_EQUAL_UINT8(0u, payload[10]);
    TEST_ASSERT_EQUAL_INT32(0, rd_i32(&payload[16]));
    fletcher(&frame[2], 4u + 92u, ck_a, ck_b);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(pvt, "ck_a")), ck_a);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ifield(pvt, "ck_b")), ck_b);
    TEST_ASSERT_EQUAL_HEX8(ck_a, frame[98]);
    TEST_ASSERT_EQUAL_HEX8(ck_b, frame[99]);
}

class MockUart final : public amtis::IUartBus {
public:
    bool begin(uint32_t baud, int rx_pin, int tx_pin) noexcept override {
        baud_ = baud;
        rx_ = rx_pin;
        tx_ = tx_pin;
        return true;
    }
    std::size_t read(uint8_t* dst, std::size_t len) noexcept override {
        const std::size_t n = (len < fill_) ? len : fill_;
        for (std::size_t i = 0; i < n; ++i) {
            dst[i] = buf_[i];
        }
        fill_ -= n;
        return n;
    }
    std::size_t write(const uint8_t* src, std::size_t len) noexcept override {
        const std::size_t n = (len < sizeof(buf_)) ? len : sizeof(buf_);
        for (std::size_t i = 0; i < n; ++i) {
            buf_[i] = src[i];
        }
        fill_ = n;
        return n;
    }
    std::size_t available() noexcept override { return fill_; }
    void flush() noexcept override { fill_ = 0; }
    uint32_t baud_ = 0;
    int rx_ = -1;
    int tx_ = -1;

private:
    uint8_t buf_[64] = {};
    std::size_t fill_ = 0;
};

class MockVisitor final : public amtis::IFileVisitor {
public:
    bool visit(const char* path, std::size_t size) noexcept override {
        (void)path;
        ++count;
        total_size += size;
        return true;
    }
    int count = 0;
    std::size_t total_size = 0;
};

class MockStorage final : public amtis::IBlockStorage {
public:
    bool begin() noexcept override { return true; }
    bool open_append(const char* path) noexcept override {
        (void)path;
        opened = true;
        pos = len;
        return true;
    }
    bool open_read(const char* path) noexcept override {
        (void)path;
        opened = true;
        pos = 0;
        return true;
    }
    bool open_read_write(const char* path) noexcept override {
        (void)path;
        opened = true;
        pos = 0;
        return true;
    }
    bool seek(uint32_t offset) noexcept override {
        if (static_cast<std::size_t>(offset) > len) {
            return false;
        }
        pos = static_cast<std::size_t>(offset);
        return true;
    }
    std::size_t write(const uint8_t* data, std::size_t n) noexcept override {
        const std::size_t cap = sizeof(buf) - pos;
        const std::size_t k = (n < cap) ? n : cap;
        for (std::size_t i = 0; i < k; ++i) {
            buf[pos + i] = data[i];
        }
        pos += k;
        if (pos > len) {
            len = pos;
        }
        return k;
    }
    std::size_t read(uint8_t* dst, std::size_t n) noexcept override {
        const std::size_t avail = len - pos;
        const std::size_t k = (n < avail) ? n : avail;
        for (std::size_t i = 0; i < k; ++i) {
            dst[i] = buf[pos + i];
        }
        pos += k;
        return k;
    }
    bool truncate(uint32_t size) noexcept override {
        if (static_cast<std::size_t>(size) > len) {
            return false;
        }
        len = static_cast<std::size_t>(size);
        if (pos > len) {
            pos = len;
        }
        return true;
    }
    bool sync() noexcept override { return true; }
    void close() noexcept override { opened = false; }
    bool exists(const char* path) noexcept override {
        (void)path;
        return opened;
    }
    bool rename(const char* from, const char* to) noexcept override {
        (void)from;
        (void)to;
        return true;
    }
    bool remove(const char* path) noexcept override {
        (void)path;
        len = 0;
        pos = 0;
        return true;
    }
    std::size_t file_size(const char* path) noexcept override {
        (void)path;
        return len;
    }
    bool list_dir(const char* dir, amtis::IFileVisitor& visitor) noexcept override {
        (void)dir;
        return visitor.visit("rides/RID_7_1767225600000.bin", len);
    }
    bool opened = false;
    std::size_t len = 0;
    std::size_t pos = 0;

private:
    uint8_t buf[256] = {};
};

class MockClock final : public amtis::IClock {
public:
    uint32_t monotonic_ms() noexcept override { return ms; }
    uint64_t monotonic_us() noexcept override {
        return static_cast<uint64_t>(ms) * 1000u;
    }
    uint64_t wall_unix_ms() noexcept override { return wall; }
    bool set_wall_unix_ms(uint64_t unix_ms) noexcept override {
        wall = unix_ms;
        return true;
    }
    uint32_t ms = 1234;
    uint64_t wall = 0;
};

class MockTemp final : public amtis::ITempSensor {
public:
    bool begin() noexcept override { return true; }
    bool read_celsius(int8_t& out_c) noexcept override {
        out_c = 42;
        return true;
    }
};

class MockNvs final : public amtis::INvsStore {
public:
    bool begin() noexcept override { return true; }
    bool get_u32(const char* key, uint32_t& out) noexcept override {
        (void)key;
        if (!has_u32) {
            return false;
        }
        out = u32;
        return true;
    }
    bool set_u32(const char* key, uint32_t value) noexcept override {
        (void)key;
        u32 = value;
        has_u32 = true;
        return true;
    }
    bool get_blob(const char* key, uint8_t* out, std::size_t cap,
                  std::size_t& out_len) noexcept override {
        (void)key;
        if (blob_len > cap) {
            return false;
        }
        for (std::size_t i = 0; i < blob_len; ++i) {
            out[i] = blob[i];
        }
        out_len = blob_len;
        return true;
    }
    bool set_blob(const char* key, const uint8_t* data, std::size_t len) noexcept override {
        (void)key;
        if (len > sizeof(blob)) {
            return false;
        }
        for (std::size_t i = 0; i < len; ++i) {
            blob[i] = data[i];
        }
        blob_len = len;
        return true;
    }
    bool commit() noexcept override { return true; }

private:
    uint32_t u32 = 0;
    bool has_u32 = false;
    uint8_t blob[64] = {};
    std::size_t blob_len = 0;
};

class MockNet final : public amtis::INetworkClient {
public:
    bool begin() noexcept override { return true; }
    bool connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept override {
        (void)ssid;
        (void)psk;
        (void)timeout_ms;
        connected = true;
        return true;
    }
    void disconnect() noexcept override { connected = false; }
    bool is_connected() noexcept override { return connected; }
    bool rssi_dbm(int8_t& out) noexcept override {
        out = -57;
        return connected;
    }
    bool http_post(const char* url, const char* root_ca_pem, const Header* headers,
                   std::size_t header_count, const uint8_t* body, std::size_t body_len,
                   int32_t& out_status, uint8_t* resp_buf, std::size_t resp_cap,
                   std::size_t& out_resp_len) noexcept override {
        (void)url;
        (void)headers;
        (void)header_count;
        (void)body;
        (void)body_len;
        if (root_ca_pem == nullptr) {
            return false;
        }
        out_status = 201;
        return fill_response(resp_buf, resp_cap, out_resp_len);
    }
    bool http_post_stream(const char* url, const char* root_ca_pem, const Header* headers,
                          std::size_t header_count, std::size_t content_length,
                          bool (*read_chunk)(void* ctx, uint8_t* dst, std::size_t cap,
                                             std::size_t& out_len),
                          void* ctx, int32_t& out_status, uint8_t* resp_buf,
                          std::size_t resp_cap, std::size_t& out_resp_len) noexcept override {
        (void)url;
        (void)headers;
        (void)header_count;
        (void)content_length;
        if (root_ca_pem == nullptr || read_chunk == nullptr) {
            return false;
        }
        uint8_t chunk[32];
        std::size_t got = 0;
        if (!read_chunk(ctx, chunk, sizeof(chunk), got)) {
            return false;
        }
        out_status = 201;
        return fill_response(resp_buf, resp_cap, out_resp_len);
    }
    bool connected = false;

private:
    static bool fill_response(uint8_t* resp_buf, std::size_t resp_cap,
                              std::size_t& out_resp_len) noexcept {
        const char msg[] = "ACCEPTED";
        const std::size_t n = sizeof(msg) - 1u;
        if (resp_cap < n) {
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            resp_buf[i] = static_cast<uint8_t>(msg[i]);
        }
        out_resp_len = n;
        return true;
    }
};

class MockLed final : public amtis::IStatusLed {
public:
    bool begin() noexcept override { return true; }
    void set_state(LedState state) noexcept override { current = state; }
    void tick() noexcept override { ++ticks; }
    LedState current = LedState::OFF;
    uint32_t ticks = 0;
};

bool stream_chunk(void* ctx, uint8_t* dst, std::size_t cap, std::size_t& out_len) {
    (void)ctx;
    if (cap < 4u) {
        return false;
    }
    dst[0] = 0x41;
    dst[1] = 0x4D;
    dst[2] = 0x54;
    dst[3] = 0x53;
    out_len = 4;
    return true;
}

void test_hal_interfaces() {
    MockUart uart;
    amtis::IUartBus& uart_bus = uart;
    TEST_ASSERT_TRUE(uart_bus.begin(amtis::pins::GNSS_UART_BAUD,
                                    amtis::pins::PIN_GNSS_RX, amtis::pins::PIN_GNSS_TX));
    const uint8_t tx[4] = {0xB5, 0x62, 0x06, 0x8A};
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(uart_bus.write(tx, 4)));
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(uart_bus.available()));
    uint8_t rx[4] = {};
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(uart_bus.read(rx, 4)));
    TEST_ASSERT_EQUAL_MEMORY(tx, rx, 4);
    uart_bus.flush();
    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(uart_bus.available()));

    MockStorage storage;
    amtis::IBlockStorage& fs = storage;
    TEST_ASSERT_TRUE(fs.begin());
    TEST_ASSERT_TRUE(fs.open_append("rides/RID_7_1767225600000.part"));
    const uint8_t rec[32] = {};
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(fs.write(rec, 32)));
    TEST_ASSERT_TRUE(fs.sync());
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(fs.file_size("rides/RID_7_1767225600000.part")));
    TEST_ASSERT_TRUE(fs.open_read("rides/RID_7_1767225600000.part"));
    uint8_t back[32] = {};
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(fs.read(back, 32)));
    TEST_ASSERT_EQUAL_MEMORY(rec, back, 32);
    TEST_ASSERT_TRUE(fs.open_read_write("rides/RID_7_1767225600000.part"));
    TEST_ASSERT_TRUE(fs.seek(0));
    TEST_ASSERT_FALSE(fs.seek(64));
    TEST_ASSERT_TRUE(fs.truncate(16));
    TEST_ASSERT_EQUAL_UINT32(16u, static_cast<uint32_t>(fs.file_size("rides/RID_7_1767225600000.part")));
    MockVisitor visitor;
    TEST_ASSERT_TRUE(fs.list_dir("rides", visitor));
    TEST_ASSERT_EQUAL_INT(1, visitor.count);
    TEST_ASSERT_EQUAL_UINT32(16u, static_cast<uint32_t>(visitor.total_size));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_7_1767225600000.part"));
    TEST_ASSERT_TRUE(fs.rename("rides/RID_7_1767225600000.part", "rides/RID_7_1767225600000.bin"));
    TEST_ASSERT_TRUE(fs.remove("rides/RID_7_1767225600000.bin"));
    fs.close();
    TEST_ASSERT_FALSE(storage.opened);

    MockClock clock;
    amtis::IClock& clk = clock;
    TEST_ASSERT_TRUE(clk.set_wall_unix_ms(1767225600000ULL));
    TEST_ASSERT_EQUAL_UINT64(1767225600000ULL, clk.wall_unix_ms());
    TEST_ASSERT_EQUAL_UINT32(1234u, clk.monotonic_ms());
    TEST_ASSERT_EQUAL_UINT64(1234000ULL, clk.monotonic_us());

    MockTemp temp;
    amtis::ITempSensor& sensor = temp;
    TEST_ASSERT_TRUE(sensor.begin());
    int8_t celsius = 0;
    TEST_ASSERT_TRUE(sensor.read_celsius(celsius));
    TEST_ASSERT_EQUAL_INT8(42, celsius);

    MockNvs nvs;
    amtis::INvsStore& store = nvs;
    TEST_ASSERT_TRUE(store.begin());
    uint32_t boot = 0;
    TEST_ASSERT_FALSE(store.get_u32("boot_count", boot));
    TEST_ASSERT_TRUE(store.set_u32("boot_count", 7));
    TEST_ASSERT_TRUE(store.get_u32("boot_count", boot));
    TEST_ASSERT_EQUAL_UINT32(7u, boot);
    uint8_t key_blob[32];
    for (std::size_t i = 0; i < sizeof(key_blob); ++i) {
        key_blob[i] = static_cast<uint8_t>(i);
    }
    TEST_ASSERT_TRUE(store.set_blob("hmac_key", key_blob, sizeof(key_blob)));
    uint8_t key_back[32] = {};
    std::size_t key_len = 0;
    TEST_ASSERT_TRUE(store.get_blob("hmac_key", key_back, sizeof(key_back), key_len));
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(key_len));
    TEST_ASSERT_EQUAL_MEMORY(key_blob, key_back, 32);
    TEST_ASSERT_TRUE(store.commit());

    MockNet net;
    amtis::INetworkClient& client = net;
    TEST_ASSERT_TRUE(client.begin());
    TEST_ASSERT_TRUE(client.connect("home-iot", "psk", 15000));
    TEST_ASSERT_TRUE(client.is_connected());
    int8_t rssi = 0;
    TEST_ASSERT_TRUE(client.rssi_dbm(rssi));
    TEST_ASSERT_EQUAL_INT8(-57, rssi);
    const amtis::INetworkClient::Header headers[1] = {
        {"X-Device-ID", "90:DA:72:4A:E3:10"},
    };
    int32_t status = 0;
    uint8_t resp[64] = {};
    std::size_t resp_len = 0;
    const uint8_t body[4] = {0x41, 0x4D, 0x54, 0x53};
    TEST_ASSERT_FALSE(client.http_post("https://ingest.invalid/api/v1/telemetry/upload",
                                       nullptr, headers, 1, body, 4, status, resp,
                                       sizeof(resp), resp_len));
    TEST_ASSERT_TRUE(client.http_post("https://ingest.invalid/api/v1/telemetry/upload",
                                      "-----BEGIN CERTIFICATE-----", headers, 1, body, 4,
                                      status, resp, sizeof(resp), resp_len));
    TEST_ASSERT_EQUAL_INT32(201, status);
    TEST_ASSERT_EQUAL_UINT32(8u, static_cast<uint32_t>(resp_len));
    TEST_ASSERT_EQUAL_MEMORY("ACCEPTED", resp, 8);
    TEST_ASSERT_TRUE(client.http_post_stream("https://ingest.invalid/api/v1/telemetry/upload",
                                             "-----BEGIN CERTIFICATE-----", headers, 1, 4,
                                             stream_chunk, nullptr, status, resp,
                                             sizeof(resp), resp_len));
    TEST_ASSERT_EQUAL_INT32(201, status);
    client.disconnect();
    TEST_ASSERT_FALSE(client.is_connected());

    MockLed led;
    amtis::IStatusLed& status_led = led;
    TEST_ASSERT_TRUE(status_led.begin());
    status_led.set_state(amtis::IStatusLed::LedState::LOGGING);
    status_led.tick();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(amtis::IStatusLed::LedState::LOGGING),
                            static_cast<uint8_t>(led.current));
    TEST_ASSERT_EQUAL_UINT32(1u, led.ticks);
}

void test_layout_contract() {
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(sizeof(amtis::FileHeaderV2)));
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(sizeof(amtis::TelemetryRecordV2)));
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(sizeof(amtis::DiagRecordV2)));
    TEST_ASSERT_EQUAL_UINT32(30u, static_cast<uint32_t>(offsetof(amtis::FileHeaderV2, header_crc16)));
    TEST_ASSERT_EQUAL_UINT32(28u, static_cast<uint32_t>(offsetof(amtis::TelemetryRecordV2, fix_flags)));
    TEST_ASSERT_EQUAL_UINT32(30u, static_cast<uint32_t>(offsetof(amtis::TelemetryRecordV2, crc16)));
    TEST_ASSERT_EQUAL_UINT32(28u, static_cast<uint32_t>(offsetof(amtis::DiagRecordV2, record_type)));
    TEST_ASSERT_EQUAL_UINT32(30u, static_cast<uint32_t>(offsetof(amtis::DiagRecordV2, crc16)));

    TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(amtis::ResetReason::UNKNOWN));
    TEST_ASSERT_EQUAL_UINT8(1u, static_cast<uint8_t>(amtis::ResetReason::POWERON));
    TEST_ASSERT_EQUAL_UINT8(2u, static_cast<uint8_t>(amtis::ResetReason::EXT));
    TEST_ASSERT_EQUAL_UINT8(3u, static_cast<uint8_t>(amtis::ResetReason::SW));
    TEST_ASSERT_EQUAL_UINT8(4u, static_cast<uint8_t>(amtis::ResetReason::PANIC));
    TEST_ASSERT_EQUAL_UINT8(5u, static_cast<uint8_t>(amtis::ResetReason::INT_WDT));
    TEST_ASSERT_EQUAL_UINT8(6u, static_cast<uint8_t>(amtis::ResetReason::TASK_WDT));
    TEST_ASSERT_EQUAL_UINT8(7u, static_cast<uint8_t>(amtis::ResetReason::WDT));
    TEST_ASSERT_EQUAL_UINT8(8u, static_cast<uint8_t>(amtis::ResetReason::DEEPSLEEP));
    TEST_ASSERT_EQUAL_UINT8(9u, static_cast<uint8_t>(amtis::ResetReason::BROWNOUT));
    TEST_ASSERT_EQUAL_UINT8(10u, static_cast<uint8_t>(amtis::ResetReason::SDIO));
    TEST_ASSERT_EQUAL_UINT8(11u, static_cast<uint8_t>(amtis::ResetReason::USB));

    TEST_ASSERT_EQUAL_INT(1, amtis::pins::PIN_GNSS_RX);
    TEST_ASSERT_EQUAL_INT(2, amtis::pins::PIN_GNSS_TX);
    TEST_ASSERT_EQUAL_UINT32(115200u, amtis::pins::GNSS_UART_BAUD);
    TEST_ASSERT_EQUAL_INT(4, amtis::pins::PIN_SD_SCK);
    TEST_ASSERT_EQUAL_INT(5, amtis::pins::PIN_SD_MOSI);
    TEST_ASSERT_EQUAL_INT(6, amtis::pins::PIN_SD_MISO);
    TEST_ASSERT_EQUAL_INT(7, amtis::pins::PIN_SD_CS);
    TEST_ASSERT_EQUAL_UINT32(20000000u, amtis::pins::SD_SPI_FREQ_HZ);
    TEST_ASSERT_EQUAL_INT(48, amtis::pins::PIN_STATUS_LED);
    TEST_ASSERT_EQUAL_INT(7, amtis::pins::kPinCount);
    TEST_ASSERT_TRUE(amtis::pins::all_pins_distinct());

    TEST_ASSERT_EQUAL_MEMORY("AMTS", amtis::kMagic, 4);
    TEST_ASSERT_EQUAL_UINT8(2u, amtis::kSchemaVersion);
    TEST_ASSERT_EQUAL_UINT8(32u, amtis::kRecordSize);
    TEST_ASSERT_EQUAL_HEX8(0x80u, amtis::kRecordTypeDiagMask);
    TEST_ASSERT_EQUAL_HEX8(0x01u, amtis::kDiagHotBootMask);
    TEST_ASSERT_EQUAL_HEX8(0x38u, amtis::kFixTypeMask);
    TEST_ASSERT_EQUAL_UINT8(3u, amtis::kFixTypeShift);
    TEST_ASSERT_EQUAL_INT8(-128, amtis::kTempUncalibrated);
}

}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_crc_vectors);
    RUN_TEST(test_header_vector);
    RUN_TEST(test_telemetry_vectors);
    RUN_TEST(test_clamp_edges);
    RUN_TEST(test_diag_vectors);
    RUN_TEST(test_crc_corruption_and_discriminator);
    RUN_TEST(test_seal_bit7);
    RUN_TEST(test_ubx_vectors);
    RUN_TEST(test_hal_interfaces);
    RUN_TEST(test_layout_contract);
    return UNITY_END();
}
