#include "task_context.h"

#if defined(ESP_PLATFORM)

#include <cstring>

#include <esp_task_wdt.h>

#include "certs/root_ca.h"
#include "core/ubx_protocol.h"

#if defined(__has_include)
#if __has_include("config_local.h")
#include "config_local.h"
#endif
#endif

#ifndef AMTIS_LOCAL_WIFI_SSID
#define AMTIS_LOCAL_WIFI_SSID ""
#endif
#ifndef AMTIS_LOCAL_WIFI_PSK
#define AMTIS_LOCAL_WIFI_PSK ""
#endif
#ifndef AMTIS_LOCAL_SERVER_URL
#define AMTIS_LOCAL_SERVER_URL "https://amtis.example.com"
#endif
#ifndef AMTIS_LOCAL_DEVICE_KEY_HEX
#define AMTIS_LOCAL_DEVICE_KEY_HEX                                                     \
    "0000000000000000000000000000000000000000000000000000000000000000"
#endif
#ifndef AMTIS_LOCAL_HOME_LAT_E7
#define AMTIS_LOCAL_HOME_LAT_E7 0
#endif
#ifndef AMTIS_LOCAL_HOME_LON_E7
#define AMTIS_LOCAL_HOME_LON_E7 0
#endif
#ifndef AMTIS_LOCAL_HOME_RADIUS_M
#define AMTIS_LOCAL_HOME_RADIUS_M 150
#endif
#ifndef AMTIS_GNSS_MEAS_RATE_MS
#define AMTIS_GNSS_MEAS_RATE_MS 100
#endif

namespace amtis {
namespace {

constexpr uint8_t kDefaultLedGpio = 48u;
constexpr size_t kDeviceKeyBytes = 32u;

FsmConfig g_boot_cfg{};

void copy_cstr(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (src == nullptr) {
        return;
    }
    size_t i = 0u;
    while (i + 1u < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

bool hex_nibble(char c, uint8_t& out) noexcept {
    if (c >= '0' && c <= '9') {
        out = static_cast<uint8_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<uint8_t>(10 + c - 'a');
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<uint8_t>(10 + c - 'A');
        return true;
    }
    return false;
}

bool parse_hex32(const char* s, uint8_t out[kDeviceKeyBytes]) noexcept {
    if (s == nullptr || out == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < kDeviceKeyBytes; ++i) {
        uint8_t hi = 0u;
        uint8_t lo = 0u;
        if (!hex_nibble(s[i * 2u], hi) || !hex_nibble(s[i * 2u + 1u], lo)) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4u) | lo);
    }
    return s[kDeviceKeyBytes * 2u] == '\0';
}

bool load_string(INvsStore& nvs, const char* key, char* out, size_t cap) noexcept {
    uint8_t blob[128];
    size_t len = 0u;
    if (!nvs.get_blob(key, blob, sizeof(blob), len) || len == 0u || len > cap) {
        return false;
    }
    std::memcpy(out, blob, len);
    if (out[len - 1u] != '\0') {
        if (len == cap) {
            return false;
        }
        out[len] = '\0';
    }
    return true;
}

bool safe_led_gpio(uint32_t gpio) noexcept {
    if (gpio > 48u) {
        return false;
    }
    if (gpio >= 1u && gpio <= 7u) {
        return false;
    }
    if (gpio == 19u || gpio == 20u) {
        return false;
    }
    return true;
}

bool wait_storage_ack(AmtisRuntime& rt, uint32_t expected_id, uint32_t wait_ms,
                      bool* out_ok) noexcept {
    bool ok = false;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(wait_ms);
    while (static_cast<int32_t>(xTaskGetTickCount() - deadline) < 0) {
        if (rt.storage_ack_sem != nullptr &&
            xSemaphoreTake(rt.storage_ack_sem, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (rt.ack_id.load() == expected_id) {
                ok = rt.ack_status.load() == 1;
                break;
            }
            continue;
        }
        (void)esp_task_wdt_reset();
    }
    if (out_ok != nullptr) {
        *out_ok = ok;
    }
    return ok;
}

} // namespace

RuntimeSettings& settings() noexcept {
    static RuntimeSettings s{};
    return s;
}

void settings_apply_defaults() noexcept {
    RuntimeSettings& s = settings();
    std::memset(&s, 0, sizeof(s));
    copy_cstr(s.wifi_ssid, sizeof(s.wifi_ssid), AMTIS_LOCAL_WIFI_SSID);
    copy_cstr(s.wifi_psk, sizeof(s.wifi_psk), AMTIS_LOCAL_WIFI_PSK);
    copy_cstr(s.server_url, sizeof(s.server_url), AMTIS_LOCAL_SERVER_URL);
    if (s.server_url[0] == '\0') {
        copy_cstr(s.server_url, sizeof(s.server_url), "https://amtis.example.com");
    }
    s.have_wifi = s.wifi_ssid[0] != '\0';
    if (!parse_hex32(AMTIS_LOCAL_DEVICE_KEY_HEX, s.device_key)) {
        std::memset(s.device_key, 0, sizeof(s.device_key));
    }
    for (size_t i = 0u; i < kDeviceKeyBytes; ++i) {
        if (s.device_key[i] != 0u) {
            s.have_device_key = true;
            break;
        }
    }
    s.home_lat_e7 = static_cast<int32_t>(AMTIS_LOCAL_HOME_LAT_E7);
    s.home_lon_e7 = static_cast<int32_t>(AMTIS_LOCAL_HOME_LON_E7);
    s.home_radius_m = static_cast<uint32_t>(AMTIS_LOCAL_HOME_RADIUS_M);
    s.led_gpio = kDefaultLedGpio;
    {
        const uint8_t default_hz =
            gnss_meas_ms_to_rate_hz(static_cast<uint16_t>(AMTIS_GNSS_MEAS_RATE_MS));
        s.gnss_rate_hz = (default_hz != 0u) ? default_hz : 5u;
    }
    s.reset_reason = static_cast<uint8_t>(ResetReason::UNKNOWN);
    s.boot_count = 1u;
    s.fw_git_hash = 0u;
    s.free_sram_kb = 0u;
}

bool settings_load(INvsStore& nvs) noexcept {
    RuntimeSettings& s = settings();
    bool any = false;

    if (load_string(nvs, "wifi_ssid", s.wifi_ssid, sizeof(s.wifi_ssid))) {
        s.have_wifi = s.wifi_ssid[0] != '\0';
        any = true;
    }
    if (load_string(nvs, "wifi_psk", s.wifi_psk, sizeof(s.wifi_psk))) {
        any = true;
    }
    if (load_string(nvs, "srv_url", s.server_url, sizeof(s.server_url))) {
        if (std::strncmp(s.server_url, "https://", 8u) != 0) {
            copy_cstr(s.server_url, sizeof(s.server_url), AMTIS_LOCAL_SERVER_URL);
        }
        any = true;
    }

    uint8_t key[32];
    size_t key_len = 0u;
    if (nvs.get_blob("dev_psk", key, sizeof(key), key_len) && key_len == sizeof(key)) {
        std::memcpy(s.device_key, key, sizeof(key));
        s.have_device_key = true;
        any = true;
    }

    uint32_t v = 0u;
    if (nvs.get_u32("home_lat", v)) {
        std::memcpy(&s.home_lat_e7, &v, sizeof(v));
        any = true;
    }
    if (nvs.get_u32("home_lon", v)) {
        std::memcpy(&s.home_lon_e7, &v, sizeof(v));
        any = true;
    }
    if (nvs.get_u32("home_rad", v)) {
        s.home_radius_m = v;
        any = true;
    }
    if (nvs.get_u32("led_gpio", v) && safe_led_gpio(v)) {
        s.led_gpio = static_cast<uint8_t>(v);
        any = true;
    }
    if (nvs.get_u32("gnss_rate", v) && v <= 10u &&
        gnss_rate_hz_to_meas_ms(static_cast<uint8_t>(v)) != 0u) {
        s.gnss_rate_hz = static_cast<uint8_t>(v);
        any = true;
    }
    return any;
}

FsmConfig build_fsm_config(const RuntimeSettings& s) noexcept {
    FsmConfig cfg{};
    cfg.home_lat_e7 = s.home_lat_e7;
    cfg.home_lon_e7 = s.home_lon_e7;
    cfg.geofence_m = s.home_radius_m;
    cfg.dwell_speed_cms = 42u;
    cfg.dwell_ms = 15000u;
    cfg.garage_nofix_ms = 30000u;
    cfg.abort_speed_cms = 140u;
    cfg.wifi_ssid = s.have_wifi ? s.wifi_ssid : nullptr;
    cfg.wifi_psk = s.have_wifi ? s.wifi_psk : nullptr;
    cfg.wifi_timeout_ms = 10000u;
    cfg.ride_dir = "/";
    std::memcpy(cfg.device_mac, s.mac, sizeof(cfg.device_mac));
    cfg.boot_count = s.boot_count;
    cfg.fw_git_hash = s.fw_git_hash;
    cfg.boot_temp_c = kTempUncalibrated;
    cfg.reset_reason = s.reset_reason;
    cfg.free_sram_kb = s.free_sram_kb;
    cfg.fault_retry_ms = 60000u;
    cfg.sync_backoff_init_ms = 30000u;
    cfg.sync_backoff_max_ms = 300000u;
    cfg.enable_sync_backoff = true;
    cfg.external_recorder_pipeline = true;
    cfg.cb_ctx = nullptr;
    cfg.on_start_ride = nullptr;
    cfg.on_close_and_yield = nullptr;
    cfg.on_resume_logging = nullptr;
    cfg.on_fault_recovery = nullptr;
    cfg.on_sntp_sync = nullptr;
    cfg.fill_live_metrics = nullptr;

    cfg.upload.base_url = s.server_url;
    cfg.upload.root_ca_pem = kRootCaPem;
    std::memcpy(cfg.upload.device_key, s.device_key, sizeof(cfg.upload.device_key));
    std::memcpy(cfg.upload.device_mac, s.mac, sizeof(cfg.upload.device_mac));
    cfg.upload.timeout_ms = 10000u;
    (void)format_device_id(cfg.upload.device_mac, cfg.upload.device_id);
    return cfg;
}

void LatestFixSnapshot::publish(const TelemetryRecordV2& r, uint32_t now_ms) noexcept {
    portENTER_CRITICAL(&mux);
    seq.store(seq.load(std::memory_order_relaxed) + 2u, std::memory_order_release);
    rec = r;
    updated_ms.store(now_ms, std::memory_order_relaxed);
    has_value.store(true, std::memory_order_relaxed);
    portEXIT_CRITICAL(&mux);
}

bool LatestFixSnapshot::read(TelemetryRecordV2& out, uint32_t& updated_ms_out) const noexcept {
    portENTER_CRITICAL(&mux);
    out = rec;
    updated_ms_out = updated_ms.load(std::memory_order_relaxed);
    const bool valid = has_value.load(std::memory_order_relaxed);
    portEXIT_CRITICAL(&mux);
    return valid;
}

AmtisRuntime::AmtisRuntime(const FsmConfig& cfg_in) noexcept
    : clock(),
      nvs(),
      storage(),
      uart(),
      temp_sensor(),
      led(static_cast<int>(settings().led_gpio)),
      net(),
      crypto(),
      diagnostics(),
      diag_state{},
      ring(),
      recorder(storage, clock),
      cfg(cfg_in),
      fsm(storage, clock, net, crypto, led, recorder, diagnostics, cfg),
      fixes() {}

void AmtisRuntime::init_rtos() noexcept {
    diag_mailbox = xQueueCreateStatic(
        static_cast<UBaseType_t>(4u), static_cast<UBaseType_t>(sizeof(DiagRecordV2)),
        diag_queue_storage, &diag_queue_struct);
    storage_cmd_queue = xQueueCreateStatic(
        static_cast<UBaseType_t>(4u), static_cast<UBaseType_t>(sizeof(StorageCmd)),
        cmd_queue_storage, &cmd_queue_struct);
    storage_ack_sem = xSemaphoreCreateCountingStatic(16u, 0u, &ack_sem_buf);
    storage_mutex = xSemaphoreCreateMutexStatic(&mutex_buf);
    rtos_ok = diag_mailbox != nullptr && storage_cmd_queue != nullptr &&
              storage_ack_sem != nullptr && storage_mutex != nullptr;
}

void runtime_init(const FsmConfig& cfg) noexcept {
    g_boot_cfg = cfg;
    AmtisRuntime& rt = runtime();
    rt.init_rtos();
}

AmtisRuntime& runtime() noexcept {
    static AmtisRuntime instance(g_boot_cfg);
    return instance;
}

bool storage_send_cmd(StorageCmdType type, uint64_t arg, uint32_t wait_ms,
                      bool* out_ok) noexcept {
    AmtisRuntime& rt = runtime();
    if (rt.storage_cmd_queue == nullptr || rt.storage_ack_sem == nullptr) {
        if (out_ok != nullptr) {
            *out_ok = false;
        }
        return false;
    }
    while (xSemaphoreTake(rt.storage_ack_sem, 0) == pdTRUE) {
    }
    rt.ack_status.store(0);
    uint32_t id = rt.cmd_seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (id == 0u) {
        id = rt.cmd_seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
    }
    StorageCmd cmd{};
    cmd.type = static_cast<uint8_t>(type);
    cmd.id = id;
    cmd.arg = arg;
    if (xQueueSend(rt.storage_cmd_queue, &cmd, pdMS_TO_TICKS(100)) != pdTRUE) {
        if (out_ok != nullptr) {
            *out_ok = false;
        }
        return false;
    }
    if (wait_ms == 0u) {
        if (out_ok != nullptr) {
            *out_ok = true;
        }
        return true;
    }
    return wait_storage_ack(rt, id, wait_ms, out_ok);
}

bool storage_send_cmd_async(StorageCmdType type, uint64_t arg) noexcept {
    return storage_send_cmd(type, arg, 0u, nullptr);
}

void storage_ack(uint32_t id, bool ok) noexcept {
    AmtisRuntime& rt = runtime();
    rt.ack_status.store(ok ? 1 : 0);
    rt.ack_id.store(id, std::memory_order_release);
    if (rt.storage_ack_sem != nullptr) {
        (void)xSemaphoreGive(rt.storage_ack_sem);
    }
}

} // namespace amtis

#endif // ESP_PLATFORM