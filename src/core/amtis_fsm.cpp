#include "core/amtis_fsm.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace amtis {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadiusM = 6371000.0;
constexpr size_t kMaxBinEntries = 16;
constexpr size_t kNameCap = 65;

const char* base_name(const char* path) noexcept {
    const char* base = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

bool ends_with(const char* s, const char* suffix) noexcept {
    const size_t sl = std::strlen(s);
    const size_t xl = std::strlen(suffix);
    if (xl > sl) {
        return false;
    }
    return std::memcmp(s + (sl - xl), suffix, xl) == 0;
}

void join_path(const char* dir, const char* name, char* out, size_t cap) noexcept {
    const size_t dl = (dir != nullptr) ? std::strlen(dir) : 0u;
    const bool need_sep = dl > 0u && dir[dl - 1u] != '/' && dir[dl - 1u] != '\\';
    (void)std::snprintf(out, cap, "%s%s%s", (dir != nullptr) ? dir : "",
                        need_sep ? "/" : "", name);
}

struct BinEntry {
    char name[kNameCap];
};

class BinLister final : public IFileVisitor {
public:
    BinLister(BinEntry* entries, size_t cap) noexcept
        : entries_(entries), cap_(cap), count_(0) {}

    bool visit(const char* path, size_t size) noexcept override {
        (void)size;
        const char* base = base_name(path);
        if (!ends_with(base, ".bin")) {
            return true;
        }
        if (count_ < cap_) {
            const size_t len = std::strlen(base);
            if (len < kNameCap) {
                std::memcpy(entries_[count_].name, base, len + 1u);
                ++count_;
            }
        }
        return true;
    }

    size_t count() const noexcept { return count_; }

private:
    BinEntry* entries_;
    size_t cap_;
    size_t count_;
};

} // namespace

const char* fsm_state_to_str(FsmState s) noexcept {
    switch (s) {
        case FsmState::BOOT_RECOVERY:
            return "BOOT_RECOVERY";
        case FsmState::ACQUIRE_FIX:
            return "ACQUIRE_FIX";
        case FsmState::RIDING_LOG:
            return "RIDING_LOG";
        case FsmState::HOME_DWELL_WIFI_SCAN:
            return "HOME_DWELL_WIFI_SCAN";
        case FsmState::SYNCING_CLOUD:
            return "HOME_SYNC";
        case FsmState::IDLE_SYNCED:
            return "IDLE_SYNCED";
        case FsmState::FAULT:
            return "FAULT";
    }
    return "FAULT";
}

IStatusLed::LedState fsm_to_led(FsmState s) noexcept {
    switch (s) {
        case FsmState::BOOT_RECOVERY:
        case FsmState::ACQUIRE_FIX:
            return IStatusLed::LedState::ACQUIRING;
        case FsmState::RIDING_LOG:
            return IStatusLed::LedState::LOGGING;
        case FsmState::HOME_DWELL_WIFI_SCAN:
        case FsmState::SYNCING_CLOUD:
            return IStatusLed::LedState::SYNCING;
        case FsmState::IDLE_SYNCED:
            return IStatusLed::LedState::IDLE_SYNCED;
        case FsmState::FAULT:
            return IStatusLed::LedState::FAULT;
    }
    return IStatusLed::LedState::FAULT;
}

double haversine_distance_m(int32_t lat1_e7, int32_t lon1_e7, int32_t lat2_e7,
                            int32_t lon2_e7) noexcept {
    const double lat1 = static_cast<double>(lat1_e7) / 1e7;
    const double lon1 = static_cast<double>(lon1_e7) / 1e7;
    const double lat2 = static_cast<double>(lat2_e7) / 1e7;
    const double lon2 = static_cast<double>(lon2_e7) / 1e7;
    const double dlat = (lat2 - lat1) * kPi / 180.0;
    const double dlon = (lon2 - lon1) * kPi / 180.0;
    const double a = std::sin(dlat / 2.0) * std::sin(dlat / 2.0) +
                     std::cos(lat1 * kPi / 180.0) * std::cos(lat2 * kPi / 180.0) *
                         std::sin(dlon / 2.0) * std::sin(dlon / 2.0);
    const double c = 2.0 * std::atan2(std::sqrt(a), std::sqrt(1.0 - a));
    return kEarthRadiusM * c;
}

AmtisFsm::AmtisFsm(IBlockStorage& fs, IClock& clk, INetworkClient& net,
                   ICryptoProvider& crypto, IStatusLed& led, RideRecorder& recorder,
                   DiagnosticsEngine& diag, const FsmConfig& cfg) noexcept
    : fs_(fs),
      clk_(clk),
      net_(net),
      crypto_(crypto),
      led_(led),
      recorder_(recorder),
      diag_(diag),
      cfg_(cfg),
      state_(FsmState::BOOT_RECOVERY),
      boot_ms_(0u),
      dwell_start_ms_(0u),
      next_sync_attempt_ms_(0u),
      sync_backoff_ms_(cfg_.sync_backoff_init_ms),
      fault_retry_at_ms_(0u),
      dwell_active_(false),
      have_fix_(false),
      wifi_connected_(false),
      force_sync_requested_(false),
      external_storage_yielded_(false),
      boot_health_attempted_(false),
      boot_health_only_(false),
      last_wifi_rssi_(0),
      last_http_status_(0) {
    if (sync_backoff_ms_ > cfg_.sync_backoff_max_ms) {
        sync_backoff_ms_ = cfg_.sync_backoff_max_ms;
    }
    if (cfg_.home_lat_e7 == 0 && cfg_.lat_e7 != 0) {
        cfg_.home_lat_e7 = cfg_.lat_e7;
    }
    if (cfg_.home_lon_e7 == 0 && cfg_.lon_e7 != 0) {
        cfg_.home_lon_e7 = cfg_.lon_e7;
    }
    bool upload_mac_zero = true;
    for (size_t i = 0; i < 6u; ++i) {
        if (cfg_.upload.device_mac[i] != 0u) {
            upload_mac_zero = false;
        }
    }
    if (upload_mac_zero) {
        std::memcpy(cfg_.upload.device_mac, cfg_.device_mac, 6u);
    }
    if (cfg_.upload.device_id[0] == '\0') {
        (void)format_device_id(cfg_.upload.device_mac, cfg_.upload.device_id);
    }
}

void AmtisFsm::enter(FsmState next) noexcept {
    state_ = next;
    led_.set_state(fsm_to_led(next));
    if (next != FsmState::RIDING_LOG) {
        dwell_active_ = false;
    }
    if (next == FsmState::FAULT) {
        fault_retry_at_ms_ = clk_.monotonic_ms() + cfg_.fault_retry_ms;
    }
}

void AmtisFsm::begin() noexcept {
    boot_ms_ = clk_.monotonic_ms();
    dwell_start_ms_ = boot_ms_;
    dwell_active_ = false;
    have_fix_ = false;
    wifi_connected_ = net_.is_connected();
    force_sync_requested_ = false;
    external_storage_yielded_ = false;
    boot_health_attempted_ = false;
    boot_health_only_ = false;
    last_wifi_rssi_ = 0;
    last_http_status_ = 0;
    reset_sync_backoff(boot_ms_);
    enter(FsmState::BOOT_RECOVERY);
    if (!cfg_.external_recorder_pipeline) {
        (void)recorder_.recover_orphaned_parts(
            cfg_.ride_dir != nullptr ? cfg_.ride_dir : "/", cfg_.boot_temp_c);
    }
    enter(FsmState::ACQUIRE_FIX);
    led_.tick();
}

bool AmtisFsm::is_fix_valid(const TelemetryRecordV2& rec) noexcept {
    const uint8_t fix_type = static_cast<uint8_t>((rec.fix_flags & kFixTypeMask) >> kFixTypeShift);
    return (rec.fix_flags & kFixFlagGnssOk) != 0u && fix_type == 3u;
}

bool AmtisFsm::start_ride(const TelemetryRecordV2& rec) noexcept {
    if (cfg_.external_recorder_pipeline) {
        const bool ok = cfg_.on_start_ride != nullptr &&
                        cfg_.on_start_ride(cfg_.cb_ctx, rec);
        if (ok) {
            dwell_active_ = false;
        }
        return ok;
    }
    uint64_t start_unix_ms = rec.unix_ms;
    if (start_unix_ms == 0u) {
        start_unix_ms = clk_.wall_unix_ms();
    }
    const bool ok = recorder_.start_ride(cfg_.device_mac, cfg_.boot_count, start_unix_ms,
                                         cfg_.fw_git_hash, cfg_.boot_temp_c);
    if (ok) {
        dwell_active_ = false;
    }
    return ok;
}

void AmtisFsm::on_telemetry(const TelemetryRecordV2& rec) noexcept {
    if (state_ == FsmState::FAULT) {
        return;
    }

    have_fix_ = is_fix_valid(rec);

    if ((state_ == FsmState::HOME_DWELL_WIFI_SCAN ||
         state_ == FsmState::SYNCING_CLOUD || state_ == FsmState::IDLE_SYNCED) &&
        rec.speed_cms >= cfg_.abort_speed_cms) {
        handle_abort(rec);
        return;
    }

    switch (state_) {
        case FsmState::BOOT_RECOVERY:
            break;
        case FsmState::ACQUIRE_FIX:
            if (have_fix_ && start_ride(rec)) {
                if (!cfg_.external_recorder_pipeline) {
                    (void)recorder_.append_telemetry(rec);
                }
                enter(FsmState::RIDING_LOG);
                update_dwell(rec);
            }
            break;
        case FsmState::RIDING_LOG:
            if (!cfg_.external_recorder_pipeline) {
                if (!recorder_.is_recording()) {
                    if (!start_ride(rec)) {
                        break;
                    }
                    (void)recorder_.append_telemetry(rec);
                } else {
                    (void)recorder_.append_telemetry(rec);
                }
            }
            update_dwell(rec);
            break;
        case FsmState::HOME_DWELL_WIFI_SCAN:
        case FsmState::SYNCING_CLOUD:
        case FsmState::IDLE_SYNCED:
            if (!cfg_.external_recorder_pipeline && recorder_.is_recording()) {
                (void)recorder_.append_telemetry(rec);
            }
            break;
        case FsmState::FAULT:
            break;
    }
}

void AmtisFsm::tick() noexcept {
    const uint32_t now = clk_.monotonic_ms();
    if (!cfg_.external_recorder_pipeline && recorder_.is_recording()) {
        (void)recorder_.poll_sync();
    }

    if (force_sync_requested_) {
        force_sync_requested_ = false;
        if (state_ != FsmState::FAULT) {
            reset_sync_backoff(now);
            enter_scan();
        }
    }

    switch (state_) {
        case FsmState::BOOT_RECOVERY:
            enter(FsmState::ACQUIRE_FIX);
            break;
        case FsmState::ACQUIRE_FIX: {
            const bool have_bin = has_unsynced_bin();
            const bool want_boot_health = !boot_health_attempted_ &&
                                          cfg_.wifi_ssid != nullptr &&
                                          cfg_.wifi_ssid[0] != '\0';
            if (!have_fix_ && (now - boot_ms_) >= cfg_.garage_nofix_ms &&
                (have_bin || want_boot_health)) {
                boot_health_only_ = !have_bin;
                if (boot_health_only_) {
                    boot_health_attempted_ = true;
                }
                enter_scan();
            }
            break;
        }
        case FsmState::RIDING_LOG:
            if (dwell_active_ && (now - dwell_start_ms_) >= cfg_.dwell_ms) {
                enter_scan();
            }
            break;
        case FsmState::HOME_DWELL_WIFI_SCAN:
        case FsmState::SYNCING_CLOUD:
            attempt_connect_and_sync();
            break;
        case FsmState::IDLE_SYNCED:
            break;
        case FsmState::FAULT:
            if (static_cast<int32_t>(now - fault_retry_at_ms_) >= 0) {
                if (cfg_.on_fault_recovery != nullptr &&
                    cfg_.on_fault_recovery(cfg_.cb_ctx)) {
                    boot_ms_ = now;
                    dwell_active_ = false;
                    enter(FsmState::BOOT_RECOVERY);
                    enter(FsmState::ACQUIRE_FIX);
                } else {
                    fault_retry_at_ms_ = now + cfg_.fault_retry_ms;
                }
            }
            break;
    }
    led_.tick();
}

void AmtisFsm::update_dwell(const TelemetryRecordV2& rec) noexcept {
    if (!is_fix_valid(rec)) {
        dwell_active_ = false;
        return;
    }
    const double distance_m = haversine_distance_m(rec.lat_e7, rec.lon_e7,
                                                   cfg_.home_lat_e7, cfg_.home_lon_e7);
    if (distance_m > static_cast<double>(cfg_.geofence_m) ||
        rec.speed_cms >= cfg_.dwell_speed_cms) {
        dwell_active_ = false;
        return;
    }
    if (!dwell_active_) {
        dwell_active_ = true;
        dwell_start_ms_ = clk_.monotonic_ms();
        return;
    }
    if ((clk_.monotonic_ms() - dwell_start_ms_) >= cfg_.dwell_ms) {
        enter_scan();
    }
}

void AmtisFsm::enter_scan() noexcept {
    if (state_ == FsmState::HOME_DWELL_WIFI_SCAN) {
        return;
    }
    reset_sync_backoff(clk_.monotonic_ms());
    enter(FsmState::HOME_DWELL_WIFI_SCAN);
}

bool AmtisFsm::sync_attempt_due(uint32_t now) const noexcept {
    if (!cfg_.enable_sync_backoff) {
        return true;
    }
    return static_cast<int32_t>(now - next_sync_attempt_ms_) >= 0;
}

void AmtisFsm::reset_sync_backoff(uint32_t now) noexcept {
    sync_backoff_ms_ = cfg_.sync_backoff_init_ms;
    if (sync_backoff_ms_ > cfg_.sync_backoff_max_ms) {
        sync_backoff_ms_ = cfg_.sync_backoff_max_ms;
    }
    next_sync_attempt_ms_ = now;
}

void AmtisFsm::schedule_sync_retry(uint32_t now) noexcept {
    if (cfg_.external_recorder_pipeline && external_storage_yielded_) {
        if (cfg_.on_resume_logging != nullptr) {
            cfg_.on_resume_logging(cfg_.cb_ctx);
        }
        external_storage_yielded_ = false;
    }
    net_.disconnect();
    wifi_connected_ = false;
    if (!cfg_.enable_sync_backoff) {
        return;
    }
    next_sync_attempt_ms_ = now + sync_backoff_ms_;
    const uint32_t max_ms = cfg_.sync_backoff_max_ms;
    if (sync_backoff_ms_ >= max_ms || sync_backoff_ms_ > max_ms / 2u) {
        sync_backoff_ms_ = max_ms;
    } else {
        sync_backoff_ms_ *= 2u;
    }
}

void AmtisFsm::attempt_connect_and_sync() noexcept {
    const uint32_t now = clk_.monotonic_ms();
    if (!sync_attempt_due(now)) {
        return;
    }
    if (!net_.is_connected()) {
        if (cfg_.wifi_ssid == nullptr) {
            return;
        }
        if (!net_.connect(cfg_.wifi_ssid, cfg_.wifi_psk, cfg_.wifi_timeout_ms)) {
            if (boot_health_only_) {
                boot_health_only_ = false;
                net_.disconnect();
                wifi_connected_ = false;
                enter(FsmState::ACQUIRE_FIX);
                return;
            }
            schedule_sync_retry(now);
            return;
        }
    }
    wifi_connected_ = true;
    {
        int8_t rssi = 0;
        if (net_.rssi_dbm(rssi)) {
            last_wifi_rssi_ = rssi;
        }
    }

    if (cfg_.external_recorder_pipeline) {
        if (!external_storage_yielded_) {
            if (cfg_.on_close_and_yield == nullptr ||
                !cfg_.on_close_and_yield(cfg_.cb_ctx)) {
                schedule_sync_retry(now);
                return;
            }
            external_storage_yielded_ = true;
        }
    } else if (recorder_.is_recording()) {
        if (!recorder_.close_ride(kTempUncalibrated) && recorder_.is_recording()) {
            schedule_sync_retry(now);
            return;
        }
    }

    enter(FsmState::SYNCING_CLOUD);
    if (!run_sync()) {
        if (boot_health_only_) {
            boot_health_only_ = false;
            if (cfg_.external_recorder_pipeline && external_storage_yielded_) {
                if (cfg_.on_resume_logging != nullptr) {
                    cfg_.on_resume_logging(cfg_.cb_ctx);
                }
                external_storage_yielded_ = false;
            }
            net_.disconnect();
            wifi_connected_ = false;
            enter(FsmState::ACQUIRE_FIX);
            return;
        }
        schedule_sync_retry(clk_.monotonic_ms());
        return;
    }
    boot_health_only_ = false;
    boot_health_attempted_ = true;
    reset_sync_backoff(now);
    if (cfg_.external_recorder_pipeline && external_storage_yielded_) {
        if (cfg_.on_resume_logging != nullptr) {
            cfg_.on_resume_logging(cfg_.cb_ctx);
        }
        external_storage_yielded_ = false;
    }
}

bool AmtisFsm::run_sync() noexcept {
    static BinEntry entries[kMaxBinEntries];
    BinLister lister(entries, kMaxBinEntries);
    if (!fs_.list_dir(cfg_.ride_dir != nullptr ? cfg_.ride_dir : "/", lister)) {
        return false;
    }

    char path[192];
    for (size_t i = 0; i < lister.count(); ++i) {
        join_path(cfg_.ride_dir != nullptr ? cfg_.ride_dir : "/", entries[i].name, path,
                  sizeof(path));
        const uint64_t now_s = clk_.wall_unix_ms() / 1000u;
        int32_t http_status = 0;
        const bool up_ok = upload_ride_file(fs_, net_, crypto_, cfg_.upload, path,
                                            entries[i].name, now_s, &http_status);
        if (http_status != 0) {
            last_http_status_ = http_status;
        }
        if (!up_ok) {
            return false;
        }
    }

    if (!post_health()) {
        return false;
    }
    enter(FsmState::IDLE_SYNCED);
    return true;
}

void AmtisFsm::handle_abort(const TelemetryRecordV2& rec) noexcept {
    if (net_.is_connected()) {
        net_.disconnect();
    }
    wifi_connected_ = false;
    reset_sync_backoff(clk_.monotonic_ms());

    if (cfg_.external_recorder_pipeline) {
        if (external_storage_yielded_) {
            if (cfg_.on_resume_logging != nullptr) {
                cfg_.on_resume_logging(cfg_.cb_ctx);
            }
            external_storage_yielded_ = false;
        }
        if (!start_ride(rec)) {
            enter(FsmState::FAULT);
            return;
        }
        enter(FsmState::RIDING_LOG);
        return;
    }

    if (!recorder_.is_recording()) {
        if (!start_ride(rec)) {
            enter(FsmState::FAULT);
            return;
        }
    }
    (void)recorder_.append_telemetry(rec);
    enter(FsmState::RIDING_LOG);
}

bool AmtisFsm::has_unsynced_bin() noexcept {
    static BinEntry entries[kMaxBinEntries];
    BinLister lister(entries, kMaxBinEntries);
    if (!fs_.list_dir(cfg_.ride_dir != nullptr ? cfg_.ride_dir : "/", lister)) {
        return false;
    }
    return lister.count() > 0u;
}

bool AmtisFsm::post_health() noexcept {
    HealthSnapshot snap{};
    if (!format_device_id(cfg_.device_mac, snap.device_id)) {
        return false;
    }
    const uint32_t now_ms = clk_.monotonic_ms();
    snap.uptime_sec = (now_ms - boot_ms_) / 1000u;
    snap.reset_reason = cfg_.reset_reason;
    snap.fsm_state = fsm_state_to_str(FsmState::SYNCING_CLOUD);
    snap.free_sram_kb = cfg_.free_sram_kb;
    snap.ring_high_water = 0u;
    snap.storage_max_write_ms = 0u;
    snap.uart_rx_drops = 0u;
    snap.storage_write_errors = 0u;
    if (!cfg_.external_recorder_pipeline) {
        snap.storage_max_write_ms = recorder_.max_write_ms();
        snap.storage_write_errors = recorder_.write_errors();
    }
    int8_t rssi = 0;
    if (net_.rssi_dbm(rssi)) {
        last_wifi_rssi_ = rssi;
        snap.rssi_dbm = rssi;
    } else {
        snap.rssi_dbm = last_wifi_rssi_;
    }
    snap.mcu_temp_c = cfg_.boot_temp_c;
    snap.housing_temp_c = diag_.estimate_housing_temp_c(cfg_.boot_temp_c);
    if (cfg_.fill_live_metrics != nullptr) {
        cfg_.fill_live_metrics(cfg_.cb_ctx, snap);
    }

    const uint64_t now_s = clk_.wall_unix_ms() / 1000u;
    int32_t http_status = 0;
    const bool ok = post_health_snapshot(net_, crypto_, cfg_.upload, snap, now_s, &http_status);
    if (http_status != 0) {
        last_http_status_ = http_status;
    }
    return ok;
}

void AmtisFsm::request_force_sync() noexcept {
    boot_health_only_ = false;
    reset_sync_backoff(clk_.monotonic_ms());
    force_sync_requested_ = true;
}

} // namespace amtis