#pragma once

#include <cstddef>
#include <cstdint>

#include "core/diagnostics.h"
#include "core/ride_recorder.h"
#include "core/sync_protocol.h"
#include "hal/hal_interfaces.h"
#include "telemetry_types.h"

namespace amtis {

enum class FsmState : uint8_t {
    BOOT_RECOVERY = 0,
    ACQUIRE_FIX,
    RIDING_LOG,
    HOME_DWELL_WIFI_SCAN,
    SYNCING_CLOUD,
    IDLE_SYNCED,
    FAULT,
};

const char* fsm_state_to_str(FsmState s) noexcept;

IStatusLed::LedState fsm_to_led(FsmState s) noexcept;

double haversine_distance_m(int32_t lat1_e7, int32_t lon1_e7, int32_t lat2_e7,
                            int32_t lon2_e7) noexcept;

using StartRideFn = bool (*)(void* ctx, const TelemetryRecordV2& rec) noexcept;
using CloseAndYieldFn = bool (*)(void* ctx) noexcept;
using ResumeLoggingFn = void (*)(void* ctx) noexcept;
using FaultRecoveryFn = bool (*)(void* ctx) noexcept;
using SntpSyncFn = void (*)(void* ctx) noexcept;
using FillLiveMetricsFn = void (*)(void* ctx, HealthSnapshot& snap) noexcept;

struct FsmConfig {
    int32_t home_lat_e7 = 0;
    int32_t home_lon_e7 = 0;
    uint32_t geofence_m = 150u;
    uint32_t dwell_speed_cms = 42u;
    uint32_t dwell_ms = 15000u;
    uint32_t garage_nofix_ms = 30000u;
    uint32_t abort_speed_cms = 140u;
    const char* wifi_ssid = nullptr;
    const char* wifi_psk = nullptr;
    uint32_t wifi_timeout_ms = 15000u;
    const char* ride_dir = "/";
    uint8_t device_mac[6] = {0u, 0u, 0u, 0u, 0u, 0u};
    uint32_t boot_count = 0u;
    uint32_t fw_git_hash = 0u;
    int8_t boot_temp_c = 0;
    uint8_t reset_reason = 1u;
    uint16_t free_sram_kb = 0u;
    UploadConfig upload{};
    int32_t lat_e7 = 0;
    int32_t lon_e7 = 0;

    uint32_t fault_retry_ms = 60000u;
    uint32_t sync_backoff_init_ms = 30000u;
    uint32_t sync_backoff_max_ms = 300000u;
    bool enable_sync_backoff = false;
    bool external_recorder_pipeline = false;

    void* cb_ctx = nullptr;
    StartRideFn on_start_ride = nullptr;
    CloseAndYieldFn on_close_and_yield = nullptr;
    ResumeLoggingFn on_resume_logging = nullptr;
    FaultRecoveryFn on_fault_recovery = nullptr;
    SntpSyncFn on_sntp_sync = nullptr;
    FillLiveMetricsFn fill_live_metrics = nullptr;
};

class AmtisFsm {
public:
    AmtisFsm(IBlockStorage& fs, IClock& clk, INetworkClient& net, ICryptoProvider& crypto,
             IStatusLed& led, RideRecorder& recorder, DiagnosticsEngine& diag,
             const FsmConfig& cfg) noexcept;

    AmtisFsm(const AmtisFsm&) = delete;
    AmtisFsm& operator=(const AmtisFsm&) = delete;

    void begin() noexcept;
    void on_telemetry(const TelemetryRecordV2& rec) noexcept;
    void tick() noexcept;

    FsmState state() const noexcept { return state_; }
    uint32_t sync_backoff_ms() const noexcept { return sync_backoff_ms_; }
    int32_t last_http_status() const noexcept { return last_http_status_; }
    int8_t last_wifi_rssi() const noexcept { return last_wifi_rssi_; }
    bool boot_health_attempted() const noexcept { return boot_health_attempted_; }
    void request_force_sync() noexcept;

private:
    void enter(FsmState next) noexcept;
    static bool is_fix_valid(const TelemetryRecordV2& rec) noexcept;
    bool start_ride(const TelemetryRecordV2& rec) noexcept;
    void update_dwell(const TelemetryRecordV2& rec) noexcept;
    void enter_scan() noexcept;
    void attempt_connect_and_sync() noexcept;
    bool run_sync() noexcept;
    void handle_abort(const TelemetryRecordV2& rec) noexcept;
    bool has_unsynced_bin() noexcept;
    bool post_health() noexcept;
    bool sync_attempt_due(uint32_t now) const noexcept;
    void reset_sync_backoff(uint32_t now) noexcept;
    void schedule_sync_retry(uint32_t now) noexcept;

    IBlockStorage& fs_;
    IClock& clk_;
    INetworkClient& net_;
    ICryptoProvider& crypto_;
    IStatusLed& led_;
    RideRecorder& recorder_;
    DiagnosticsEngine& diag_;
    FsmConfig cfg_;

    FsmState state_;
    uint32_t boot_ms_;
    uint32_t dwell_start_ms_;
    uint32_t next_sync_attempt_ms_;
    uint32_t sync_backoff_ms_;
    uint32_t fault_retry_at_ms_;
    bool dwell_active_;
    bool have_fix_;
    bool wifi_connected_;
    bool force_sync_requested_;
    bool external_storage_yielded_;
    bool boot_health_attempted_;
    bool boot_health_only_;
    int8_t last_wifi_rssi_;
    int32_t last_http_status_;
};

}