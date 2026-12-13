#include <Arduino.h>

#if defined(ESP_PLATFORM)

#include <cstdint>
#include <cstring>

#include <esp_idf_version.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include "core/diagnostics.h"
#include "hal/esp_breadcrumb.h"
#include "tasks/task_context.h"

namespace {

StaticTask_t g_tcb_gnss{};
StaticTask_t g_tcb_storage{};
StaticTask_t g_tcb_state{};
StaticTask_t g_tcb_diag{};

StackType_t g_stack_gnss[amtis::kTaskGnssStackBytes]{};
StackType_t g_stack_storage[amtis::kTaskStorageStackBytes]{};
StackType_t g_stack_state[amtis::kTaskStateStackBytes]{};
StackType_t g_stack_diag[amtis::kTaskDiagStackBytes]{};

uint16_t clamp_u16(uint32_t v) noexcept {
    return v > 0xFFFFu ? static_cast<uint16_t>(0xFFFFu) : static_cast<uint16_t>(v);
}

void configure_task_watchdog() noexcept {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    esp_task_wdt_config_t cfg{};
    cfg.timeout_ms = amtis::kTaskWatchdogTimeoutMs;
    cfg.idle_core_mask = 0u;
    cfg.trigger_panic = true;
    esp_err_t err = esp_task_wdt_reconfigure(&cfg);
    if (err == ESP_ERR_INVALID_STATE) {
        err = esp_task_wdt_init(&cfg);
    }
    (void)err;
#else
    (void)esp_task_wdt_init(15u, true);
#endif
}

bool create_static_task(TaskFunction_t fn, const char* name, uint32_t stack_bytes,
                        UBaseType_t priority, StackType_t* stack, StaticTask_t* tcb,
                        BaseType_t core) noexcept {
    TaskHandle_t handle = xTaskCreateStaticPinnedToCore(fn, name, stack_bytes, nullptr,
                                                       priority, stack, tcb, core);
    return handle != nullptr;
}

} // namespace

void setup() {
    Serial.begin(115200);
    delay(200);

    amtis::EspNvs boot_nvs;
    const bool nvs_ok = boot_nvs.begin();

    amtis::NvsDiagState diag{};
    const bool have_diag =
        nvs_ok && amtis::DiagnosticsEngine::load_nvs(boot_nvs, diag);
    if (!have_diag) {
        std::memset(&diag, 0, sizeof(diag));
        diag.version = amtis::kNvsDiagVersion;
    }

    amtis::RtcCrashBreadcrumb previous{};
    (void)amtis::EspBreadcrumb::load(previous);
    const amtis::ResetReason reset = amtis::EspBreadcrumb::reset_reason();

    const size_t reset_index = static_cast<size_t>(reset);
    if (reset_index < (sizeof(diag.reset_hist) / sizeof(diag.reset_hist[0]))) {
        ++diag.reset_hist[reset_index];
    }
    if (diag.boot_count == 0xFFFFFFFFu) {
        diag.boot_count = 0u;
    }
    ++diag.boot_count;

    amtis::settings_apply_defaults();
    if (nvs_ok) {
        (void)amtis::settings_load(boot_nvs);
    }

    uint8_t mac[6] = {0x90u, 0xDAu, 0x00u, 0x00u, 0x00u, 0x01u};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        mac[0] = 0x90u;
        mac[1] = 0xDAu;
        mac[2] = 0x00u;
        mac[3] = 0x00u;
        mac[4] = 0x00u;
        mac[5] = 0x01u;
    }

    amtis::RuntimeSettings& settings = amtis::settings();
    std::memcpy(settings.mac, mac, sizeof(settings.mac));
    settings.boot_count = diag.boot_count;
    settings.fw_git_hash = 0u;
    settings.reset_reason = static_cast<uint8_t>(reset);
    settings.free_sram_kb = clamp_u16(esp_get_free_heap_size() / 1024u);

    amtis::FsmConfig cfg = amtis::build_fsm_config(settings);
    amtis::task_state_configure_fsm(cfg);
    amtis::runtime_init(cfg);

    amtis::AmtisRuntime& rt = amtis::runtime();
    rt.diag_state = diag;
    (void)rt.nvs.begin();
    if (!amtis::DiagnosticsEngine::load_boot_history(rt.nvs, rt.boot_history)) {
        std::memset(&rt.boot_history, 0, sizeof(rt.boot_history));
    }
    amtis::DiagnosticsEngine::start_boot_session(rt.diag_state, rt.boot_history,
                                                 diag.boot_count, settings.reset_reason,
                                                 static_cast<int8_t>(0));
    rt.fw_git_hash.store(settings.fw_git_hash);
    rt.boot_ms.store(static_cast<uint32_t>(millis()));
    rt.diagnostics.init_boot_thermal(reset, 0u, diag.last_shutdown_unix_s, 3);

    configure_task_watchdog();

    const bool ok_gnss = create_static_task(
        amtis::task_gnss_rx_entry, "Task_GNSS_Rx", amtis::kTaskGnssStackBytes,
        amtis::kTaskGnssPriority, g_stack_gnss, &g_tcb_gnss, amtis::kTaskGnssCore);
    const bool ok_storage = create_static_task(
        amtis::task_storage_entry, "Task_Storage", amtis::kTaskStorageStackBytes,
        amtis::kTaskStoragePriority, g_stack_storage, &g_tcb_storage,
        amtis::kTaskStorageCore);
    const bool ok_state = create_static_task(
        amtis::task_state_entry, "Task_State_Mgr", amtis::kTaskStateStackBytes,
        amtis::kTaskStatePriority, g_stack_state, &g_tcb_state, amtis::kTaskStateCore);
    const bool ok_diag = create_static_task(
        amtis::task_diag_led_entry, "Task_Diag_LED", amtis::kTaskDiagStackBytes,
        amtis::kTaskDiagPriority, g_stack_diag, &g_tcb_diag, amtis::kTaskDiagCore);

    Serial.printf("AMTIS boot=%u reset=%u heap=%uKB tasks=%d%d%d%d\n",
                  static_cast<unsigned>(diag.boot_count),
                  static_cast<unsigned>(settings.reset_reason),
                  static_cast<unsigned>(esp_get_free_heap_size() / 1024u), ok_gnss ? 1 : 0,
                  ok_storage ? 1 : 0, ok_state ? 1 : 0, ok_diag ? 1 : 0);
}

void loop() {
    vTaskDelay(portMAX_DELAY);
}

#endif // ESP_PLATFORM