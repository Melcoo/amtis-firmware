#include "core/ride_recorder.h"

#include <cstdio>
#include <cstring>

#include "telemetry_pack.h"

namespace amtis {
namespace {

constexpr size_t kMaxRecoverEntries = 32;
constexpr size_t kNameCap = 65;

struct FileEntry {
    char name[kNameCap];
    uint64_t sort_key;
};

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
    (void)std::snprintf(out, cap, "%s%s%s", (dir != nullptr) ? dir : "", need_sep ? "/" : "",
                        name);
}

const char* base_name(const char* path) noexcept {
    const char* base = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

uint64_t parse_epoch(const char* name) noexcept {
    if (std::strncmp(name, "RID_", 4) != 0) {
        return 0u;
    }
    const char* p = name + 4;
    while (*p >= '0' && *p <= '9') {
        ++p;
    }
    if (*p != '_') {
        return 0u;
    }
    ++p;
    uint64_t v = 0u;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + static_cast<uint64_t>(*p - '0');
        ++p;
    }
    return v;
}

class NameLister final : public IFileVisitor {
public:
    NameLister(FileEntry* entries, size_t cap) noexcept : entries_(entries), cap_(cap), count_(0) {}

    bool visit(const char* path, size_t size) noexcept override {
        (void)size;
        if (count_ >= cap_) {
            return true;
        }
        const char* base = base_name(path);
        const size_t len = std::strlen(base);
        if (len >= kNameCap) {
            return true;
        }
        std::memcpy(entries_[count_].name, base, len + 1u);
        entries_[count_].sort_key = parse_epoch(base);
        ++count_;
        return true;
    }

    size_t count() const noexcept { return count_; }
    const FileEntry* entries() const noexcept { return entries_; }

private:
    FileEntry* entries_;
    size_t cap_;
    size_t count_;
};

void insertion_sort_by_key(FileEntry* entries, size_t count) noexcept {
    for (size_t i = 1; i < count; ++i) {
        const FileEntry key = entries[i];
        size_t j = i;
        while (j > 0u && entries[j - 1u].sort_key > key.sort_key) {
            entries[j] = entries[j - 1u];
            --j;
        }
        entries[j] = key;
    }
}

uint16_t sat_u16(uint32_t v) noexcept {
    return (v > 0xFFFFu) ? static_cast<uint16_t>(0xFFFFu) : static_cast<uint16_t>(v);
}

} // namespace

RideRecorder::RideRecorder(IBlockStorage& fs, IClock& clk) noexcept : fs_(fs), clk_(clk) {
    std::memset(stage_, 0, sizeof(stage_));
    std::memset(path_, 0, sizeof(path_));
    std::memset(&header_, 0, sizeof(header_));
    stage_len_ = 0u;
    recording_ = false;
    header_sealed_ = false;
    last_flush_ms_ = 0u;
    max_write_ms_ = 0u;
    write_errors_ = 0u;
    ride_bytes_written_ = 0u;
}

bool RideRecorder::start_ride(const uint8_t mac[6], uint32_t boot_count,
                              uint64_t start_unix_ms, uint32_t fw_git_hash,
                              int8_t boot_temp_c) noexcept {
    if (mac == nullptr) {
        return false;
    }
    const int n = std::snprintf(path_, sizeof(path_), "RID_%llu_%llu.bin.part",
                                static_cast<unsigned long long>(boot_count),
                                static_cast<unsigned long long>(start_unix_ms));
    if (n <= 0 || static_cast<size_t>(n) > kMaxPathLen) {
        return false;
    }

    std::memset(&header_, 0, sizeof(header_));
    std::memcpy(header_.magic, kMagic, 4);
    header_.schema_ver = kSchemaVersion;
    header_.record_size = kRecordSize;
    std::memcpy(header_.device_mac, mac, 6);
    header_.boot_count = boot_count;
    header_.start_unix_ms = start_unix_ms;
    header_.fw_git_hash = fw_git_hash;
    header_.boot_temp_c = boot_temp_c;
    header_.max_temp_c = 0;
    seal_file_header(header_);

    if (!fs_.open_append(path_)) {
        write_errors_ = sat_u16(static_cast<uint32_t>(write_errors_) + 1u);
        return false;
    }
    const uint32_t t0 = clk_.monotonic_ms();
    const size_t wrote =
        fs_.write(reinterpret_cast<const uint8_t*>(&header_), sizeof(header_));
    const bool synced = fs_.sync();
    const uint32_t dt = clk_.monotonic_ms() - t0;
    if (wrote != sizeof(header_) || !synced) {
        fs_.close();
        write_errors_ = sat_u16(static_cast<uint32_t>(write_errors_) + 1u);
        return false;
    }
    max_write_ms_ = sat_u16(dt);
    ride_bytes_written_ += static_cast<uint32_t>(sizeof(header_));

    stage_len_ = 0u;
    recording_ = true;
    header_sealed_ = true;
    last_flush_ms_ = clk_.monotonic_ms();
    return true;
}

bool RideRecorder::ensure_stage_room() noexcept {
    if (stage_len_ + sizeof(TelemetryRecordV2) <= kStageCapacity) {
        return true;
    }
    return flush_stage();
}

bool RideRecorder::flush_stage() noexcept {
    if (stage_len_ == 0u) {
        last_flush_ms_ = clk_.monotonic_ms();
        return true;
    }
    if (!recording_) {
        stage_len_ = 0u;
        return false;
    }
    const uint32_t t0 = clk_.monotonic_ms();
    const size_t wrote = fs_.write(stage_, stage_len_);
    const bool synced = fs_.sync();
    const uint32_t dt = clk_.monotonic_ms() - t0;
    if (dt > max_write_ms_) {
        max_write_ms_ = sat_u16(dt);
    }
    if (wrote != stage_len_ || !synced) {
        write_errors_ = sat_u16(static_cast<uint32_t>(write_errors_) + 1u);
        return false;
    }
    ride_bytes_written_ += static_cast<uint32_t>(stage_len_);
    stage_len_ = 0u;
    last_flush_ms_ = clk_.monotonic_ms();
    {
        const uint64_t total = fs_.total_bytes();
        if (total > 0u && fs_.free_bytes() * 100u < total * 15u) {
            (void)run_storage_gc("/");
        }
    }
    return true;
}

bool RideRecorder::append_block(const uint8_t block[32]) noexcept {
    if (!recording_) {
        return false;
    }
    if (!ensure_stage_room()) {
        return false;
    }
    std::memcpy(stage_ + stage_len_, block, 32u);
    stage_len_ += 32u;
    if (stage_len_ >= kStageCapacity) {
        return flush_stage();
    }
    return true;
}

bool RideRecorder::append_telemetry(const TelemetryRecordV2& rec) noexcept {
    if (!append_block(reinterpret_cast<const uint8_t*>(&rec))) {
        return false;
    }
    return poll_sync();
}

bool RideRecorder::append_diag(const DiagRecordV2& rec) noexcept {
    if (!append_block(reinterpret_cast<const uint8_t*>(&rec))) {
        return false;
    }
    return poll_sync();
}

bool RideRecorder::poll_sync() noexcept {
    if (!recording_) {
        return false;
    }
    if (stage_len_ == 0u) {
        return true;
    }
    const uint32_t now = clk_.monotonic_ms();
    if ((now - last_flush_ms_) >= kFlushIntervalMs) {
        return flush_stage();
    }
    return true;
}

bool RideRecorder::close_ride(int8_t max_temp_c) noexcept {
    if (!recording_) {
        return false;
    }
    if (!flush_stage()) {
        return false;
    }
    header_.max_temp_c =
        (max_temp_c == kTempUncalibrated) ? header_.boot_temp_c : max_temp_c;
    seal_file_header(header_);

    bool ok = fs_.seek(0u);
    if (ok) {
        const size_t wrote =
            fs_.write(reinterpret_cast<const uint8_t*>(&header_), sizeof(header_));
        ok = (wrote == sizeof(header_));
    }
    if (!ok) {
        write_errors_ = sat_u16(static_cast<uint32_t>(write_errors_) + 1u);
    }
    const bool synced = fs_.sync();
    fs_.close();
    recording_ = false;
    stage_len_ = 0u;
    if (!ok || !synced) {
        return false;
    }

    char final_path[kMaxPathLen + 1];
    const size_t plen = std::strlen(path_);
    if (plen <= 5u) {
        return false;
    }
    std::memcpy(final_path, path_, plen - 5u);
    final_path[plen - 5u] = '\0';
    return fs_.rename(path_, final_path);
}

RecoveryStats RideRecorder::recover_orphaned_parts(const char* dir,
                                                   int8_t fallback_max_temp_c) noexcept {
    RecoveryStats stats{0u, 0u, 0u};
    static FileEntry entries[kMaxRecoverEntries];
    NameLister lister(entries, kMaxRecoverEntries);
    if (!fs_.list_dir(dir, lister)) {
        return stats;
    }

    const size_t count = lister.count();
    for (size_t i = 0; i < count; ++i) {
        if (!ends_with(entries[i].name, ".bin.part")) {
            continue;
        }
        char path[96];
        join_path(dir, entries[i].name, path, sizeof(path));

        const size_t file_len = fs_.file_size(path);
        if (file_len < 32u) {
            if (fs_.remove(path)) {
                ++stats.discarded;
            }
            continue;
        }

        bool header_ok = false;
        uint32_t valid_records = 0u;
        if (fs_.open_read(path)) {
            uint8_t buf[32];
            const size_t n = fs_.read(buf, sizeof(buf));
            if (n == sizeof(buf) && verify_block_crc(buf) &&
                std::memcmp(buf, kMagic, 4) == 0 && buf[4] == kSchemaVersion &&
                buf[5] == kRecordSize) {
                header_ok = true;
                for (;;) {
                    const size_t r = fs_.read(buf, sizeof(buf));
                    if (r != sizeof(buf) || !verify_block_crc(buf)) {
                        break;
                    }
                    ++valid_records;
                }
            }
            fs_.close();
        }

        if (!header_ok || valid_records == 0u) {
            if (fs_.remove(path)) {
                ++stats.discarded;
            }
            continue;
        }

        const uint64_t valid_len = 32u + static_cast<uint64_t>(valid_records) * 32u;
        const bool geometry_ok =
            ((valid_len - 32u) % 32u) == 0u &&
            static_cast<uint64_t>(file_len) >= valid_len;
        if (!geometry_ok) {
            if (fs_.remove(path)) {
                ++stats.discarded;
            }
            continue;
        }

        const uint64_t expected = valid_len;
        const bool need_truncate = static_cast<uint64_t>(file_len) > expected;
        if (need_truncate) {
            stats.truncated_bytes += static_cast<uint32_t>(static_cast<uint64_t>(file_len) - expected);
        }

        FileHeaderV2 hdr;
        std::memset(&hdr, 0, sizeof(hdr));

        bool need_patch = false;
        if (fs_.open_read(path)) {
            if (fs_.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) == sizeof(hdr)) {
                if (hdr.max_temp_c == 0 || hdr.max_temp_c == kTempUncalibrated) {
                    if (fallback_max_temp_c != kTempUncalibrated) {
                        hdr.max_temp_c = fallback_max_temp_c;
                        seal_file_header(hdr);
                        need_patch = true;
                    }
                }
            }
            fs_.close();
        }

        if (need_truncate || need_patch) {
            if (fs_.open_read_write(path)) {
                if (need_truncate && expected <= 0xFFFFFFFFu) {
                    (void)fs_.truncate(static_cast<uint32_t>(expected));
                }
                if (need_patch) {
                    (void)fs_.seek(0u);
                    (void)fs_.write(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr));
                }
                (void)fs_.sync();
                fs_.close();
            }
        }

        char final_path[96];
        const size_t plen = std::strlen(path);
        if (plen <= 5u || plen >= sizeof(final_path)) {
            if (fs_.remove(path)) {
                ++stats.discarded;
            }
            continue;
        }
        std::memcpy(final_path, path, plen - 5u);
        final_path[plen - 5u] = '\0';
        if (fs_.rename(path, final_path)) {
            ++stats.promoted;
        } else {
            ++stats.discarded;
        }
    }
    return stats;
}

uint32_t RideRecorder::run_storage_gc(const char* dir) noexcept {
    const uint64_t total = fs_.total_bytes();
    if (total == 0u) {
        return 0u;
    }
    if (fs_.free_bytes() * 100u >= total * 15u) {
        return 0u;
    }

    static FileEntry entries[kMaxRecoverEntries];
    NameLister lister(entries, kMaxRecoverEntries);
    if (!fs_.list_dir(dir, lister)) {
        return 0u;
    }
    insertion_sort_by_key(entries, lister.count());

    uint32_t removed = 0u;
    for (size_t i = 0; i < lister.count(); ++i) {
        if (fs_.free_bytes() * 100u >= total * 15u) {
            break;
        }
        if (!ends_with(entries[i].name, ".synced")) {
            continue;
        }
        char path[96];
        join_path(dir, entries[i].name, path, sizeof(path));
        if (fs_.remove(path)) {
            ++removed;
        }
    }
    return removed;
}

void RideRecorder::reset_interval_metrics() noexcept {
    max_write_ms_ = 0u;
    write_errors_ = 0u;
}

} // namespace amtis