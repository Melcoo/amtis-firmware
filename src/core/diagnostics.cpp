#include "core/diagnostics.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "telemetry_pack.h"

namespace amtis {
namespace {

constexpr const char* kNvsDiagKey = "diag_state";
constexpr const char* kNvsBootHistKey = "boot_hist";

struct NvsDiagStateV1 {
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

static_assert(sizeof(NvsDiagStateV1) == 104u, "NvsDiagStateV1 must be 104 bytes");

uint32_t crc32_prefix(const void* data, size_t len) noexcept {
    return crc32_ieee(static_cast<const uint8_t*>(data), len);
}

class JsonWriter {
public:
    JsonWriter(char* buf, size_t cap) noexcept : buf_(buf), cap_(cap), pos_(0u), failed_(false) {}

    bool append(const char* s) noexcept {
        if (failed_ || s == nullptr) {
            failed_ = true;
            return false;
        }
        while (*s != '\0') {
            if (pos_ + 1u >= cap_) {
                failed_ = true;
                return false;
            }
            buf_[pos_++] = *s++;
        }
        buf_[pos_] = '\0';
        return true;
    }

    template <typename... Args>
    bool printf(const char* fmt, Args... args) noexcept {
        if (failed_ || buf_ == nullptr || pos_ >= cap_) {
            failed_ = true;
            return false;
        }
        const int n = std::snprintf(buf_ + pos_, cap_ - pos_, fmt, args...);
        if (n < 0 || static_cast<size_t>(n) >= cap_ - pos_) {
            failed_ = true;
            return false;
        }
        pos_ += static_cast<size_t>(n);
        return true;
    }

    size_t length() const noexcept { return pos_; }
    bool ok() const noexcept { return !failed_; }

private:
    char* buf_;
    size_t cap_;
    size_t pos_;
    bool failed_;
};

} // namespace

uint32_t crc32_ieee(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

DiagnosticsEngine::DiagnosticsEngine() noexcept
    : hot_boot_(false), self_heat_offset_c_(0) {}

bool DiagnosticsEngine::load_nvs(INvsStore& nvs, NvsDiagState& out) noexcept {
    uint8_t raw[sizeof(NvsDiagState)]{};
    size_t len = 0u;
    if (!nvs.get_blob(kNvsDiagKey, raw, sizeof(raw), len)) {
        return false;
    }
    if (len == sizeof(NvsDiagState)) {
        NvsDiagState tmp;
        std::memcpy(&tmp, raw, sizeof(tmp));
        const uint32_t expect = crc32_prefix(&tmp, offsetof(NvsDiagState, crc32));
        if (tmp.crc32 != expect) {
            return false;
        }
        out = tmp;
        return true;
    }
    if (len == sizeof(NvsDiagStateV1)) {
        NvsDiagStateV1 v1;
        std::memcpy(&v1, raw, sizeof(v1));
        const uint32_t expect = crc32_prefix(&v1, offsetof(NvsDiagStateV1, crc32));
        if (v1.crc32 != expect) {
            return false;
        }
        std::memset(&out, 0, sizeof(out));
        out.version = kNvsDiagVersion;
        out.boot_count = v1.boot_count;
        std::memcpy(out.reset_hist, v1.reset_hist, sizeof(out.reset_hist));
        out.rides_started = v1.rides_started;
        out.parts_recovered = v1.parts_recovered;
        out.parts_discarded = v1.parts_discarded;
        out.uploads_ok = v1.uploads_ok;
        out.uploads_err = v1.uploads_err;
        out.http_err = v1.http_err;
        out.uart_drops_total = v1.uart_drops_total;
        out.storage_err_total = v1.storage_err_total;
        out.last_shutdown_unix_s = v1.last_shutdown_unix_s;
        out.max_mcu_temp_c = v1.max_mcu_temp_c;
        out.total_uptime_sec = 0u;
        out.short_boot_count = 0u;
        out.crc32 = crc32_prefix(&out, offsetof(NvsDiagState, crc32));
        return true;
    }
    return false;
}

bool DiagnosticsEngine::save_nvs(INvsStore& nvs, NvsDiagState& st) noexcept {
    st.pad[0] = 0u;
    st.pad[1] = 0u;
    st.pad[2] = 0u;
    st.crc32 = crc32_prefix(&st, offsetof(NvsDiagState, crc32));
    if (!nvs.set_blob(kNvsDiagKey, reinterpret_cast<const uint8_t*>(&st), sizeof(st))) {
        return false;
    }
    return nvs.commit();
}

bool DiagnosticsEngine::load_boot_history(INvsStore& nvs, BootHistoryRing& out) noexcept {
    BootHistoryRing tmp;
    std::memset(&tmp, 0, sizeof(tmp));
    size_t len = 0u;
    if (!nvs.get_blob(kNvsBootHistKey, reinterpret_cast<uint8_t*>(&tmp), sizeof(tmp), len)) {
        return false;
    }
    if (len != sizeof(tmp) || tmp.version != kBootHistoryVersion ||
        tmp.count > kBootHistoryDepth || tmp.write_idx >= kBootHistoryDepth) {
        return false;
    }
    const uint32_t expect = crc32_prefix(&tmp, offsetof(BootHistoryRing, crc32));
    if (tmp.crc32 != expect) {
        return false;
    }
    out = tmp;
    return true;
}

bool DiagnosticsEngine::save_boot_history(INvsStore& nvs, BootHistoryRing& hist) noexcept {
    hist.version = kBootHistoryVersion;
    hist.pad[0] = 0u;
    hist.pad[1] = 0u;
    hist.crc32 = crc32_prefix(&hist, offsetof(BootHistoryRing, crc32));
    if (!nvs.set_blob(kNvsBootHistKey, reinterpret_cast<const uint8_t*>(&hist), sizeof(hist))) {
        return false;
    }
    return nvs.commit();
}

BootSessionEntry* DiagnosticsEngine::active_boot_slot(BootHistoryRing& hist) noexcept {
    if (hist.count == 0u || hist.count > kBootHistoryDepth ||
        hist.write_idx >= kBootHistoryDepth) {
        return nullptr;
    }
    const size_t idx = (hist.write_idx == 0u) ? (kBootHistoryDepth - 1u)
                                              : static_cast<size_t>(hist.write_idx - 1u);
    return &hist.entries[idx];
}

const BootSessionEntry* DiagnosticsEngine::active_boot_slot(
    const BootHistoryRing& hist) noexcept {
    if (hist.count == 0u || hist.count > kBootHistoryDepth ||
        hist.write_idx >= kBootHistoryDepth) {
        return nullptr;
    }
    const size_t idx = (hist.write_idx == 0u) ? (kBootHistoryDepth - 1u)
                                              : static_cast<size_t>(hist.write_idx - 1u);
    return &hist.entries[idx];
}

void DiagnosticsEngine::start_boot_session(NvsDiagState& diag, BootHistoryRing& hist,
                                           uint32_t boot_id, uint8_t reset_reason,
                                           int8_t boot_temp_c) noexcept {
    if (hist.version != kBootHistoryVersion || hist.count > kBootHistoryDepth ||
        hist.write_idx >= kBootHistoryDepth) {
        std::memset(&hist, 0, sizeof(hist));
        hist.version = kBootHistoryVersion;
    }

    BootSessionEntry* prev = active_boot_slot(hist);
    if (prev != nullptr && prev->boot_id > 0u &&
        (prev->flags & kBootFlagShortEvaluated) == 0u) {
        if (prev->uptime_sec < 60u) {
            ++diag.short_boot_count;
        }
        prev->flags = static_cast<uint8_t>(prev->flags | kBootFlagShortEvaluated);
    }

    const size_t w = static_cast<size_t>(hist.write_idx);
    BootSessionEntry& slot = hist.entries[w];
    std::memset(&slot, 0, sizeof(slot));
    slot.boot_id = boot_id;
    slot.reset_reason = reset_reason;
    slot.max_temp_c = boot_temp_c;
    slot.last_wifi_rssi = 0;

    hist.write_idx = static_cast<uint8_t>((w + 1u) % kBootHistoryDepth);
    if (hist.count < kBootHistoryDepth) {
        ++hist.count;
    }
}

void DiagnosticsEngine::accumulate_uptime(NvsDiagState& diag, BootHistoryRing& hist,
                                          uint32_t current_uptime_sec,
                                          uint32_t& last_accounted_uptime_sec) noexcept {
    uint32_t delta = 0u;
    if (current_uptime_sec >= last_accounted_uptime_sec) {
        delta = current_uptime_sec - last_accounted_uptime_sec;
    } else {
        delta = current_uptime_sec;
    }
    last_accounted_uptime_sec = current_uptime_sec;
    diag.total_uptime_sec += delta;

    BootSessionEntry* slot = active_boot_slot(hist);
    if (slot != nullptr && current_uptime_sec >= slot->uptime_sec) {
        slot->uptime_sec = current_uptime_sec;
    }
}

const char* DiagnosticsEngine::reset_reason_short(uint8_t reason) noexcept {
    switch (static_cast<ResetReason>(reason)) {
        case ResetReason::POWERON:
            return "PWR";
        case ResetReason::EXT:
            return "EXT";
        case ResetReason::SW:
            return "SW";
        case ResetReason::PANIC:
            return "PANIC";
        case ResetReason::INT_WDT:
            return "INT_WDT";
        case ResetReason::TASK_WDT:
            return "TASK_WDT";
        case ResetReason::WDT:
            return "WDT";
        case ResetReason::DEEPSLEEP:
            return "DEEPSLP";
        case ResetReason::BROWNOUT:
            return "BROWNOUT";
        case ResetReason::SDIO:
            return "SDIO";
        case ResetReason::USB:
            return "USB";
        case ResetReason::UNKNOWN:
        default:
            return "UNK";
    }
}

bool DiagnosticsEngine::validate_breadcrumb(const RtcCrashBreadcrumb& bc) noexcept {
    if (bc.magic != kCrashBreadcrumbMagic) {
        return false;
    }
    const uint32_t expect = crc32_prefix(&bc, offsetof(RtcCrashBreadcrumb, crc32));
    return bc.crc32 == expect;
}

void DiagnosticsEngine::seal_breadcrumb(RtcCrashBreadcrumb& bc) noexcept {
    bc.magic = kCrashBreadcrumbMagic;
    bc.pad[0] = 0u;
    bc.pad[1] = 0u;
    bc.pad[2] = 0u;
    bc.crc32 = crc32_prefix(&bc, offsetof(RtcCrashBreadcrumb, crc32));
}

void DiagnosticsEngine::init_boot_thermal(ResetReason reason, uint64_t now_unix_s,
                                          uint64_t last_shutdown_unix_s,
                                          int8_t self_heat_offset_c) noexcept {
    self_heat_offset_c_ = self_heat_offset_c;
    const uint64_t delta = (now_unix_s >= last_shutdown_unix_s)
                               ? (now_unix_s - last_shutdown_unix_s)
                               : 0u;
    hot_boot_ = (reason != ResetReason::POWERON) || (delta < 1800u);
}

int8_t DiagnosticsEngine::estimate_housing_temp_c(int8_t mcu_temp_c) const noexcept {
    if (hot_boot_) {
        return kTempUncalibrated;
    }
    int v = static_cast<int>(mcu_temp_c) - static_cast<int>(self_heat_offset_c_);
    if (v < -127) {
        v = -127;
    }
    if (v > 127) {
        v = 127;
    }
    return static_cast<int8_t>(v);
}

DiagRecordV2 DiagnosticsEngine::build_diag_record(uint64_t unix_ms, int8_t mcu_temp_c,
                                                   ResetReason reason, uint16_t free_sram_kb,
                                                   uint16_t rb_hw, uint16_t max_wr_ms,
                                                   uint16_t rx_drops, uint16_t wr_errs,
                                                   uint32_t uptime_sec) const noexcept {
    DiagRecordV2 r;
    std::memset(&r, 0, sizeof(r));
    r.unix_ms = unix_ms;
    r.mcu_temp_c = mcu_temp_c;
    r.reset_reason = static_cast<uint8_t>(reason);
    r.free_sram_kb = free_sram_kb;
    r.rb_high_water = rb_hw;
    r.storage_max_write_ms = max_wr_ms;
    r.uart_rx_drops = rx_drops;
    r.storage_write_errors = wr_errs;
    r.uptime_sec = uptime_sec;
    r.housing_temp_c = estimate_housing_temp_c(mcu_temp_c);
    r.record_type =
        static_cast<uint8_t>(kRecordTypeDiagMask | (hot_boot_ ? kDiagHotBootMask : 0u));
    r.reserved_flags = 0u;
    seal_diag_record(r);
    return r;
}

bool format_health_json(const HealthSnapshot& s, char* out, size_t cap,
                        size_t& out_len) noexcept {
    if (out == nullptr || cap == 0u) {
        return false;
    }
    const char* state = (s.fsm_state != nullptr) ? s.fsm_state : "";
    JsonWriter w(out, cap);
    if (!w.printf(
            "{\"device_id\":\"%s\",\"uptime_sec\":%lu,\"reset_reason\":%u,\"fsm_state\":\"%s\","
            "\"free_sram_kb\":%u,\"ring_high_water\":%u,\"storage_max_write_ms\":%u,"
            "\"uart_rx_drops\":%u,\"storage_write_errors\":%u,\"rssi_dbm\":%d,"
            "\"mcu_temp_c\":%d,\"housing_temp_c\":%d",
            s.device_id, static_cast<unsigned long>(s.uptime_sec),
            static_cast<unsigned>(s.reset_reason), state,
            static_cast<unsigned>(s.free_sram_kb), static_cast<unsigned>(s.ring_high_water),
            static_cast<unsigned>(s.storage_max_write_ms),
            static_cast<unsigned>(s.uart_rx_drops),
            static_cast<unsigned>(s.storage_write_errors), static_cast<int>(s.rssi_dbm),
            static_cast<int>(s.mcu_temp_c), static_cast<int>(s.housing_temp_c))) {
        return false;
    }

    if (s.boot_count > 0u) {
        (void)w.printf(",\"boot_count\":%lu", static_cast<unsigned long>(s.boot_count));
    }
    if (s.fw_git_hash != 0u) {
        (void)w.printf(",\"fw_git_hash\":%lu", static_cast<unsigned long>(s.fw_git_hash));
    }
    if (s.storage_backend != nullptr && s.storage_backend[0] != '\0') {
        (void)w.printf(",\"storage_backend\":\"%s\"", s.storage_backend);
    }
    if (s.storage_total_bytes > 0ull) {
        (void)w.printf(",\"storage_used_bytes\":%llu,\"storage_total_bytes\":%llu",
                       static_cast<unsigned long long>(s.storage_used_bytes),
                       static_cast<unsigned long long>(s.storage_total_bytes));
    }

    if (s.reset_hist != nullptr) {
        (void)w.append(",\"reset_histogram\":{");
        bool first_hist = true;
        for (size_t i = 0u; i < 12u; ++i) {
            if (s.reset_hist[i] == 0u) {
                continue;
            }
            if (!first_hist) {
                (void)w.append(",");
            }
            (void)w.printf("\"%s\":%lu",
                           DiagnosticsEngine::reset_reason_short(static_cast<uint8_t>(i)),
                           static_cast<unsigned long>(s.reset_hist[i]));
            first_hist = false;
        }
        (void)w.append("}");
    }

    if (s.diag_state != nullptr || s.boot_history != nullptr) {
        (void)w.append(",\"lifetime_counters\":{");
        bool need_comma = false;
        if (s.diag_state != nullptr) {
            (void)w.printf(
                "\"total_uptime_sec\":%lu,\"current_uptime_sec\":%lu,"
                "\"short_boot_count\":%lu,\"rides_started\":%lu,"
                "\"parts_recovered\":%lu,\"parts_discarded\":%lu,"
                "\"uploads_ok\":%lu,\"uploads_err\":%lu",
                static_cast<unsigned long>(s.diag_state->total_uptime_sec),
                static_cast<unsigned long>(s.uptime_sec),
                static_cast<unsigned long>(s.diag_state->short_boot_count),
                static_cast<unsigned long>(s.diag_state->rides_started),
                static_cast<unsigned long>(s.diag_state->parts_recovered),
                static_cast<unsigned long>(s.diag_state->parts_discarded),
                static_cast<unsigned long>(s.diag_state->uploads_ok),
                static_cast<unsigned long>(s.diag_state->uploads_err));
            need_comma = true;
        }
        if (s.boot_history != nullptr && s.boot_history->count > 0u &&
            s.boot_history->count <= kBootHistoryDepth &&
            s.boot_history->write_idx < kBootHistoryDepth) {
            if (need_comma) {
                (void)w.append(",");
            }
            (void)w.append("\"recent_boots\":[");
            const size_t total = static_cast<size_t>(s.boot_history->count);
            const size_t show = (total > 6u) ? 6u : total;
            const size_t oldest = (total < kBootHistoryDepth)
                                      ? 0u
                                      : static_cast<size_t>(s.boot_history->write_idx);
            const size_t start_off = total - show;
            for (size_t k = 0u; k < show; ++k) {
                const size_t idx = (oldest + start_off + k) % kBootHistoryDepth;
                const BootSessionEntry& e = s.boot_history->entries[idx];
                if (k > 0u) {
                    (void)w.append(",");
                }
                (void)w.printf(
                    "{\"boot_id\":%lu,\"up\":%lu,\"utc\":%lu,\"bytes\":%lu,"
                    "\"rst\":\"%s\",\"peak\":%u,\"last\":%u,\"sats\":%u,"
                    "\"maxT\":%d,\"rssi\":%d,\"flags\":%u}",
                    static_cast<unsigned long>(e.boot_id),
                    static_cast<unsigned long>(e.uptime_sec),
                    static_cast<unsigned long>(e.first_utc_s),
                    static_cast<unsigned long>(e.ride_bytes),
                    DiagnosticsEngine::reset_reason_short(e.reset_reason),
                    static_cast<unsigned>(e.peak_state),
                    static_cast<unsigned>(e.last_state),
                    static_cast<unsigned>(e.max_sats),
                    static_cast<int>(e.max_temp_c),
                    static_cast<int>(e.last_wifi_rssi),
                    static_cast<unsigned>(e.flags));
            }
            (void)w.append("]");
        }
        (void)w.append("}");
    }

    (void)w.append("}");
    if (!w.ok()) {
        return false;
    }
    out_len = w.length();
    return true;
}

} // namespace amtis