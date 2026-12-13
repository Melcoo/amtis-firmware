#include <unity.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "core/amtis_fsm.h"
#include "core/diagnostics.h"
#include "core/ride_recorder.h"
#include "core/sync_protocol.h"
#include "hal/hal_interfaces.h"
#include "telemetry_pack.h"
#include "telemetry_types.h"

#include "mocks/mock_block_storage.h"
#include "mocks/mock_clock.h"
#include "mocks/mock_crypto_provider.h"
#include "mocks/mock_network_client.h"
#include "mocks/mock_status_led.h"
#include "../test_contracts/tiny_json.h"

namespace {

using amtis::AmtisFsm;
using amtis::DiagnosticsEngine;
using amtis::FileHeaderV2;
using amtis::FsmConfig;
using amtis::FsmState;
using amtis::HealthSnapshot;
using amtis::RideRecorder;
using amtis::SignedHeaders;
using amtis::SoftwareCryptoProvider;
using amtis::TelemetryRecordV2;
using amtis::UploadConfig;
using amtis::test::MockBlockStorage;
using amtis::test::MockClock;
using amtis::test::MockCryptoProvider;
using amtis::test::MockNetworkClient;
using amtis::test::MockStatusLed;

constexpr uint64_t kStartUnixMs = 1767225600000ULL;
constexpr uint64_t kNowSec = 1767225600ULL;

std::string to_hex_lower(const uint8_t* data, size_t len) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.resize(len * 2u);
    for (size_t i = 0u; i < len; ++i) {
        out[i * 2u] = kDigits[static_cast<size_t>(data[i] >> 4u)];
        out[i * 2u + 1u] = kDigits[static_cast<size_t>(data[i] & 0x0Fu)];
    }
    return out;
}

std::string sha256_hex(amtis::ICryptoProvider& crypto, const uint8_t* data, size_t len) {
    amtis::Sha256State st{};
    uint8_t digest[32];
    crypto.sha256_init(st);
    crypto.sha256_update(st, data, len);
    crypto.sha256_final(st, digest);
    return to_hex_lower(digest, sizeof(digest));
}

std::string header_value(const MockNetworkClient& net, const char* name) {
    const auto& headers = net.captured_headers();
    for (const auto& h : headers) {
        if (h.first == name) {
            return h.second;
        }
    }
    return std::string();
}

const tinyjson::Value& vectors() {
    static std::string text;
    static tinyjson::Value root;
    static bool loaded = false;
    if (!loaded) {
        const char* candidates[] = {
            "contracts/telemetry_v2_vectors.json",
            "../contracts/telemetry_v2_vectors.json",
            "../../contracts/telemetry_v2_vectors.json",
        };
        for (const char* path : candidates) {
            std::ifstream in(path, std::ios::binary);
            if (in) {
                text.assign(std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>());
                break;
            }
        }
        if (text.empty()) {
            TEST_FAIL_MESSAGE("unable to locate telemetry_v2_vectors.json");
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

std::vector<uint8_t> decode_hex(const std::string& hex) {
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2u);
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') {
            return static_cast<uint8_t>(c - '0');
        }
        if (c >= 'a' && c <= 'f') {
            return static_cast<uint8_t>(c - 'a' + 10);
        }
        if (c >= 'A' && c <= 'F') {
            return static_cast<uint8_t>(c - 'A' + 10);
        }
        return 0xFFu;
    };
    for (size_t i = 0u; i + 1u < hex.size(); i += 2u) {
        const uint8_t hi = nibble(hex[i]);
        const uint8_t lo = nibble(hex[i + 1u]);
        TEST_ASSERT_TRUE(hi != 0xFFu && lo != 0xFFu);
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

UploadConfig make_upload_cfg() {
    UploadConfig cfg{};
    cfg.base_url = "https://cloud.amtis.local";
    cfg.root_ca_pem = "test-ca";
    for (size_t i = 0u; i < 32u; ++i) {
        cfg.device_key[i] = static_cast<uint8_t>(i);
    }
    const uint8_t mac[6] = {0x90u, 0xDAu, 0x72u, 0x4Au, 0xE3u, 0x10u};
    std::memcpy(cfg.device_mac, mac, sizeof(mac));
    cfg.timeout_ms = 5000u;
    (void)amtis::format_device_id(mac, cfg.device_id);
    return cfg;
}

FsmConfig make_cfg(bool wifi_present) {
    FsmConfig cfg{};
    cfg.home_lat_e7 = 457489000;
    cfg.home_lon_e7 = 212087000;
    cfg.geofence_m = 150u;
    cfg.dwell_speed_cms = 42u;
    cfg.dwell_ms = 15000u;
    cfg.garage_nofix_ms = 30000u;
    cfg.abort_speed_cms = 140u;
    cfg.wifi_ssid = wifi_present ? "HomeAP" : nullptr;
    cfg.wifi_psk = wifi_present ? "secret" : nullptr;
    cfg.wifi_timeout_ms = 15000u;
    cfg.ride_dir = "rides";
    cfg.device_mac[0] = 0x90u;
    cfg.device_mac[1] = 0xDAu;
    cfg.device_mac[2] = 0x72u;
    cfg.device_mac[3] = 0x4Au;
    cfg.device_mac[4] = 0xE3u;
    cfg.device_mac[5] = 0x10u;
    cfg.boot_count = 1u;
    cfg.fw_git_hash = 0xE5u;
    cfg.boot_temp_c = 34;
    cfg.reset_reason = 1u;
    cfg.free_sram_kb = 200u;
    cfg.upload = make_upload_cfg();
    return cfg;
}

TelemetryRecordV2 make_telemetry(uint64_t unix_ms, uint16_t speed_cms) {
    TelemetryRecordV2 rec{};
    rec.unix_ms = unix_ms;
    rec.lat_e7 = 457489000;
    rec.lon_e7 = 212087000;
    rec.alt_mm = 120000;
    rec.speed_cms = speed_cms;
    rec.heading_cdeg = 9000u;
    rec.hacc_cm = 50u;
    rec.pdop_c = 100u;
    rec.fix_flags = amtis::pack_fix_flags(true, false, false, 3u);
    rec.sats = 12u;
    amtis::seal_telemetry_record(rec);
    return rec;
}

std::vector<uint8_t> make_ride_file_bytes() {
    FileHeaderV2 hdr{};
    std::memcpy(hdr.magic, amtis::kMagic, sizeof(hdr.magic));
    hdr.schema_ver = amtis::kSchemaVersion;
    hdr.record_size = amtis::kRecordSize;
    hdr.device_mac[0] = 0x90u;
    hdr.device_mac[1] = 0xDAu;
    hdr.device_mac[2] = 0x72u;
    hdr.device_mac[3] = 0x4Au;
    hdr.device_mac[4] = 0xE3u;
    hdr.device_mac[5] = 0x10u;
    hdr.boot_count = 1u;
    hdr.start_unix_ms = kStartUnixMs;
    hdr.fw_git_hash = 0xE5u;
    hdr.boot_temp_c = 34;
    hdr.max_temp_c = 35;
    amtis::seal_file_header(hdr);

    const TelemetryRecordV2 rec = make_telemetry(kStartUnixMs, 10u);

    std::vector<uint8_t> bytes;
    bytes.resize(sizeof(hdr) + sizeof(rec));
    std::memcpy(bytes.data(), &hdr, sizeof(hdr));
    std::memcpy(bytes.data() + sizeof(hdr), &rec, sizeof(rec));
    return bytes;
}

uint32_t count_suffix(MockBlockStorage& fs, const char* suffix) {
    const size_t suffix_len = std::strlen(suffix);
    uint32_t count = 0u;
    for (const auto& entry : fs.files()) {
        const std::string& key = entry.first;
        if (key.size() >= suffix_len &&
            key.compare(key.size() - suffix_len, suffix_len, suffix) == 0) {
            ++count;
        }
    }
    return count;
}

std::string ack_body(const char* status, const std::string& sha, uint32_t count) {
    return std::string("{\"status\":\"") + status + "\",\"file_sha256\":\"" + sha +
           "\",\"record_count\":" + std::to_string(count) + "}";
}

uint8_t state_u8(FsmState s) {
    return static_cast<uint8_t>(s);
}

uint8_t led_u8(amtis::IStatusLed::LedState s) {
    return static_cast<uint8_t>(s);
}

void test_sha256_known_answer() {
    SoftwareCryptoProvider sw;
    const char* msg = "abc";
    const std::string hex = sha256_hex(sw, reinterpret_cast<const uint8_t*>(msg), 3u);
    TEST_ASSERT_EQUAL_STRING(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", hex.c_str());
}

void test_hmac_sha256_contract_vectors() {
    SoftwareCryptoProvider sw;
    const tinyjson::Value& arr = field(vectors(), "hmac_sha256_vectors");
    const std::vector<tinyjson::Value>& items = arr.as_array();
    TEST_ASSERT_TRUE(items.size() >= 2u);

    for (size_t i = 0u; i < 2u; ++i) {
        const tinyjson::Value& v = items[i];
        const std::vector<uint8_t> body = decode_hex(field(v, "body_hex").as_string());
        const std::vector<uint8_t> key = decode_hex(field(v, "key_hex").as_string());
        TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(key.size()));

        const std::string sha = sha256_hex(sw, body.data(), body.size());
        TEST_ASSERT_EQUAL_STRING(field(v, "sha256_hex").as_string().c_str(), sha.c_str());

        const uint64_t ts = static_cast<uint64_t>(
            std::strtoull(field(v, "timestamp").as_string().c_str(), nullptr, 10));
        const size_t content_len = static_cast<size_t>(ifield(v, "content_length"));

        char canonical[256];
        size_t canonical_len = 0u;
        TEST_ASSERT_TRUE(amtis::build_canonical_string(
            field(v, "method").as_string().c_str(), field(v, "path").as_string().c_str(),
            field(v, "device_id").as_string().c_str(), ts,
            field(v, "nonce_hex").as_string().c_str(), content_len,
            field(v, "sha256_hex").as_string().c_str(), canonical, sizeof(canonical),
            canonical_len));

        const std::string& expected = field(v, "canonical").as_string();
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expected.size()),
                                 static_cast<uint32_t>(canonical_len));
        TEST_ASSERT_EQUAL_STRING(expected.c_str(), canonical);

        uint8_t mac[32];
        TEST_ASSERT_TRUE(sw.hmac_sha256(key.data(), key.size(),
                                        reinterpret_cast<const uint8_t*>(canonical),
                                        canonical_len, mac));
        TEST_ASSERT_EQUAL_STRING(field(v, "hmac_sha256_hex").as_string().c_str(),
                                 to_hex_lower(mac, sizeof(mac)).c_str());
    }
}

void test_canonical_rejects_bad_inputs() {
    char out[256];
    size_t out_len = 0u;
    const char* nonce = "a1b2c3d4e5f60718293a4b5c6d7e8f90";
    const char* sha =
        "e22731d6eb427ef6dbd567ddbd974a0ba187a84c21ecfd5e1060d0cda8b10b36";

    TEST_ASSERT_FALSE(amtis::build_canonical_string(
        "POST", "/api/v1/telemetry/upload", "90:DA:72:4A:E3:10", kNowSec,
        "A1B2C3D4E5F60718293A4B5C6D7E8F90", 32u, sha, out, sizeof(out), out_len));
    TEST_ASSERT_FALSE(amtis::build_canonical_string(
        "POST", "/api/v1/telemetry/upload", "90:DA:72:4A:E3:10", kNowSec, nonce,
        32u, "E22731D6EB427EF6DBD567DDBD974A0BA187A84C21ECFD5E1060D0CDA8B10B36",
        out, sizeof(out), out_len));
    TEST_ASSERT_FALSE(amtis::build_canonical_string(
        "POST", "/api/v1/telemetry/upload", "90:da:72:4a:e3:10", kNowSec, nonce,
        32u, sha, out, sizeof(out), out_len));
    TEST_ASSERT_FALSE(amtis::build_canonical_string(
        "POST", "/api/v1/telemetry/upload", "90:DA:72:4A:E3:10", kNowSec, nonce,
        32u, sha, out, 8u, out_len));
    TEST_ASSERT_FALSE(amtis::build_canonical_string(
        "POST", "/api/v1/telemetry/upload", "90:DA:72:4A:E3:10", kNowSec, nonce,
        32u, sha, nullptr, sizeof(out), out_len));
}

void test_sign_request_is_canonical_and_nonces_differ() {
    SoftwareCryptoProvider sw;
    const tinyjson::Value& v = field(vectors(), "hmac_sha256_vectors").as_array()[0];
    const std::vector<uint8_t> key = decode_hex(field(v, "key_hex").as_string());
    const std::string sha = field(v, "sha256_hex").as_string();
    const std::string device_id = field(v, "device_id").as_string();
    const std::string path = field(v, "path").as_string();
    const std::string method = field(v, "method").as_string();

    SignedHeaders a{};
    SignedHeaders b{};
    TEST_ASSERT_TRUE(amtis::sign_request(sw, key.data(), method.c_str(), path.c_str(),
                                         device_id.c_str(), kNowSec, 32u, sha.c_str(), a));
    TEST_ASSERT_TRUE(amtis::sign_request(sw, key.data(), method.c_str(), path.c_str(),
                                         device_id.c_str(), kNowSec, 32u, sha.c_str(), b));

    TEST_ASSERT_EQUAL_STRING(a.device_id, device_id.c_str());
    TEST_ASSERT_EQUAL_STRING("1767225600", a.timestamp);
    TEST_ASSERT_EQUAL_STRING(sha.c_str(), a.content_sha256);
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(std::strlen(a.nonce)));
    TEST_ASSERT_EQUAL_UINT32(64u, static_cast<uint32_t>(std::strlen(a.hmac_sig)));
    TEST_ASSERT_TRUE(std::strcmp(a.nonce, b.nonce) != 0);
    for (size_t i = 0u; i < 32u; ++i) {
        const char c = a.nonce[i];
        TEST_ASSERT_TRUE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }

    char canonical[256];
    size_t canonical_len = 0u;
    TEST_ASSERT_TRUE(amtis::build_canonical_string(
        method.c_str(), path.c_str(), device_id.c_str(), kNowSec, a.nonce, 32u,
        sha.c_str(), canonical, sizeof(canonical), canonical_len));
    uint8_t mac[32];
    TEST_ASSERT_TRUE(sw.hmac_sha256(key.data(), key.size(),
                                    reinterpret_cast<const uint8_t*>(canonical),
                                    canonical_len, mac));
    TEST_ASSERT_EQUAL_STRING(to_hex_lower(mac, sizeof(mac)).c_str(), a.hmac_sig);
}

void test_device_id_and_ride_filename_validation() {
    const uint8_t mac[6] = {0x90u, 0xDAu, 0x72u, 0x4Au, 0xE3u, 0x10u};
    char out[18];
    TEST_ASSERT_TRUE(amtis::format_device_id(mac, out));
    TEST_ASSERT_EQUAL_STRING("90:DA:72:4A:E3:10", out);

    TEST_ASSERT_TRUE(amtis::is_valid_ride_filename("RID_1_1767225600000.bin"));
    TEST_ASSERT_TRUE(amtis::is_valid_ride_filename("RID_4294967295_1.bin"));

    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename("RID_1_1767225600000.bin.part"));
    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename("rid_1_1767225600000.bin"));
    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename("RID_1.bin"));
    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename("RID_1_1767225600000.dat"));
    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename("RID_1_1767225600000"));
    TEST_ASSERT_FALSE(amtis::is_valid_ride_filename(nullptr));
}

void test_verify_upload_ack_statuses() {
    const std::string good(64u, 'a');
    const std::string bad(64u, 'b');
    const std::string body201 = ack_body("ACCEPTED", good, 1u);

    TEST_ASSERT_TRUE(amtis::verify_upload_ack(
        201, reinterpret_cast<const uint8_t*>(body201.data()), body201.size(),
        good.c_str(), 1u));

    const std::string body200 = ack_body("DUPLICATE", good, 2u);
    TEST_ASSERT_TRUE(amtis::verify_upload_ack(
        200, reinterpret_cast<const uint8_t*>(body200.data()), body200.size(),
        good.c_str(), 2u));

    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        200, reinterpret_cast<const uint8_t*>(body200.data()), body200.size(),
        good.c_str(), 1u));

    const std::string bad_sha = ack_body("ACCEPTED", bad, 1u);
    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        201, reinterpret_cast<const uint8_t*>(bad_sha.data()), bad_sha.size(),
        good.c_str(), 1u));

    const std::string bad_count = ack_body("ACCEPTED", good, 2u);
    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        201, reinterpret_cast<const uint8_t*>(bad_count.data()), bad_count.size(),
        good.c_str(), 1u));

    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        500, reinterpret_cast<const uint8_t*>(body201.data()), body201.size(),
        good.c_str(), 1u));
    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        401, reinterpret_cast<const uint8_t*>(body201.data()), body201.size(),
        good.c_str(), 1u));

    const std::string malformed = "{\"status\":\"ACCEPTED\"}";
    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        201, reinterpret_cast<const uint8_t*>(malformed.data()), malformed.size(),
        good.c_str(), 1u));

    TEST_ASSERT_FALSE(amtis::verify_upload_ack(
        200, reinterpret_cast<const uint8_t*>(body201.data()), body201.size(),
        good.c_str(), 1u));
}

struct UploadRig {
    MockBlockStorage fs;
    MockCryptoProvider crypto;
    MockNetworkClient net;
    SoftwareCryptoProvider sw;
    UploadConfig cfg;
    std::string name;
    std::string path;
    std::vector<uint8_t> file;
    std::string sha;

    UploadRig() : cfg(make_upload_cfg()) {
        name = "RID_1_1767225600000.bin";
        path = "rides/" + name;
    }

    void seed_file() {
        file = make_ride_file_bytes();
        TEST_ASSERT_TRUE(fs.open_append(path.c_str()));
        const size_t wrote = fs.write(file.data(), file.size());
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(file.size()),
                                 static_cast<uint32_t>(wrote));
        TEST_ASSERT_TRUE(fs.sync());
        fs.close();
        sha = sha256_hex(sw, file.data(), file.size());
    }

    bool upload() {
        return amtis::upload_ride_file(fs, net, crypto, cfg, path.c_str(), name.c_str(),
                                       kNowSec);
    }

    std::string synced_path() const {
        return path.substr(0u, path.size() - 4u) + ".synced";
    }
};

void test_upload_ride_file_accepted_and_duplicate() {
    const int32_t statuses[2] = {201, 200};
    const char* status_texts[2] = {"ACCEPTED", "DUPLICATE"};

    for (size_t i = 0u; i < 2u; ++i) {
        UploadRig rig;
        rig.seed_file();
        rig.net.set_canned_response(statuses[i], ack_body(status_texts[i], rig.sha, 1u));

        TEST_ASSERT_TRUE(rig.upload());
        TEST_ASSERT_FALSE(rig.fs.exists(rig.path.c_str()));
        TEST_ASSERT_TRUE(rig.fs.exists(rig.synced_path().c_str()));
        TEST_ASSERT_EQUAL_UINT32(1u, rig.net.stream_calls());
        TEST_ASSERT_EQUAL_UINT32(0u, rig.net.post_calls());
        TEST_ASSERT_EQUAL_STRING("https://cloud.amtis.local/api/v1/telemetry/upload",
                                 rig.net.last_url().c_str());
        TEST_ASSERT_EQUAL_STRING("test-ca", rig.net.last_ca().c_str());
        TEST_ASSERT_EQUAL_STRING(rig.name.c_str(),
                                 header_value(rig.net, "X-Ride-Filename").c_str());
        TEST_ASSERT_EQUAL_STRING("90:DA:72:4A:E3:10",
                                 header_value(rig.net, "X-Device-ID").c_str());
        TEST_ASSERT_EQUAL_STRING("1767225600",
                                 header_value(rig.net, "X-Timestamp").c_str());
    }
}

void expect_upload_rejected(UploadRig& rig, int32_t status, const std::string& body) {
    rig.net.set_canned_response(status, body);
    TEST_ASSERT_FALSE(rig.upload());
    TEST_ASSERT_TRUE(rig.fs.exists(rig.path.c_str()));
    TEST_ASSERT_FALSE(rig.fs.exists(rig.synced_path().c_str()));
}

void test_upload_ride_file_rejections() {
    UploadRig rig;
    rig.seed_file();

    expect_upload_rejected(rig, 201, ack_body("ACCEPTED", std::string(64u, 'b'), 1u));
    expect_upload_rejected(rig, 201, ack_body("ACCEPTED", rig.sha, 2u));
    expect_upload_rejected(rig, 500, ack_body("ACCEPTED", rig.sha, 1u));
    expect_upload_rejected(rig, 401, ack_body("ACCEPTED", rig.sha, 1u));
    expect_upload_rejected(rig, 201, "{\"status\":\"ACCEPTED\"}");
    expect_upload_rejected(rig, 200, ack_body("ACCEPTED", rig.sha, 1u));
}

void test_post_health_snapshot_zero_ride() {
    MockNetworkClient net;
    SoftwareCryptoProvider sw;
    const UploadConfig cfg = make_upload_cfg();

    HealthSnapshot snap{};
    TEST_ASSERT_TRUE(amtis::format_device_id(cfg.device_mac, snap.device_id));
    snap.uptime_sec = 0u;
    snap.reset_reason = 1u;
    snap.fsm_state = "HOME_SYNC";
    snap.free_sram_kb = 200u;
    snap.ring_high_water = 512u;
    snap.storage_max_write_ms = 12u;
    snap.uart_rx_drops = 0u;
    snap.storage_write_errors = 0u;
    snap.rssi_dbm = -57;
    snap.mcu_temp_c = 42;
    snap.housing_temp_c = 35;

    net.set_canned_response(200, "{\"status\":\"OK\"}");
    TEST_ASSERT_TRUE(amtis::post_health_snapshot(net, sw, cfg, snap, kNowSec));
    TEST_ASSERT_EQUAL_UINT32(1u, net.post_calls());
    TEST_ASSERT_EQUAL_UINT32(0u, net.stream_calls());
    TEST_ASSERT_EQUAL_STRING("https://cloud.amtis.local/api/v1/devices/health",
                             net.last_url().c_str());
    TEST_ASSERT_EQUAL_STRING("test-ca", net.last_ca().c_str());

    char expected[amtis::kHealthJsonCap];
    size_t expected_len = 0u;
    TEST_ASSERT_TRUE(amtis::format_health_json(snap, expected, sizeof(expected), expected_len));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expected_len),
                             static_cast<uint32_t>(net.captured_body().size()));
    TEST_ASSERT_EQUAL_MEMORY(expected, net.captured_body().data(), expected_len);

    TEST_ASSERT_EQUAL_STRING("90:DA:72:4A:E3:10",
                             header_value(net, "X-Device-ID").c_str());
    TEST_ASSERT_EQUAL_STRING("1767225600",
                             header_value(net, "X-Timestamp").c_str());

    const std::string content_sha =
        sha256_hex(sw, net.captured_body().data(), net.captured_body().size());
    TEST_ASSERT_EQUAL_STRING(content_sha.c_str(),
                             header_value(net, "X-Content-SHA256").c_str());

    const std::string nonce = header_value(net, "X-Nonce");
    TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(nonce.size()));

    char canonical[256];
    size_t canonical_len = 0u;
    TEST_ASSERT_TRUE(amtis::build_canonical_string(
        "POST", "/api/v1/devices/health", "90:DA:72:4A:E3:10", kNowSec,
        nonce.c_str(), net.captured_body().size(), content_sha.c_str(), canonical,
        sizeof(canonical), canonical_len));

    uint8_t mac[32];
    TEST_ASSERT_TRUE(sw.hmac_sha256(cfg.device_key, 32u,
                                    reinterpret_cast<const uint8_t*>(canonical),
                                    canonical_len, mac));
    TEST_ASSERT_EQUAL_STRING(to_hex_lower(mac, sizeof(mac)).c_str(),
                             header_value(net, "X-HMAC-Signature").c_str());

    const std::string body(reinterpret_cast<const char*>(net.captured_body().data()),
                           net.captured_body().size());
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"uptime_sec\":0"));
    TEST_ASSERT_NOT_NULL(
        std::strstr(body.c_str(), "\"device_id\":\"90:DA:72:4A:E3:10\""));
}

void test_fsm_state_and_led_mapping() {
    TEST_ASSERT_EQUAL_UINT8(0u, state_u8(FsmState::BOOT_RECOVERY));
    TEST_ASSERT_EQUAL_UINT8(1u, state_u8(FsmState::ACQUIRE_FIX));
    TEST_ASSERT_EQUAL_UINT8(2u, state_u8(FsmState::RIDING_LOG));
    TEST_ASSERT_EQUAL_UINT8(3u, state_u8(FsmState::HOME_DWELL_WIFI_SCAN));
    TEST_ASSERT_EQUAL_UINT8(4u, state_u8(FsmState::SYNCING_CLOUD));
    TEST_ASSERT_EQUAL_UINT8(5u, state_u8(FsmState::IDLE_SYNCED));
    TEST_ASSERT_EQUAL_UINT8(6u, state_u8(FsmState::FAULT));

    TEST_ASSERT_EQUAL_STRING("BOOT_RECOVERY",
                             amtis::fsm_state_to_str(FsmState::BOOT_RECOVERY));
    TEST_ASSERT_EQUAL_STRING("ACQUIRE_FIX",
                             amtis::fsm_state_to_str(FsmState::ACQUIRE_FIX));
    TEST_ASSERT_EQUAL_STRING("RIDING_LOG",
                             amtis::fsm_state_to_str(FsmState::RIDING_LOG));
    TEST_ASSERT_EQUAL_STRING("HOME_DWELL_WIFI_SCAN",
                             amtis::fsm_state_to_str(FsmState::HOME_DWELL_WIFI_SCAN));
    TEST_ASSERT_EQUAL_STRING("HOME_SYNC",
                             amtis::fsm_state_to_str(FsmState::SYNCING_CLOUD));
    TEST_ASSERT_EQUAL_STRING("IDLE_SYNCED",
                             amtis::fsm_state_to_str(FsmState::IDLE_SYNCED));
    TEST_ASSERT_EQUAL_STRING("FAULT", amtis::fsm_state_to_str(FsmState::FAULT));

    using Led = amtis::IStatusLed::LedState;
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::ACQUIRING),
                            led_u8(amtis::fsm_to_led(FsmState::BOOT_RECOVERY)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::ACQUIRING),
                            led_u8(amtis::fsm_to_led(FsmState::ACQUIRE_FIX)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::LOGGING),
                            led_u8(amtis::fsm_to_led(FsmState::RIDING_LOG)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::SYNCING),
                            led_u8(amtis::fsm_to_led(FsmState::HOME_DWELL_WIFI_SCAN)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::SYNCING),
                            led_u8(amtis::fsm_to_led(FsmState::SYNCING_CLOUD)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::IDLE_SYNCED),
                            led_u8(amtis::fsm_to_led(FsmState::IDLE_SYNCED)));
    TEST_ASSERT_EQUAL_UINT8(led_u8(Led::FAULT),
                            led_u8(amtis::fsm_to_led(FsmState::FAULT)));
}

void test_haversine_distance() {
    TEST_ASSERT_FLOAT_WITHIN(
        1.0f, 0.0f,
        static_cast<float>(amtis::haversine_distance_m(
            457489000, 212087000, 457489000, 212087000)));
    TEST_ASSERT_FLOAT_WITHIN(
        20.0f, 111195.0f,
        static_cast<float>(amtis::haversine_distance_m(0, 0, 10000000, 0)));
}

struct FsmEnv {
    MockBlockStorage fs;
    MockClock clk;
    MockNetworkClient net;
    MockCryptoProvider crypto;
    MockStatusLed led;
    RideRecorder recorder;
    DiagnosticsEngine diag;
    FsmConfig cfg;
    AmtisFsm fsm;

    FsmEnv() : FsmEnv(make_cfg(false)) {}

    explicit FsmEnv(const FsmConfig& config)
        : recorder(fs, clk),
          cfg(config),
          fsm(fs, clk, net, crypto, led, recorder, diag, cfg) {}
};

struct CallbackCtx {
    uint32_t start_calls = 0u;
    uint32_t close_calls = 0u;
    uint32_t resume_calls = 0u;
    uint32_t fault_calls = 0u;
    uint32_t fill_calls = 0u;
    bool start_ok = true;
    bool close_ok = true;
    bool fault_ok = false;
    uint16_t free_sram_kb = 0u;
    uint16_t ring_high_water = 0u;
    uint16_t storage_max_write_ms = 0u;
    uint16_t uart_rx_drops = 0u;
    uint16_t storage_write_errors = 0u;
};

bool callback_start_ride(void* ctx, const TelemetryRecordV2& rec) noexcept {
    (void)rec;
    CallbackCtx* cb = static_cast<CallbackCtx*>(ctx);
    ++cb->start_calls;
    return cb->start_ok;
}

bool callback_close_and_yield(void* ctx) noexcept {
    CallbackCtx* cb = static_cast<CallbackCtx*>(ctx);
    ++cb->close_calls;
    return cb->close_ok;
}

void callback_resume_logging(void* ctx) noexcept {
    CallbackCtx* cb = static_cast<CallbackCtx*>(ctx);
    ++cb->resume_calls;
}

bool callback_fault_recovery(void* ctx) noexcept {
    CallbackCtx* cb = static_cast<CallbackCtx*>(ctx);
    ++cb->fault_calls;
    return cb->fault_ok;
}

void callback_fill_live_metrics(void* ctx, HealthSnapshot& snap) noexcept {
    CallbackCtx* cb = static_cast<CallbackCtx*>(ctx);
    ++cb->fill_calls;
    snap.free_sram_kb = cb->free_sram_kb;
    snap.ring_high_water = cb->ring_high_water;
    snap.storage_max_write_ms = cb->storage_max_write_ms;
    snap.uart_rx_drops = cb->uart_rx_drops;
    snap.storage_write_errors = cb->storage_write_errors;
}

void test_fsm_fault_recovery_retry_and_callback() {
    FsmConfig cfg = make_cfg(false);
    cfg.external_recorder_pipeline = true;
    CallbackCtx cb;
    cfg.cb_ctx = &cb;
    cfg.on_start_ride = callback_start_ride;
    cfg.on_fault_recovery = callback_fault_recovery;

    FsmEnv env(cfg);
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, cb.start_calls);

    env.clk.advance_ms(15000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    cb.start_ok = false;
    env.fsm.on_telemetry(make_telemetry(kStartUnixMs + 15000u, 150u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::FAULT), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(2u, cb.start_calls);

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(0u, cb.fault_calls);

    env.clk.advance_ms(59999u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(0u, cb.fault_calls);

    env.clk.advance_ms(1u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(1u, cb.fault_calls);
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::FAULT), state_u8(env.fsm.state()));

    env.clk.advance_ms(59999u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(1u, cb.fault_calls);

    env.clk.advance_ms(1u);
    cb.fault_ok = true;
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(2u, cb.fault_calls);
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
}

void test_fsm_sync_backoff_doubles_and_caps() {
    FsmConfig cfg = make_cfg(true);
    cfg.enable_sync_backoff = true;
    FsmEnv env(cfg);
    env.net.set_connect_result(false);
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();
    TEST_ASSERT_EQUAL_UINT32(30000u, env.fsm.sync_backoff_ms());

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    env.clk.advance_ms(15000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(30000u, env.fsm.sync_backoff_ms());

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(60000u, env.fsm.sync_backoff_ms());

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());

    env.clk.advance_ms(30000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(2u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(120000u, env.fsm.sync_backoff_ms());

    env.clk.advance_ms(60000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(3u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(240000u, env.fsm.sync_backoff_ms());

    env.clk.advance_ms(120000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(4u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(300000u, env.fsm.sync_backoff_ms());

    env.clk.advance_ms(240000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(5u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(300000u, env.fsm.sync_backoff_ms());

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs + 465000u, 150u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(30000u, env.fsm.sync_backoff_ms());
}

void test_fsm_request_force_sync_resets_backoff_and_attempts_now() {
    FsmConfig cfg = make_cfg(true);
    cfg.enable_sync_backoff = true;
    FsmEnv env(cfg);
    env.net.set_connect_result(false);
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    env.clk.advance_ms(15000u);
    env.fsm.tick();
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(60000u, env.fsm.sync_backoff_ms());

    env.fsm.request_force_sync();
    TEST_ASSERT_EQUAL_UINT32(30000u, env.fsm.sync_backoff_ms());

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT32(2u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(60000u, env.fsm.sync_backoff_ms());
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));
}

void test_fsm_external_pipeline_callbacks() {
    FsmConfig cfg = make_cfg(true);
    cfg.external_recorder_pipeline = true;
    CallbackCtx cb;
    cfg.cb_ctx = &cb;
    cfg.on_start_ride = callback_start_ride;
    cfg.on_close_and_yield = callback_close_and_yield;
    cfg.on_resume_logging = callback_resume_logging;

    FsmEnv env(cfg);
    env.net.set_connect_result(true);
    env.net.set_canned_response(200, "{\"status\":\"OK\"}");
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, cb.start_calls);

    env.clk.advance_ms(15000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::IDLE_SYNCED), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(1u, cb.close_calls);
    TEST_ASSERT_EQUAL_UINT32(1u, cb.resume_calls);
    TEST_ASSERT_EQUAL_UINT32(0u, env.net.stream_calls());
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.post_calls());
}

void test_fsm_post_health_uses_fill_live_metrics() {
    FsmConfig cfg = make_cfg(true);
    cfg.external_recorder_pipeline = true;
    CallbackCtx cb;
    cb.free_sram_kb = 123u;
    cb.ring_high_water = 777u;
    cb.storage_max_write_ms = 42u;
    cb.uart_rx_drops = 3u;
    cb.storage_write_errors = 2u;
    cfg.cb_ctx = &cb;
    cfg.on_start_ride = callback_start_ride;
    cfg.on_close_and_yield = callback_close_and_yield;
    cfg.on_resume_logging = callback_resume_logging;
    cfg.fill_live_metrics = callback_fill_live_metrics;

    FsmEnv env(cfg);
    env.net.set_connect_result(true);
    env.net.set_canned_response(200, "{\"status\":\"OK\"}");
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    env.clk.advance_ms(15000u);
    env.fsm.tick();
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::IDLE_SYNCED), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, cb.fill_calls);

    const std::string body(reinterpret_cast<const char*>(env.net.captured_body().data()),
                           env.net.captured_body().size());
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"free_sram_kb\":123"));
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"ring_high_water\":777"));
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"storage_max_write_ms\":42"));
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"uart_rx_drops\":3"));
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "\"storage_write_errors\":2"));
}

void test_fsm_red_light_stop_keeps_part_unsplit() {
    FsmEnv env(make_cfg(false));
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT8(led_u8(amtis::IStatusLed::LedState::ACQUIRING),
                            led_u8(env.led.current()));

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT8(led_u8(amtis::IStatusLed::LedState::LOGGING),
                            led_u8(env.led.current()));
    TEST_ASSERT_TRUE(env.recorder.is_recording());
    TEST_ASSERT_NOT_NULL(env.recorder.active_path());
    const std::string part_path(env.recorder.active_path());
    TEST_ASSERT_EQUAL_UINT32(1u, count_suffix(env.fs, ".bin.part"));
    TEST_ASSERT_EQUAL_UINT32(0u, count_suffix(env.fs, ".bin"));

    env.clk.advance_ms(15000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT8(led_u8(amtis::IStatusLed::LedState::SYNCING),
                            led_u8(env.led.current()));

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(0u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(64u,
                             static_cast<uint32_t>(env.fs.file_size(part_path.c_str())));
    TEST_ASSERT_EQUAL_UINT32(1u, count_suffix(env.fs, ".bin.part"));
    TEST_ASSERT_EQUAL_UINT32(0u, count_suffix(env.fs, ".bin"));
    TEST_ASSERT_FALSE(env.fs.exists("RID_1_1767225600000.bin"));

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs + 15000u, 150u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_TRUE(env.recorder.is_recording());
    TEST_ASSERT_EQUAL_STRING(part_path.c_str(), env.recorder.active_path());
    TEST_ASSERT_EQUAL_UINT32(1u, count_suffix(env.fs, ".bin.part"));
}

void test_fsm_movement_abort_returns_to_riding() {
    FsmEnv env(make_cfg(false));
    env.clk.set_wall_unix_ms(kStartUnixMs);
    env.fsm.begin();

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs, 10u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));

    env.clk.advance_ms(15000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs + 15000u, 139u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    env.fsm.on_telemetry(make_telemetry(kStartUnixMs + 15000u, 140u));
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::RIDING_LOG), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT8(led_u8(amtis::IStatusLed::LedState::LOGGING),
                            led_u8(env.led.current()));
    TEST_ASSERT_EQUAL_UINT32(0u, env.net.connect_calls());
}

void test_fsm_underground_garage_sync_flow() {
    FsmEnv env(make_cfg(true));
    env.net.set_connect_result(true);
    env.clk.set_wall_unix_ms(kStartUnixMs);

    const std::string name = "RID_1_1767225600000.bin";
    const std::string path = "rides/" + name;
    const std::string synced = "rides/RID_1_1767225600000.synced";
    const std::vector<uint8_t> file = make_ride_file_bytes();
    TEST_ASSERT_TRUE(env.fs.open_append(path.c_str()));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(file.size()),
                             static_cast<uint32_t>(env.fs.write(file.data(), file.size())));
    TEST_ASSERT_TRUE(env.fs.sync());
    env.fs.close();

    SoftwareCryptoProvider sw;
    const std::string sha = sha256_hex(sw, file.data(), file.size());
    env.net.set_canned_response(200, ack_body("DUPLICATE", sha, 1u));

    env.fsm.begin();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));

    env.clk.advance_ms(30000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::IDLE_SYNCED), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT8(led_u8(amtis::IStatusLed::LedState::IDLE_SYNCED),
                            led_u8(env.led.current()));
    TEST_ASSERT_FALSE(env.fs.exists(path.c_str()));
    TEST_ASSERT_TRUE(env.fs.exists(synced.c_str()));
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.stream_calls());
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.post_calls());
}

void test_fsm_boot_health_checkin_with_zero_unsynced_bins() {
    FsmEnv env(make_cfg(true));
    env.net.set_connect_result(true);
    env.net.set_canned_response(200, "{\"status\":\"ok\"}");
    env.clk.set_wall_unix_ms(kStartUnixMs);

    env.fsm.begin();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
    TEST_ASSERT_FALSE(env.fsm.boot_health_attempted());

    env.clk.advance_ms(30000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));
    TEST_ASSERT_TRUE(env.fsm.boot_health_attempted());

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::IDLE_SYNCED), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_EQUAL_UINT32(0u, env.net.stream_calls());
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.post_calls());
    TEST_ASSERT_EQUAL_INT32(200, env.fsm.last_http_status());
    TEST_ASSERT_LESS_THAN_INT8(0, env.fsm.last_wifi_rssi());
}

void test_fsm_boot_health_checkin_does_not_loop_on_wifi_fail() {
    FsmEnv env(make_cfg(true));
    env.net.set_connect_result(false);
    env.clk.set_wall_unix_ms(kStartUnixMs);

    env.fsm.begin();
    env.clk.advance_ms(30000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::HOME_DWELL_WIFI_SCAN),
                            state_u8(env.fsm.state()));

    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
    TEST_ASSERT_TRUE(env.fsm.boot_health_attempted());

    // Subsequent ticks without GNSS fix and 0 unsynced bins must NOT retry Wi-Fi scan.
    env.clk.advance_ms(60000u);
    env.fsm.tick();
    env.clk.advance_ms(60000u);
    env.fsm.tick();
    TEST_ASSERT_EQUAL_UINT8(state_u8(FsmState::ACQUIRE_FIX), state_u8(env.fsm.state()));
    TEST_ASSERT_EQUAL_UINT32(1u, env.net.connect_calls());
}

} // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_sha256_known_answer);
    RUN_TEST(test_hmac_sha256_contract_vectors);
    RUN_TEST(test_canonical_rejects_bad_inputs);
    RUN_TEST(test_sign_request_is_canonical_and_nonces_differ);
    RUN_TEST(test_device_id_and_ride_filename_validation);
    RUN_TEST(test_verify_upload_ack_statuses);
    RUN_TEST(test_upload_ride_file_accepted_and_duplicate);
    RUN_TEST(test_upload_ride_file_rejections);
    RUN_TEST(test_post_health_snapshot_zero_ride);
    RUN_TEST(test_fsm_state_and_led_mapping);
    RUN_TEST(test_haversine_distance);
    RUN_TEST(test_fsm_red_light_stop_keeps_part_unsplit);
    RUN_TEST(test_fsm_movement_abort_returns_to_riding);
    RUN_TEST(test_fsm_underground_garage_sync_flow);
    RUN_TEST(test_fsm_fault_recovery_retry_and_callback);
    RUN_TEST(test_fsm_sync_backoff_doubles_and_caps);
    RUN_TEST(test_fsm_request_force_sync_resets_backoff_and_attempts_now);
    RUN_TEST(test_fsm_external_pipeline_callbacks);
    RUN_TEST(test_fsm_post_health_uses_fill_live_metrics);
    RUN_TEST(test_fsm_boot_health_checkin_with_zero_unsynced_bins);
    RUN_TEST(test_fsm_boot_health_checkin_does_not_loop_on_wifi_fail);
    return UNITY_END();
}