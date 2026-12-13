#include "task_context.h"

#if defined(ESP_PLATFORM)

#include <cstdint>
#include <cstring>

#include <Arduino.h>
#include <esp_system.h>

#include "core/amtis_fsm.h"
#include "core/diagnostics.h"
#include "core/ubx_protocol.h"
#include "hal/esp_breadcrumb.h"

namespace amtis {
namespace {

constexpr uint32_t kTempIntervalMs = 60000u;
constexpr uint32_t kBreadcrumbIntervalMs = 10000u;
constexpr uint32_t kNvsIntervalMs = 60000u;
constexpr size_t kCliCap = 128u;
constexpr size_t kMaxTokens = 6u;

char g_line[kCliCap];
size_t g_line_len = 0u;
bool g_line_overflow = false;

void copy_cstr(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    size_t i = 0u;
    if (src != nullptr) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

uint16_t clamp_u16(uint32_t v) noexcept {
    return v > 0xFFFFu ? static_cast<uint16_t>(0xFFFFu) : static_cast<uint16_t>(v);
}

bool parse_hex32(const char* s, uint8_t out[32]) noexcept {
    if (s == nullptr || std::strlen(s) != 64u) {
        return false;
    }
    for (size_t i = 0u; i < 32u; ++i) {
        uint8_t value = 0u;
        for (size_t j = 0u; j < 2u; ++j) {
            const char c = s[i * 2u + j];
            uint8_t nibble = 0u;
            if (c >= '0' && c <= '9') {
                nibble = static_cast<uint8_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                nibble = static_cast<uint8_t>(10 + c - 'a');
            } else if (c >= 'A' && c <= 'F') {
                nibble = static_cast<uint8_t>(10 + c - 'A');
            } else {
                return false;
            }
            value = static_cast<uint8_t>((value << 4u) | nibble);
        }
        out[i] = value;
    }
    return true;
}

bool parse_i32_e7(const char* s, int32_t& out) noexcept {
    if (s == nullptr || s[0] == '\0') {
        return false;
    }
    bool neg = false;
    if (s[0] == '-' || s[0] == '+') {
        neg = s[0] == '-';
        ++s;
    }
    int64_t value = 0;
    int frac_digits = 0;
    bool seen_dot = false;
    bool any_digit = false;
    for (; *s != '\0'; ++s) {
        if (*s == '.' && !seen_dot) {
            seen_dot = true;
            continue;
        }
        if (*s < '0' || *s > '9') {
            return false;
        }
        any_digit = true;
        const int digit = *s - '0';
        if (!seen_dot) {
            value = value * 10 + digit;
            if (value > 1800000000LL) {
                return false;
            }
        } else if (frac_digits < 7) {
            value = value * 10 + digit;
            ++frac_digits;
        }
    }
    if (!any_digit) {
        return false;
    }
    while (frac_digits < 7) {
        value *= 10;
        ++frac_digits;
    }
    if (value > 1800000000LL) {
        return false;
    }
    out = neg ? static_cast<int32_t>(-value) : static_cast<int32_t>(value);
    return true;
}

bool parse_u32(const char* s, uint32_t& out) noexcept {
    if (s == nullptr || s[0] == '\0') {
        return false;
    }
    uint64_t value = 0u;
    for (const char* p = s; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        value = value * 10u + static_cast<uint64_t>(*p - '0');
        if (value > 0xFFFFFFFFull) {
            return false;
        }
    }
    out = static_cast<uint32_t>(value);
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

size_t tokenize(char* line, char* tokens[], size_t max_tokens) noexcept {
    size_t count = 0u;
    char* p = line;
    while (*p != '\0' && count < max_tokens) {
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        tokens[count++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            ++p;
        }
        if (*p != '\0') {
            *p = '\0';
            ++p;
        }
    }
    return count;
}

class SerialLister final : public IFileVisitor {
public:
    bool visit(const char* path, size_t size) noexcept override {
        Serial.printf("%s %u\n", path != nullptr ? path : "?", static_cast<unsigned>(size));
        return true;
    }
};

bool ends_with(const char* s, const char* suffix) noexcept {
    if (s == nullptr || suffix == nullptr) {
        return false;
    }
    const size_t slen = std::strlen(s);
    const size_t tlen = std::strlen(suffix);
    if (slen < tlen) {
        return false;
    }
    return std::strcmp(s + (slen - tlen), suffix) == 0;
}

class PurgeSyncedCollector final : public IFileVisitor {
public:
    static constexpr size_t kMaxPaths = 32u;
    static constexpr size_t kMaxPathLen = 64u;
    char paths[kMaxPaths][kMaxPathLen]{};
    size_t count = 0u;

    bool visit(const char* path, size_t size) noexcept override {
        (void)size;
        if (path != nullptr && ends_with(path, ".synced") && count < kMaxPaths) {
            copy_cstr(paths[count], kMaxPathLen, path);
            ++count;
        }
        return count < kMaxPaths;
    }
};

uint8_t fsm_peak_rank(FsmState st) noexcept {
    switch (st) {
        case FsmState::BOOT_RECOVERY:
            return 0u;
        case FsmState::ACQUIRE_FIX:
            return 1u;
        case FsmState::HOME_DWELL_WIFI_SCAN:
            return 2u;
        case FsmState::SYNCING_CLOUD:
            return 3u;
        case FsmState::IDLE_SYNCED:
            return 4u;
        case FsmState::RIDING_LOG:
            return 5u;
        case FsmState::FAULT:
            return 6u;
    }
    return 0u;
}

void sync_active_boot_slot(AmtisRuntime& rt, uint32_t up_sec,
                           uint32_t& last_accounted_uptime_sec) noexcept {
    DiagnosticsEngine::accumulate_uptime(rt.diag_state, rt.boot_history, up_sec,
                                         last_accounted_uptime_sec);
    BootSessionEntry* slot = DiagnosticsEngine::active_boot_slot(rt.boot_history);
    if (slot == nullptr) {
        return;
    }
    const uint32_t first_utc = rt.first_utc_s.load(std::memory_order_relaxed);
    if (first_utc > 0u && slot->first_utc_s == 0u) {
        slot->first_utc_s = first_utc;
    }
    const uint32_t rbytes = rt.ride_bytes.load(std::memory_order_relaxed);
    if (rbytes > slot->ride_bytes) {
        slot->ride_bytes = rbytes;
    }
    const FsmState cur_st = rt.fsm.state();
    slot->last_state = static_cast<uint8_t>(cur_st);
    if (fsm_peak_rank(cur_st) > fsm_peak_rank(static_cast<FsmState>(slot->peak_state))) {
        slot->peak_state = static_cast<uint8_t>(cur_st);
    }
    const uint8_t sats = rt.max_sats.load(std::memory_order_relaxed);
    if (sats > slot->max_sats) {
        slot->max_sats = sats;
    }
    const int8_t max_t = rt.max_temp_c.load(std::memory_order_relaxed);
    if (max_t != kTempUncalibrated &&
        (slot->max_temp_c == 0 || max_t > slot->max_temp_c)) {
        slot->max_temp_c = max_t;
    }
    const int8_t rssi = rt.last_wifi_rssi.load(std::memory_order_relaxed);
    if (rssi != 0) {
        slot->last_wifi_rssi = rssi;
    }
    if (rt.synced_ok.load(std::memory_order_relaxed)) {
        slot->flags = static_cast<uint8_t>(slot->flags | kBootFlagSyncedOk);
    }
}

bool persist_string(AmtisRuntime& rt, const char* key, const char* value) noexcept {
    const size_t len = std::strlen(value) + 1u;
    if (!rt.nvs.set_blob(key, reinterpret_cast<const uint8_t*>(value), len)) {
        return false;
    }
    return rt.nvs.commit();
}

void save_nvs(AmtisRuntime& rt, uint32_t up_sec,
              uint32_t& last_accounted_uptime_sec) noexcept {
    sync_active_boot_slot(rt, up_sec, last_accounted_uptime_sec);
    rt.diag_state.version = kNvsDiagVersion;
    rt.diag_state.boot_count = settings().boot_count;
    rt.diag_state.max_mcu_temp_c = rt.max_temp_c.load();
    rt.diag_state.uart_drops_total = rt.uart_rx_drops.load();
    rt.diag_state.storage_err_total = rt.recorder.write_errors();
    rt.diag_state.uploads_ok = rt.uploads_ok.load();
    rt.diag_state.uploads_err = rt.uploads_err.load();
    rt.diag_state.last_shutdown_unix_s = rt.clock.wall_unix_ms() / 1000ull;
    (void)DiagnosticsEngine::save_nvs(rt.nvs, rt.diag_state);
    (void)DiagnosticsEngine::save_boot_history(rt.nvs, rt.boot_history);
}

void record_breadcrumb(AmtisRuntime& rt) noexcept {
    RtcCrashBreadcrumb bc{};
    bc.version = 1u;
    bc.uptime_sec = static_cast<uint32_t>(millis() / 1000u);
    bc.free_sram_kb = clamp_u16(esp_get_free_heap_size() / 1024u);
    bc.fsm_state = static_cast<uint8_t>(rt.fsm.state());
    bc.reset_reason = settings().reset_reason;
    bc.max_temp_c = rt.max_temp_c.load();
    DiagnosticsEngine::seal_breadcrumb(bc);
    EspBreadcrumb::record(bc);
}

void sample_temperature(AmtisRuntime& rt, bool& sensor_ready) noexcept {
    if (!sensor_ready) {
        sensor_ready = rt.temp_sensor.begin();
    }
    if (!sensor_ready) {
        return;
    }
    int8_t temp = kTempUncalibrated;
    if (!rt.temp_sensor.read_celsius(temp)) {
        return;
    }
    rt.current_temp_c.store(temp);
    if (temp > rt.max_temp_c.load()) {
        rt.max_temp_c.store(temp);
    }
    if (rt.boot_temp_c.load() == kTempUncalibrated) {
        rt.boot_temp_c.store(temp);
    }
}

void send_diag(AmtisRuntime& rt) noexcept {
    const uint16_t free_kb = clamp_u16(esp_get_free_heap_size() / 1024u);
    const DiagRecordV2 rec = rt.diagnostics.build_diag_record(
        rt.clock.wall_unix_ms(), rt.current_temp_c.load(),
        static_cast<ResetReason>(settings().reset_reason), free_kb,
        rt.ring.high_water_mark(), rt.recorder.max_write_ms(),
        clamp_u16(rt.uart_rx_drops.load()), rt.recorder.write_errors(),
        static_cast<uint32_t>(millis() / 1000u));
    if (rt.diag_mailbox != nullptr) {
        (void)xQueueSend(rt.diag_mailbox, &rec, 0);
    }
}

void set_wifi(AmtisRuntime& rt, const char* ssid, const char* psk) noexcept {
    RuntimeSettings& s = settings();
    const FsmState st = rt.fsm.state();
    const bool safe = st != FsmState::HOME_DWELL_WIFI_SCAN && st != FsmState::SYNCING_CLOUD;
    if (safe) {
        copy_cstr(s.wifi_ssid, sizeof(s.wifi_ssid), ssid);
        copy_cstr(s.wifi_psk, sizeof(s.wifi_psk), psk);
        s.have_wifi = s.wifi_ssid[0] != '\0';
    } else {
        copy_cstr(s.pending_wifi_ssid, sizeof(s.pending_wifi_ssid), ssid);
        copy_cstr(s.pending_wifi_psk, sizeof(s.pending_wifi_psk), psk);
        rt.wifi_pending.store(true, std::memory_order_release);
    }
    const bool ok = persist_string(rt, "wifi_ssid", ssid) &&
                    persist_string(rt, "wifi_psk", psk);
    Serial.printf("SET_WIFI %s *** %s\n", ssid, ok ? "saved" : "nvs-error");
}

void set_server(AmtisRuntime& rt, const char* url) noexcept {
    RuntimeSettings& s = settings();
    const FsmState st = rt.fsm.state();
    const bool safe = st != FsmState::HOME_DWELL_WIFI_SCAN && st != FsmState::SYNCING_CLOUD;
    if (safe) {
        copy_cstr(s.server_url, sizeof(s.server_url), url);
    } else {
        copy_cstr(s.pending_server_url, sizeof(s.pending_server_url), url);
        rt.server_pending.store(true, std::memory_order_release);
    }
    const bool ok = persist_string(rt, "srv_url", url);
    Serial.printf("SET_SERVER %s %s\n", url, ok ? "saved" : "nvs-error");
}

void set_psk(AmtisRuntime& rt, const char* hex) noexcept {
    uint8_t key[32];
    if (!parse_hex32(hex, key)) {
        Serial.println("ERR SET_PSK needs 64 hex chars");
        return;
    }
    const bool ok = rt.nvs.set_blob("dev_psk", key, sizeof(key)) && rt.nvs.commit();
    std::memcpy(settings().device_key, key, sizeof(key));
    settings().have_device_key = true;
    Serial.printf("SET_PSK *** %s (reboot to apply)\n", ok ? "saved" : "nvs-error");
}

void set_home(AmtisRuntime& rt, int32_t lat_e7, int32_t lon_e7, uint32_t radius_m) noexcept {
    uint32_t lat_bits = 0u;
    uint32_t lon_bits = 0u;
    std::memcpy(&lat_bits, &lat_e7, sizeof(lat_bits));
    std::memcpy(&lon_bits, &lon_e7, sizeof(lon_bits));
    const bool ok = rt.nvs.set_u32("home_lat", lat_bits) &&
                    rt.nvs.set_u32("home_lon", lon_bits) &&
                    rt.nvs.set_u32("home_rad", radius_m) && rt.nvs.commit();
    settings().home_lat_e7 = lat_e7;
    settings().home_lon_e7 = lon_e7;
    settings().home_radius_m = radius_m;
    Serial.printf("SET_HOME %ld %ld %u %s (reboot to apply)\n",
                  static_cast<long>(lat_e7), static_cast<long>(lon_e7),
                  static_cast<unsigned>(radius_m), ok ? "saved" : "nvs-error");
}

void set_led(AmtisRuntime& rt, uint32_t gpio) noexcept {
    if (!safe_led_gpio(gpio)) {
        Serial.println("ERR LED gpio unsafe");
        return;
    }
    const bool ok = rt.nvs.set_u32("led_gpio", gpio) && rt.nvs.commit();
    settings().led_gpio = static_cast<uint8_t>(gpio);
    Serial.printf("LED %u %s (reboot to apply)\n", static_cast<unsigned>(gpio),
                  ok ? "saved" : "nvs-error");
}

void set_rate(AmtisRuntime& rt, uint32_t hz) noexcept {
    if (hz > 10u || gnss_rate_hz_to_meas_ms(static_cast<uint8_t>(hz)) == 0u) {
        Serial.println("ERR SET_RATE <1|2|5|10>");
        return;
    }
    const bool ok = rt.nvs.set_u32("gnss_rate", hz) && rt.nvs.commit();
    settings().gnss_rate_hz = static_cast<uint8_t>(hz);
    Serial.printf("SET_RATE %uHz %s (reboot to apply)\n",
                  static_cast<unsigned>(hz), ok ? "saved" : "nvs-error");
}

void test_led(AmtisRuntime& rt) noexcept {
    const IStatusLed::LedState old = fsm_to_led(rt.fsm.state());
    const IStatusLed::LedState seq[] = {
        IStatusLed::LedState::ACQUIRING, IStatusLed::LedState::LOGGING,
        IStatusLed::LedState::SYNCING,   IStatusLed::LedState::IDLE_SYNCED,
        IStatusLed::LedState::FAULT,     IStatusLed::LedState::OFF,
    };
    for (size_t i = 0u; i < sizeof(seq) / sizeof(seq[0]); ++i) {
        rt.led.set_state(seq[i]);
        rt.led.tick();
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    rt.led.set_state(old);
    rt.led.tick();
}

void print_status(AmtisRuntime& rt) noexcept {
    TelemetryRecordV2 rec{};
    uint32_t updated = 0u;
    const bool have = rt.fixes.read(rec, updated);
    const uint32_t heap = esp_get_free_heap_size() / 1024u;
    Serial.printf("STATE %s fix=%d lat=%ld lon=%ld sats=%u rate=%uHz temp=%dC ring=%u/%u heap=%uKB\n",
                  fsm_state_to_str(rt.fsm.state()), have ? 1 : 0,
                  have ? static_cast<long>(rec.lat_e7) : 0L,
                  have ? static_cast<long>(rec.lon_e7) : 0L,
                  have ? static_cast<unsigned>(rec.sats) : 0u,
                  static_cast<unsigned>(settings().gnss_rate_hz),
                  static_cast<int>(rt.current_temp_c.load()),
                  static_cast<unsigned>(rt.ring.size_approx()),
                  static_cast<unsigned>(SpscRingBuffer::kCapacity),
                  static_cast<unsigned>(heap));
}

void print_diag(AmtisRuntime& rt, uint32_t& last_accounted_uptime_sec) noexcept {
    const uint32_t up_sec = static_cast<uint32_t>(millis() / 1000u);
    sync_active_boot_slot(rt, up_sec, last_accounted_uptime_sec);
    uint64_t total_b = 0ull;
    uint64_t free_b = 0ull;
    if (rt.storage_mutex != nullptr &&
        xSemaphoreTake(rt.storage_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        total_b = rt.storage.total_bytes();
        free_b = rt.storage.free_bytes();
        (void)xSemaphoreGive(rt.storage_mutex);
    }
    const uint64_t used_b = (total_b >= free_b) ? (total_b - free_b) : 0ull;
    Serial.printf(
        "DIAG boot=%u up=%us tot_up=%us short=%u rst=%s http=%d rssi=%d fs=%u/%uKB "
        "rec=%u disc=%u up_ok=%u up_err=%u uart_drop=%u st_err=%u max_temp=%dC\n",
        static_cast<unsigned>(rt.diag_state.boot_count),
        static_cast<unsigned>(up_sec),
        static_cast<unsigned>(rt.diag_state.total_uptime_sec),
        static_cast<unsigned>(rt.diag_state.short_boot_count),
        DiagnosticsEngine::reset_reason_short(settings().reset_reason),
        static_cast<int>(rt.last_http_status.load(std::memory_order_relaxed)),
        static_cast<int>(rt.last_wifi_rssi.load(std::memory_order_relaxed)),
        static_cast<unsigned>(used_b / 1024ull),
        static_cast<unsigned>(total_b / 1024ull),
        static_cast<unsigned>(rt.diag_state.parts_recovered),
        static_cast<unsigned>(rt.diag_state.parts_discarded),
        static_cast<unsigned>(rt.uploads_ok.load()),
        static_cast<unsigned>(rt.uploads_err.load()),
        static_cast<unsigned>(rt.uart_rx_drops.load()),
        static_cast<unsigned>(rt.recorder.write_errors()),
        static_cast<int>(rt.max_temp_c.load()));
}

void print_bootlog(AmtisRuntime& rt, uint32_t& last_accounted_uptime_sec) noexcept {
    sync_active_boot_slot(rt, static_cast<uint32_t>(millis() / 1000u),
                          last_accounted_uptime_sec);
    const BootHistoryRing& hist = rt.boot_history;
    if (hist.count == 0u || hist.count > kBootHistoryDepth ||
        hist.write_idx >= kBootHistoryDepth) {
        Serial.println("BOOTLOG empty");
        return;
    }
    const size_t total = static_cast<size_t>(hist.count);
    const size_t oldest =
        (total < kBootHistoryDepth) ? 0u : static_cast<size_t>(hist.write_idx);
    Serial.printf("BOOTLOG count=%u tot_up=%us short=%u\n",
                  static_cast<unsigned>(total),
                  static_cast<unsigned>(rt.diag_state.total_uptime_sec),
                  static_cast<unsigned>(rt.diag_state.short_boot_count));
    for (size_t k = 0u; k < total; ++k) {
        const size_t idx = (oldest + k) % kBootHistoryDepth;
        const BootSessionEntry& e = hist.entries[idx];
        Serial.printf(
            "#%u rst=%s up=%us utc=%u peak=%s last=%s sats=%u bytes=%u maxT=%dC rssi=%d fl=0x%02x\n",
            static_cast<unsigned>(e.boot_id),
            DiagnosticsEngine::reset_reason_short(e.reset_reason),
            static_cast<unsigned>(e.uptime_sec),
            static_cast<unsigned>(e.first_utc_s),
            fsm_state_to_str(static_cast<FsmState>(e.peak_state)),
            fsm_state_to_str(static_cast<FsmState>(e.last_state)),
            static_cast<unsigned>(e.max_sats),
            static_cast<unsigned>(e.ride_bytes),
            static_cast<int>(e.max_temp_c),
            static_cast<int>(e.last_wifi_rssi),
            static_cast<unsigned>(e.flags));
    }
}

void purge_synced(AmtisRuntime& rt) noexcept {
    if (rt.storage_mutex == nullptr ||
        xSemaphoreTake(rt.storage_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        Serial.println("PURGE_SYNCED busy");
        return;
    }
    size_t removed = 0u;
    for (size_t pass = 0u; pass < 8u; ++pass) {
        PurgeSyncedCollector collector;
        (void)rt.storage.list_dir("/", collector);
        if (collector.count == 0u) {
            break;
        }
        bool any_removed = false;
        for (size_t i = 0u; i < collector.count; ++i) {
            if (rt.storage.remove(collector.paths[i])) {
                ++removed;
                any_removed = true;
            }
        }
        if (!any_removed) {
            break;
        }
    }
    const unsigned free_kb = static_cast<unsigned>(rt.storage.free_bytes() / 1024ull);
    (void)xSemaphoreGive(rt.storage_mutex);
    Serial.printf("PURGE_SYNCED removed=%u free=%uKB\n",
                  static_cast<unsigned>(removed), free_kb);
}

void list_dir(AmtisRuntime& rt) noexcept {
    if (rt.storage_mutex == nullptr ||
        xSemaphoreTake(rt.storage_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        Serial.println("LS busy");
        return;
    }
    SerialLister lister;
    (void)rt.storage.list_dir("/", lister);
    (void)xSemaphoreGive(rt.storage_mutex);
}

void process_line(AmtisRuntime& rt, char* line,
                  uint32_t& last_accounted_uptime_sec) noexcept {
    char* tok[kMaxTokens] = {};
    const size_t n = tokenize(line, tok, kMaxTokens);
    if (n == 0u) {
        return;
    }
    if (std::strcmp(tok[0], "STATUS") == 0) {
        print_status(rt);
    } else if (std::strcmp(tok[0], "DIAG") == 0) {
        print_diag(rt, last_accounted_uptime_sec);
    } else if (std::strcmp(tok[0], "BOOTLOG") == 0) {
        print_bootlog(rt, last_accounted_uptime_sec);
    } else if (std::strcmp(tok[0], "PURGE_SYNCED") == 0) {
        purge_synced(rt);
    } else if (std::strcmp(tok[0], "LS") == 0) {
        list_dir(rt);
    } else if (std::strcmp(tok[0], "LED") == 0 && n >= 2u) {
        uint32_t gpio = 0u;
        if (parse_u32(tok[1], gpio)) {
            set_led(rt, gpio);
        } else {
            Serial.println("ERR LED gpio");
        }
    } else if (std::strcmp(tok[0], "TEST_LED") == 0) {
        test_led(rt);
    } else if (std::strcmp(tok[0], "SET_WIFI") == 0 && n >= 3u) {
        if (std::strlen(tok[1]) < 33u && std::strlen(tok[2]) < 65u) {
            set_wifi(rt, tok[1], tok[2]);
        } else {
            Serial.println("ERR SET_WIFI length");
        }
    } else if (std::strcmp(tok[0], "SET_SERVER") == 0 && n >= 2u) {
        if (std::strncmp(tok[1], "https://", 8u) == 0 && std::strlen(tok[1]) < 128u) {
            set_server(rt, tok[1]);
        } else {
            Serial.println("ERR SET_SERVER needs https URL");
        }
    } else if (std::strcmp(tok[0], "SET_PSK") == 0 && n >= 2u) {
        set_psk(rt, tok[1]);
    } else if (std::strcmp(tok[0], "SET_HOME") == 0 && n >= 3u) {
        int32_t lat = 0;
        int32_t lon = 0;
        uint32_t radius = settings().home_radius_m;
        if (!parse_i32_e7(tok[1], lat) || !parse_i32_e7(tok[2], lon)) {
            Serial.println("ERR SET_HOME lat/lon");
            return;
        }
        if (n >= 4u && !parse_u32(tok[3], radius)) {
            Serial.println("ERR SET_HOME radius");
            return;
        }
        set_home(rt, lat, lon, radius);
    } else if (std::strcmp(tok[0], "SET_RATE") == 0 && n >= 2u) {
        uint32_t hz = 0u;
        if (parse_u32(tok[1], hz)) {
            set_rate(rt, hz);
        } else {
            Serial.println("ERR SET_RATE <1|2|5|10>");
        }
    } else if (std::strcmp(tok[0], "FORCE_SYNC") == 0) {
        rt.fsm.request_force_sync();
        Serial.println("FORCE_SYNC requested");
    } else {
        Serial.println("CMDS: STATUS DIAG BOOTLOG PURGE_SYNCED LS LED TEST_LED SET_WIFI SET_SERVER SET_PSK SET_HOME SET_RATE FORCE_SYNC");
    }
}

void poll_cli(AmtisRuntime& rt, uint32_t& last_accounted_uptime_sec) noexcept {
    while (Serial.available() > 0) {
        const int c = Serial.read();
        if (c < 0) {
            break;
        }
        if (c == '\r' || c == '\n') {
            if (g_line_overflow) {
                Serial.println("ERR line too long");
            } else if (g_line_len > 0u) {
                g_line[g_line_len] = '\0';
                process_line(rt, g_line, last_accounted_uptime_sec);
            }
            g_line_len = 0u;
            g_line_overflow = false;
            continue;
        }
        if (c == 8 || c == 127) {
            if (g_line_len > 0u) {
                --g_line_len;
            }
            continue;
        }
        if (g_line_len + 1u < sizeof(g_line)) {
            g_line[g_line_len++] = static_cast<char>(c);
        } else {
            g_line_overflow = true;
        }
    }
}

} // namespace

void task_diag_led_entry(void* arg) noexcept {
    (void)arg;
    AmtisRuntime& rt = runtime();
    (void)rt.led.begin();
    bool sensor_ready = rt.temp_sensor.begin();

    uint32_t last_temp_ms = 0u;
    uint32_t last_crumb_ms = 0u;
    uint32_t last_nvs_ms = 0u;
    uint32_t last_accounted_uptime_sec = 0u;
    bool first = true;
    bool prev_synced_ok = false;
    FsmState last_state = FsmState::FAULT;

    for (;;) {
        const uint32_t now = static_cast<uint32_t>(millis());
        const uint32_t up_sec = now / 1000u;

        if (first || (now - last_temp_ms) >= kTempIntervalMs) {
            sample_temperature(rt, sensor_ready);
            send_diag(rt);
            last_temp_ms = now;
        }
        if (first || (now - last_crumb_ms) >= kBreadcrumbIntervalMs) {
            record_breadcrumb(rt);
            last_crumb_ms = now;
        }

        const FsmState st = rt.fsm.state();
        bool milestone = false;
        if (st != last_state) {
            rt.led.set_state(fsm_to_led(st));
            if (!first && (st == FsmState::RIDING_LOG || st == FsmState::IDLE_SYNCED ||
                           st == FsmState::FAULT)) {
                milestone = true;
            }
            last_state = st;
        }
        const bool cur_synced_ok = rt.synced_ok.load(std::memory_order_relaxed);
        if (cur_synced_ok && !prev_synced_ok) {
            prev_synced_ok = true;
            milestone = true;
        }
        if (first || milestone || (now - last_nvs_ms) >= kNvsIntervalMs) {
            save_nvs(rt, up_sec, last_accounted_uptime_sec);
            last_nvs_ms = now;
        }

        rt.led.tick();
        poll_cli(rt, last_accounted_uptime_sec);
        first = false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

} // namespace amtis

#endif // ESP_PLATFORM