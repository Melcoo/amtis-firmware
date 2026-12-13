#pragma once

#include <cstddef>
#include <cstdint>

#include "hal/hal_interfaces.h"
#include "telemetry_types.h"

namespace amtis {

struct RecoveryStats {
    uint32_t promoted;
    uint32_t discarded;
    uint32_t truncated_bytes;
};

class RideRecorder {
public:
    static constexpr size_t kStageCapacity = 4096;
    static constexpr uint32_t kFlushIntervalMs = 5000;
    static constexpr size_t kMaxPathLen = 64;

    RideRecorder(IBlockStorage& fs, IClock& clk) noexcept;

    RideRecorder(const RideRecorder&) = delete;
    RideRecorder& operator=(const RideRecorder&) = delete;

    bool start_ride(const uint8_t mac[6], uint32_t boot_count, uint64_t start_unix_ms,
                    uint32_t fw_git_hash, int8_t boot_temp_c) noexcept;
    bool append_telemetry(const TelemetryRecordV2& rec) noexcept;
    bool append_diag(const DiagRecordV2& rec) noexcept;
    bool poll_sync() noexcept;
    bool close_ride(int8_t max_temp_c) noexcept;

    RecoveryStats recover_orphaned_parts(const char* dir, int8_t fallback_max_temp_c) noexcept;
    uint32_t run_storage_gc(const char* dir) noexcept;

    bool is_recording() const noexcept { return recording_; }
    const char* active_path() const noexcept { return recording_ ? path_ : nullptr; }
    uint16_t max_write_ms() const noexcept { return max_write_ms_; }
    uint16_t write_errors() const noexcept { return write_errors_; }
    uint32_t ride_bytes_written() const noexcept { return ride_bytes_written_; }
    void reset_interval_metrics() noexcept;

private:
    bool ensure_stage_room() noexcept;
    bool flush_stage() noexcept;
    bool append_block(const uint8_t block[32]) noexcept;
    bool build_part_path(const char* dir, const char* name, char* out, size_t cap) const noexcept;

    IBlockStorage& fs_;
    IClock& clk_;

    alignas(64) uint8_t stage_[kStageCapacity];
    size_t stage_len_;

    char path_[kMaxPathLen + 1];
    FileHeaderV2 header_;

    bool recording_;
    bool header_sealed_;
    uint32_t last_flush_ms_;
    uint16_t max_write_ms_;
    uint16_t write_errors_;
    uint32_t ride_bytes_written_;
};

}