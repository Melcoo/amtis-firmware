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

void test_boot_history_ring_rollover_60s_uptime_and_short_boots() {
    MockNvsStore nvs;
    amtis::NvsDiagState diag{};
    amtis::BootHistoryRing hist{};

    // Simulate 20 boots across NVS saves and cold-loss reloads.
    // Boots 1, 2, 3 end < 60s (15s, 45s, 59s); boots 4..20 reach >= 60s.
    uint32_t expected_total_up = 0u;
    for (uint32_t boot = 1u; boot <= 20u; ++boot) {
        amtis::NvsDiagState loaded_diag{};
        amtis::BootHistoryRing loaded_hist{};
        if (boot > 1u) {
            TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_nvs(nvs, loaded_diag));
            TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_boot_history(nvs, loaded_hist));
        } else {
            loaded_diag.version = amtis::kNvsDiagVersion;
        }
        loaded_diag.boot_count = boot;
        amtis::DiagnosticsEngine::start_boot_session(
            loaded_diag, loaded_hist, boot, static_cast<uint8_t>(amtis::ResetReason::POWERON),
            22);

        uint32_t last_acc = 0u;
        const uint32_t target_up =
            (boot == 1u) ? 15u : ((boot == 2u) ? 45u : ((boot == 3u) ? 59u : (boot == 4u ? 60u : 120u)));
        if (target_up >= 60u) {
            amtis::DiagnosticsEngine::accumulate_uptime(loaded_diag, loaded_hist, 60u, last_acc);
        }
        amtis::DiagnosticsEngine::accumulate_uptime(loaded_diag, loaded_hist, target_up, last_acc);
        expected_total_up += target_up;

        amtis::BootSessionEntry* slot = amtis::DiagnosticsEngine::active_boot_slot(loaded_hist);
        TEST_ASSERT_NOT_NULL(slot);
        slot->first_utc_s = 1796900000u + boot;
        slot->ride_bytes = boot * 1000u;
        slot->max_sats = static_cast<uint8_t>(10u + (boot % 8u));
        slot->last_wifi_rssi = -68;
        if ((boot % 2u) == 0u) {
            slot->flags = static_cast<uint8_t>(slot->flags | amtis::kBootFlagSyncedOk);
        }

        TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::save_nvs(nvs, loaded_diag));
        TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::save_boot_history(nvs, loaded_hist));
        diag = loaded_diag;
        hist = loaded_hist;
    }

    TEST_ASSERT_EQUAL_UINT32(3u, diag.short_boot_count);
    TEST_ASSERT_EQUAL_UINT32(expected_total_up, diag.total_uptime_sec);
    TEST_ASSERT_EQUAL_UINT8(16u, hist.count);
    TEST_ASSERT_EQUAL_UINT8(4u, hist.write_idx);

    const amtis::BootSessionEntry* newest = amtis::DiagnosticsEngine::active_boot_slot(hist);
    TEST_ASSERT_NOT_NULL(newest);
    TEST_ASSERT_EQUAL_UINT32(20u, newest->boot_id);
    TEST_ASSERT_EQUAL_UINT32(120u, newest->uptime_sec);
    TEST_ASSERT_EQUAL_UINT32(20000u, newest->ride_bytes);

    // Oldest retained entry in FIFO ring must be boot #5.
    const amtis::BootSessionEntry& oldest = hist.entries[hist.write_idx];
    TEST_ASSERT_EQUAL_UINT32(5u, oldest.boot_id);
    TEST_ASSERT_EQUAL_UINT32(120u, oldest.uptime_sec);

    // Corrupting persisted ring blob must fail cleanly without false acceptance.
    std::vector<uint8_t> raw(sizeof(amtis::BootHistoryRing), 0u);
    std::memcpy(raw.data(), &hist, sizeof(hist));
    raw[24u] ^= 0xFFu;
    TEST_ASSERT_TRUE(nvs.set_blob("boot_hist", raw.data(), raw.size()));
    amtis::BootHistoryRing bad_hist{};
    TEST_ASSERT_FALSE(amtis::DiagnosticsEngine::load_boot_history(nvs, bad_hist));
}

void test_nvs_v1_migration_preserves_counters() {
    struct V1Blob {
        uint32_t version;
        uint32_t boot_count;
        uint32_t reset_hist[12];
        uint32_t rides_started;
        uint32_t parts_recovered;
        uint32_t parts_discarded;
        uint32_t uploads_ok;
        uint32_t uploads_err;
        uint32_t http_err;
        uint32_t uart_drops_total;
        uint32_t storage_err_total;
        uint64_t last_shutdown_unix_s;
        int8_t max_mcu_temp_c;
        uint8_t pad[3];
        uint32_t crc32;
    };
    static_assert(sizeof(V1Blob) == 104u, "V1Blob size must match legacy layout");

    V1Blob v1{};
    v1.version = 1u;
    v1.boot_count = 6u;
    v1.reset_hist[1] = 5u;
    v1.reset_hist[3] = 1u;
    v1.rides_started = 4u;
    v1.parts_recovered = 1u;
    v1.uploads_ok = 3u;
    v1.last_shutdown_unix_s = 1796902500ull;
    v1.max_mcu_temp_c = 50;
    v1.crc32 = amtis::crc32_ieee(reinterpret_cast<const uint8_t*>(&v1),
                                 offsetof(V1Blob, crc32));

    MockNvsStore nvs;
    TEST_ASSERT_TRUE(nvs.set_blob("diag_state", reinterpret_cast<const uint8_t*>(&v1), sizeof(v1)));

    amtis::NvsDiagState out{};
    TEST_ASSERT_TRUE(amtis::DiagnosticsEngine::load_nvs(nvs, out));
    TEST_ASSERT_EQUAL_UINT32(amtis::kNvsDiagVersion, out.version);
    TEST_ASSERT_EQUAL_UINT32(6u, out.boot_count);
    TEST_ASSERT_EQUAL_UINT32(5u, out.reset_hist[1]);
    TEST_ASSERT_EQUAL_UINT32(1u, out.reset_hist[3]);
    TEST_ASSERT_EQUAL_UINT32(1u, out.parts_recovered);
    TEST_ASSERT_EQUAL_UINT32(3u, out.uploads_ok);
    TEST_ASSERT_EQUAL_INT8(50, out.max_mcu_temp_c);
    TEST_ASSERT_EQUAL_UINT32(0u, out.total_uptime_sec);
    TEST_ASSERT_EQUAL_UINT32(0u, out.short_boot_count);
}

void test_health_json_enriched_fields_within_budget() {
    amtis::NvsDiagState diag{};
    diag.version = amtis::kNvsDiagVersion;
    diag.boot_count = 7u;
    diag.reset_hist[1] = 6u;
    diag.reset_hist[3] = 1u;
    diag.total_uptime_sec = 942u;
    diag.short_boot_count = 2u;
    diag.uploads_ok = 5u;

    amtis::BootHistoryRing hist{};
    for (uint32_t i = 1u; i <= 16u; ++i) {
        amtis::DiagnosticsEngine::start_boot_session(
            diag, hist, i, static_cast<uint8_t>(amtis::ResetReason::POWERON), 25);
        amtis::BootSessionEntry* slot = amtis::DiagnosticsEngine::active_boot_slot(hist);
        TEST_ASSERT_NOT_NULL(slot);
        slot->uptime_sec = 60u * i;
        slot->first_utc_s = 1796900000u + i;
        slot->ride_bytes = 222688u;
        slot->max_sats = 14u;
        slot->last_wifi_rssi = -70;
    }

    amtis::HealthSnapshot snap{};
    std::strcpy(snap.device_id, "90:DA:72:4A:E3:10");
    snap.uptime_sec = 120u;
    snap.reset_reason = 1u;
    snap.fsm_state = "HOME_SYNC";
    snap.free_sram_kb = 210u;
    snap.ring_high_water = 3u;
    snap.storage_max_write_ms = 5u;
    snap.rssi_dbm = -70;
    snap.mcu_temp_c = 41;
    snap.housing_temp_c = 38;
    snap.boot_count = 7u;
    snap.reset_hist = diag.reset_hist;
    snap.storage_backend = "littlefs";
    snap.storage_used_bytes = 204800ull;
    snap.storage_total_bytes = 6291456ull;
    snap.diag_state = &diag;
    snap.boot_history = &hist;

    char buf[3072]{};
    size_t out_len = 0u;
    TEST_ASSERT_TRUE(amtis::format_health_json(snap, buf, sizeof(buf), out_len));
    TEST_ASSERT_LESS_THAN_UINT32(3072u, static_cast<uint32_t>(out_len));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"boot_count\":7"));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"storage_backend\":\"littlefs\""));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"reset_histogram\":{"));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"total_uptime_sec\":942"));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"recent_boots\":["));
    // Recent window shows at most 6 latest boots (#11..#16), excluding #10.
    TEST_ASSERT_NULL(std::strstr(buf, "\"boot_id\":10,"));
    TEST_ASSERT_NOT_NULL(std::strstr(buf, "\"boot_id\":16,"));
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
    RUN_TEST(test_boot_history_ring_rollover_60s_uptime_and_short_boots);
    RUN_TEST(test_nvs_v1_migration_preserves_counters);
    RUN_TEST(test_health_json_enriched_fields_within_budget);
    return UNITY_END();
}