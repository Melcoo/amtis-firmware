#include <unity.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "core/diagnostics.h"
#include "telemetry_pack.h"
#include "telemetry_types.h"

#include "mocks/mock_nvs_store.h"
#include "../test_contracts/tiny_json.h"

namespace {

using amtis::test::MockNvsStore;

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

uint64_t udev(const tinyjson::Value& obj, const char* key) {
    return static_cast<uint64_t>(ifield(obj, key));
}

void test_nvs_crc32_known_vector() {
    const char* digits = "123456789";
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u,
                            amtis::crc32_ieee(reinterpret_cast<const uint8_t*>(digits), 9u));
}

void test_nvs_roundtrip_and_corruption_rejection() {
    MockNvsStore nvs;
    amtis::NvsDiagState st{};
    st.version = 1u;
    st.boot_count = 42u;
    for (uint32_t i = 0u; i < 12u; ++i) {
        st.reset_hist[i] = i * 7u;
    }
    st.rides_started = 5u;
    st.parts_recovered = 2u;
    st.parts_discarded = 1u;
    st.uploads_ok = 11u;
    st.uploads_err = 1u;
    st.http_err = 3u;
    st.uart_drops_total = 9u;
    st.storage_err_total = 4u;
    st.last_shutdown_unix_s = 1767225500ULL;
    st.max_mcu_temp_c = 47;

    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::save_nvs(nvs, st));
    TEST_ASSERT_EQUAL_UINT32(1u, nvs.commit_count());
    TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(nvs.blob_map().size()));

    amtis::NvsDiagState loaded{};
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded));
    TEST_ASSERT_EQUAL_MEMORY(&st, &loaded, sizeof(st));

    std::vector<uint8_t> blob = nvs.blob_map().begin()->second;
    TEST_ASSERT_EQUAL_UINT32(sizeof(amtis::NvsDiagState),
                             static_cast<uint32_t>(blob.size()));
    blob[5] ^= 0xFFu;
    TEST_ASSERT_TRUE(nvs.set_blob(nvs.blob_map().begin()->first.c_str(), blob.data(), blob.size()));
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded));

    blob = nvs.blob_map().begin()->second;
    TEST_ASSERT_TRUE(nvs.set_blob(nvs.blob_map().begin()->first.c_str(), blob.data(),
                                  blob.size() - 1u));
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded));
}

void test_nvs_histogram_rollover_persists() {
    MockNvsStore nvs;
    amtis::NvsDiagState st{};
    st.version = 1u;
    st.boot_count = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < 24u; ++i) {
        st.reset_hist[i % 12u] += 1u;
    }
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::save_nvs(nvs, st));

    amtis::NvsDiagState loaded{};
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, loaded.boot_count);
    for (uint32_t i = 0u; i < 12u; ++i) {
        TEST_ASSERT_EQUAL_UINT32(2u, loaded.reset_hist[i]);
    }

    loaded.boot_count = loaded.boot_count + 1u;
    TEST_ASSERT_EQUAL_UINT32(0u, loaded.boot_count);
    loaded.reset_hist[0] += 1u;
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::save_nvs(nvs, loaded));
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded));
    TEST_ASSERT_EQUAL_UINT32(0u, loaded.boot_count);
    TEST_ASSERT_EQUAL_UINT32(3u, loaded.reset_hist[0]);
    TEST_ASSERT_EQUAL_UINT32(2u, loaded.reset_hist[11]);
}

void test_nvs_save_commit_failure() {
    MockNvsStore nvs;
    nvs.fail_commit(true);
    amtis::NvsDiagState st{};
    st.boot_count = 1u;
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::save_nvs(nvs, st));
}

void test_breadcrumb_magic_and_crc_validation() {
    amtis::RtcCrashBreadcrumb bc{};
    bc.magic = amtis::kCrashBreadcrumbMagic;
    bc.version = 1u;
    bc.uptime_sec = 321u;
    bc.free_sram_kb = 188u;
    bc.fsm_state = 3u;
    bc.reset_reason = 4u;
    bc.max_temp_c = 55;
    amtis::DiagnosticsEngine::seal_breadcrumb(bc);
    TEST_ASSERT_EQUAL_HEX32(0x414D5442u, bc.magic);
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::validate_breadcrumb(bc));

    amtis::RtcCrashBreadcrumb bad_crc = bc;
    bad_crc.crc32 ^= 1u;
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::validate_breadcrumb(bad_crc));

    amtis::RtcCrashBreadcrumb bad_magic = bc;
    amtis::DiagnosticsEngine::seal_breadcrumb(bad_magic);
    bad_magic.magic = 0xDEADBEEFu;
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::validate_breadcrumb(bad_magic));

    amtis::RtcCrashBreadcrumb zero{};
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::validate_breadcrumb(zero));
}

void test_thermal_cold_and_warm_reset() {
    amtis::DiagnosticsEngine cold;
    cold.init_boot_thermal(amtis::ResetReason::POWERON, 100000ULL, 100000ULL - 1800ULL, 7);
    TEST_ASSERT_FALSE(cold.is_hot_boot());
    TEST_ASSERT_EQUAL_INT8(35, cold.estimate_housing_temp_c(42));

    const amtis::DiagRecordV2 cold_rec = cold.build_diag_record(
        1767225600000ULL, 42, amtis::ResetReason::POWERON, 200u, 512u, 12u, 0u, 0u, 120u);
    TEST_ASSERT_EQUAL_INT8(35, cold_rec.housing_temp_c);
    const uint8_t* cold_raw = reinterpret_cast<const uint8_t*>(&cold_rec);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(cold_raw));
    TEST_ASSERT_TRUE(amtis::is_diag_block(cold_raw));
    TEST_ASSERT_EQUAL_HEX8(amtis::kRecordTypeDiagMask,
                           static_cast<uint8_t>(cold_rec.record_type & amtis::kRecordTypeDiagMask));
    TEST_ASSERT_EQUAL_HEX8(0u,
                           static_cast<uint8_t>(cold_rec.record_type & amtis::kDiagHotBootMask));

    amtis::DiagnosticsEngine warm;
    warm.init_boot_thermal(amtis::ResetReason::SW, 100000ULL, 100000ULL, 7);
    TEST_ASSERT_TRUE(warm.is_hot_boot());
    TEST_ASSERT_EQUAL_INT8(amtis::kTempUncalibrated, warm.estimate_housing_temp_c(42));

    const amtis::DiagRecordV2 warm_rec = warm.build_diag_record(
        1767225600000ULL, 42, amtis::ResetReason::SW, 200u, 512u, 12u, 0u, 0u, 120u);
    TEST_ASSERT_EQUAL_INT8(amtis::kTempUncalibrated, warm_rec.housing_temp_c);
    const uint8_t* warm_raw = reinterpret_cast<const uint8_t*>(&warm_rec);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(warm_raw));
    TEST_ASSERT_TRUE(amtis::is_diag_block(warm_raw));
    TEST_ASSERT_EQUAL_HEX8(amtis::kDiagHotBootMask,
                           static_cast<uint8_t>(warm_rec.record_type & amtis::kDiagHotBootMask));
}

void test_thermal_boundaries_and_clock_rollback() {
    amtis::DiagnosticsEngine boundary;
    boundary.init_boot_thermal(amtis::ResetReason::POWERON, 100000ULL,
                               100000ULL - 1799ULL, 7);
    TEST_ASSERT_TRUE(boundary.is_hot_boot());

    amtis::DiagnosticsEngine exact;
    exact.init_boot_thermal(amtis::ResetReason::POWERON, 100000ULL,
                            100000ULL - 1800ULL, 7);
    TEST_ASSERT_FALSE(exact.is_hot_boot());

    amtis::DiagnosticsEngine rollback;
    rollback.init_boot_thermal(amtis::ResetReason::POWERON, 100ULL, 200ULL, 7);
    TEST_ASSERT_TRUE(rollback.is_hot_boot());
    TEST_ASSERT_EQUAL_INT8(amtis::kTempUncalibrated, rollback.estimate_housing_temp_c(42));
}

void test_diag_record_vectors() {
    const std::vector<tinyjson::Value>& cases =
        field(vectors(), "diag_record_v2").as_array();
    TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(cases.size()));

    for (const tinyjson::Value& c : cases) {
        amtis::DiagnosticsEngine engine;
        const uint8_t reason = static_cast<uint8_t>(ifield(c, "reset_reason"));
        const uint64_t unix_ms = udev(c, "unix_ms");
        engine.init_boot_thermal(static_cast<amtis::ResetReason>(reason),
                                 unix_ms / 1000ULL, 0ULL, 7);

        const amtis::DiagRecordV2 built = engine.build_diag_record(
            unix_ms,
            static_cast<int8_t>(ifield(c, "mcu_temp_c")),
            static_cast<amtis::ResetReason>(reason),
            static_cast<uint16_t>(ifield(c, "free_sram_kb")),
            static_cast<uint16_t>(ifield(c, "rb_high_water")),
            static_cast<uint16_t>(ifield(c, "storage_max_write_ms")),
            static_cast<uint16_t>(ifield(c, "uart_rx_drops")),
            static_cast<uint16_t>(ifield(c, "storage_write_errors")),
            static_cast<uint32_t>(ifield(c, "uptime_sec")));

        const std::vector<uint8_t> expected = decode_hex(field(c, "raw_hex").as_string());
        TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(expected.size()));
        TEST_ASSERT_EQUAL_MEMORY(expected.data(), &built, 32u);

        const uint8_t* raw = reinterpret_cast<const uint8_t*>(&built);
        TEST_ASSERT_TRUE(amtis::verify_block_crc(raw));
        TEST_ASSERT_TRUE(amtis::is_diag_block(raw));
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(ifield(c, "record_type")),
                               built.record_type);
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(built.record_type & amtis::kDiagHotBootMask),
                               static_cast<uint8_t>(engine.is_hot_boot() ? 1u : 0u));

        amtis::DiagRecordV2 corrupted = built;
        reinterpret_cast<uint8_t*>(&corrupted)[8] ^= 0xFFu;
        TEST_ASSERT_FALSE(amtis::verify_block_crc(
            reinterpret_cast<const uint8_t*>(&corrupted)));
    }
}

void test_health_json_matches_contract_vector() {
    const std::vector<tinyjson::Value>& hm =
        field(vectors(), "hmac_sha256_vectors").as_array();
    TEST_ASSERT_TRUE(hm.size() >= 2u);
    const tinyjson::Value& entry = hm[1];

    const std::vector<uint8_t> body_bytes =
        decode_hex(field(entry, "body_hex").as_string());
    const std::string expected(body_bytes.begin(), body_bytes.end());
    const tinyjson::Value body = tinyjson::parse(expected);

    const std::string fsm_state = field(body, "fsm_state").as_string();
    amtis::HealthSnapshot s{};
    std::snprintf(s.device_id, sizeof(s.device_id), "%s",
                  field(body, "device_id").as_string().c_str());
    s.uptime_sec = static_cast<uint32_t>(ifield(body, "uptime_sec"));
    s.reset_reason = static_cast<uint8_t>(ifield(body, "reset_reason"));
    s.fsm_state = fsm_state.c_str();
    s.free_sram_kb = static_cast<uint16_t>(ifield(body, "free_sram_kb"));
    s.ring_high_water = static_cast<uint16_t>(ifield(body, "ring_high_water"));
    s.storage_max_write_ms = static_cast<uint16_t>(ifield(body, "storage_max_write_ms"));
    s.uart_rx_drops = static_cast<uint16_t>(ifield(body, "uart_rx_drops"));
    s.storage_write_errors = static_cast<uint16_t>(ifield(body, "storage_write_errors"));
    s.rssi_dbm = static_cast<int8_t>(ifield(body, "rssi_dbm"));
    s.mcu_temp_c = static_cast<int8_t>(ifield(body, "mcu_temp_c"));
    s.housing_temp_c = static_cast<int8_t>(ifield(body, "housing_temp_c"));

    std::vector<char> out(expected.size() + 1u, '\0');
    size_t out_len = 0u;
    TEST_ASSERT_TRUE(amtis::format_health_json(s, out.data(), out.size(), out_len));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expected.size()),
                             static_cast<uint32_t>(out_len));
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), out.data(), expected.size());
    TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(out[out_len]));

    out_len = 123u;
    TEST_ASSERT_FALSE(amtis::format_health_json(s, out.data(), expected.size(), out_len));
    out_len = 123u;
    TEST_ASSERT_FALSE(amtis::format_health_json(s, out.data(), 1u, out_len));
    TEST_ASSERT_FALSE(amtis::format_health_json(s, nullptr, 100u, out_len));
}

} // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_nvs_crc32_known_vector);
    RUN_TEST(test_nvs_roundtrip_and_corruption_rejection);
    RUN_TEST(test_nvs_histogram_rollover_persists);
    RUN_TEST(test_nvs_save_commit_failure);
    RUN_TEST(test_breadcrumb_magic_and_crc_validation);
    RUN_TEST(test_thermal_cold_and_warm_reset);
    RUN_TEST(test_thermal_boundaries_and_clock_rollback);
    RUN_TEST(test_diag_record_vectors);
    RUN_TEST(test_health_json_matches_contract_vector);
    return UNITY_END();
}