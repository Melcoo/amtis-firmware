#include "task_context.h"

#if defined(ESP_PLATFORM)

#include <cstdint>
#include <cstring>

#include <Arduino.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

namespace amtis {
namespace {

constexpr uint64_t kMinValidUnixS = 1700000000ull;
constexpr uint32_t kStorageReadyWaitMs = 10000u;
constexpr uint32_t kSntpWaitMs = 10000u;

static uint32_t s_last_fix_ms = 0u;
static bool s_sntp_started = false;
static uint32_t s_sntp_start_ms = 0u;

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

void ensure_time_synced(AmtisRuntime& rt) noexcept {
    if (rt.clock.wall_unix_ms() / 1000ull >= kMinValidUnixS) {
        return;
    }
    if (!rt.net.is_connected()) {
        return;
    }
    const uint32_t now = static_cast<uint32_t>(millis());
    if (!s_sntp_started || (now - s_sntp_start_ms) > 300000u) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
        s_sntp_started = true;
        s_sntp_start_ms = now;
    }
    const uint32_t start = now;
    while ((static_cast<uint32_t>(millis()) - start) < kSntpWaitMs) {
        (void)esp_task_wdt_reset();
        if (rt.clock.wall_unix_ms() / 1000ull >= kMinValidUnixS) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void apply_pending(AmtisRuntime& rt) noexcept {
    RuntimeSettings& s = settings();
    const FsmState st = rt.fsm.state();
    if (st == FsmState::HOME_DWELL_WIFI_SCAN || st == FsmState::SYNCING_CLOUD) {
        return;
    }
    if (rt.wifi_pending.load(std::memory_order_acquire)) {
        copy_cstr(s.wifi_ssid, sizeof(s.wifi_ssid), s.pending_wifi_ssid);
        copy_cstr(s.wifi_psk, sizeof(s.wifi_psk), s.pending_wifi_psk);
        s.have_wifi = s.wifi_ssid[0] != '\0';
        rt.wifi_pending.store(false, std::memory_order_release);
    }
    if (rt.server_pending.load(std::memory_order_acquire)) {
        copy_cstr(s.server_url, sizeof(s.server_url), s.pending_server_url);
        rt.server_pending.store(false, std::memory_order_release);
    }
}

bool on_start_ride(void* ctx, const TelemetryRecordV2& rec) noexcept {
    (void)ctx;
    bool ok = false;
    (void)storage_send_cmd(StorageCmdType::START_RIDE, rec.unix_ms, 2000u, &ok);
    return ok;
}

bool on_close_and_yield(void* ctx) noexcept {
    (void)ctx;
    AmtisRuntime& rt = runtime();
    ensure_time_synced(rt);
    const uint64_t max_temp = static_cast<uint64_t>(rt.max_temp_c.load()) & 0xFFu;
    bool ok = false;
    (void)storage_send_cmd(StorageCmdType::CLOSE_AND_YIELD, max_temp, 5000u, &ok);
    return ok;
}

void on_resume_logging(void* ctx) noexcept {
    (void)ctx;
    (void)storage_send_cmd_async(StorageCmdType::RESUME_LOGGING, 0u);
}

bool on_fault_recovery(void* ctx) noexcept {
    (void)ctx;
    bool ok = false;
    (void)storage_send_cmd(StorageCmdType::REMOUNT_STORAGE, 0u, 5000u, &ok);
    return ok;
}

void on_sntp_sync(void* ctx) noexcept {
    (void)ctx;
    AmtisRuntime& rt = runtime();
    ensure_time_synced(rt);
}

void fill_live_metrics(void* ctx, HealthSnapshot& snap) noexcept {
    (void)ctx;
    AmtisRuntime& rt = runtime();
    const uint32_t heap = esp_get_free_heap_size();
    snap.free_sram_kb = clamp_u16(heap / 1024u);
    snap.ring_high_water = rt.ring.high_water_mark();
    snap.uart_rx_drops = clamp_u16(rt.uart_rx_drops.load());
    snap.storage_max_write_ms = rt.recorder.max_write_ms();
    snap.storage_write_errors = rt.recorder.write_errors();
    snap.mcu_temp_c = rt.current_temp_c.load();
    snap.housing_temp_c = rt.diagnostics.estimate_housing_temp_c(snap.mcu_temp_c);
}

} // namespace

void task_state_configure_fsm(FsmConfig& cfg) noexcept {
    cfg.cb_ctx = nullptr;
    cfg.on_start_ride = on_start_ride;
    cfg.on_close_and_yield = on_close_and_yield;
    cfg.on_resume_logging = on_resume_logging;
    cfg.on_fault_recovery = on_fault_recovery;
    cfg.on_sntp_sync = on_sntp_sync;
    cfg.fill_live_metrics = fill_live_metrics;
}

void task_state_entry(void* arg) noexcept {
    (void)arg;
    AmtisRuntime& rt = runtime();
    (void)esp_task_wdt_add(nullptr);

    const TickType_t wait_start = xTaskGetTickCount();
    while (!rt.storage_ready.load() &&
           static_cast<int32_t>(xTaskGetTickCount() - wait_start) <
               static_cast<int32_t>(pdMS_TO_TICKS(kStorageReadyWaitMs))) {
        (void)esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    rt.fsm.begin();

    for (;;) {
        (void)esp_task_wdt_reset();
        apply_pending(rt);

        TelemetryRecordV2 rec{};
        uint32_t updated_ms = 0u;
        if (rt.fixes.read(rec, updated_ms) && updated_ms != s_last_fix_ms) {
            s_last_fix_ms = updated_ms;
            rt.fsm.on_telemetry(rec);
        }
        rt.fsm.tick();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

} // namespace amtis

#endif // ESP_PLATFORM
