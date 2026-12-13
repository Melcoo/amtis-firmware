#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "core/amtis_fsm.h"
#include "core/diagnostics.h"
#include "core/ride_recorder.h"
#include "core/spsc_ring_buffer.h"
#include "hal/esp_clock.h"
#include "hal/esp_http.h"
#include "hal/esp_led.h"
#include "hal/esp_nvs.h"
#include "hal/esp_storage.h"
#include "hal/esp_temp_adc.h"
#include "hal/esp_uart_gnss.h"
#include "hal/hal_interfaces.h"
#include "telemetry_types.h"

namespace amtis {

constexpr size_t kTaskGnssStackBytes = 4096u;
constexpr size_t kTaskStorageStackBytes = 6144u;
constexpr size_t kTaskStateStackBytes = 8192u;
constexpr size_t kTaskDiagStackBytes = 4096u;
constexpr UBaseType_t kTaskGnssPriority = 5u;
constexpr UBaseType_t kTaskStoragePriority = 4u;
constexpr UBaseType_t kTaskStatePriority = 3u;
constexpr UBaseType_t kTaskDiagPriority = 2u;
constexpr BaseType_t kTaskGnssCore = 1;
constexpr BaseType_t kTaskStorageCore = 1;
constexpr BaseType_t kTaskStateCore = 0;
constexpr BaseType_t kTaskDiagCore = 0;
constexpr uint32_t kTaskWatchdogTimeoutMs = 15000u;

struct RuntimeSettings {
    char wifi_ssid[33];
    char wifi_psk[65];
    char server_url[128];
    uint8_t device_key[32];
    uint8_t mac[6];
    int32_t home_lat_e7;
    int32_t home_lon_e7;
    uint32_t home_radius_m;
    uint8_t led_gpio;
    uint8_t gnss_rate_hz;
    bool have_wifi;
    bool have_device_key;
    uint8_t reset_reason;
    uint32_t boot_count;
    uint32_t fw_git_hash;
    uint16_t free_sram_kb;
    char pending_wifi_ssid[33];
    char pending_wifi_psk[65];
    char pending_server_url[128];
};

struct LatestFixSnapshot {
    std::atomic<uint32_t> seq{0};
    std::atomic<uint32_t> updated_ms{0};
    std::atomic<bool> has_value{false};
    TelemetryRecordV2 rec{};
    mutable portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

    void publish(const TelemetryRecordV2& r, uint32_t now_ms) noexcept;
    bool read(TelemetryRecordV2& out, uint32_t& updated_ms_out) const noexcept;
};

enum class StorageCmdType : uint8_t {
    START_RIDE = 1,
    CLOSE_AND_YIELD = 2,
    RESUME_LOGGING = 3,
    REMOUNT_STORAGE = 4,
};

struct StorageCmd {
    uint8_t type;
    uint8_t reserved[3];
    uint32_t id;
    uint64_t arg;
};

static_assert(sizeof(StorageCmd) == 16u, "StorageCmd must be 16 bytes");

struct AmtisRuntime {
    EspClock clock;
    EspNvs nvs;
    EspStorage storage;
    EspUartGnss uart;
    EspTempAdc temp_sensor;
    EspLed led;
    EspHttpClient net;
    EspCryptoProvider crypto;
    DiagnosticsEngine diagnostics;
    NvsDiagState diag_state{};
    BootHistoryRing boot_history{};
    SpscRingBuffer ring;
    RideRecorder recorder;
    FsmConfig cfg;
    AmtisFsm fsm;
    LatestFixSnapshot fixes;

    alignas(8) uint8_t diag_queue_storage[4u * sizeof(DiagRecordV2)]{};
    StaticQueue_t diag_queue_struct{};
    QueueHandle_t diag_mailbox = nullptr;

    alignas(8) uint8_t cmd_queue_storage[4u * sizeof(StorageCmd)]{};
    StaticQueue_t cmd_queue_struct{};
    QueueHandle_t storage_cmd_queue = nullptr;

    StaticSemaphore_t ack_sem_buf{};
    SemaphoreHandle_t storage_ack_sem = nullptr;

    StaticSemaphore_t mutex_buf{};
    SemaphoreHandle_t storage_mutex = nullptr;

    std::atomic<int32_t> ack_status{0};
    std::atomic<uint32_t> ack_id{0};
    std::atomic<uint32_t> cmd_seq{0};
    std::atomic<bool> storage_ready{false};
    std::atomic<bool> storage_paused{false};
    std::atomic<int8_t> current_temp_c{kTempUncalibrated};
    std::atomic<int8_t> max_temp_c{kTempUncalibrated};
    std::atomic<int8_t> boot_temp_c{kTempUncalibrated};
    std::atomic<uint32_t> uart_rx_drops{0};
    std::atomic<uint32_t> uploads_ok{0};
    std::atomic<uint32_t> uploads_err{0};
    std::atomic<uint32_t> boot_ms{0};
    std::atomic<uint32_t> fw_git_hash{0};
    std::atomic<uint32_t> first_utc_s{0};
    std::atomic<uint32_t> ride_bytes{0};
    std::atomic<uint8_t> max_sats{0};
    std::atomic<int8_t> last_wifi_rssi{0};
    std::atomic<int32_t> last_http_status{0};
    std::atomic<bool> synced_ok{false};
    std::atomic<bool> wifi_pending{false};
    std::atomic<bool> server_pending{false};
    bool rtos_ok = false;

    explicit AmtisRuntime(const FsmConfig& cfg_in) noexcept;
    void init_rtos() noexcept;
};

RuntimeSettings& settings() noexcept;
void settings_apply_defaults() noexcept;
bool settings_load(INvsStore& nvs) noexcept;
FsmConfig build_fsm_config(const RuntimeSettings& s) noexcept;
void runtime_init(const FsmConfig& cfg) noexcept;
AmtisRuntime& runtime() noexcept;

bool storage_send_cmd(StorageCmdType type, uint64_t arg, uint32_t wait_ms,
                      bool* out_ok) noexcept;
bool storage_send_cmd_async(StorageCmdType type, uint64_t arg) noexcept;
void storage_ack(uint32_t id, bool ok) noexcept;

void task_state_configure_fsm(FsmConfig& cfg) noexcept;

void task_gnss_rx_entry(void* arg) noexcept;
void task_storage_entry(void* arg) noexcept;
void task_state_entry(void* arg) noexcept;
void task_diag_led_entry(void* arg) noexcept;

}