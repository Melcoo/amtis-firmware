#include <unity.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "core/ride_recorder.h"
#include "hal/hal_interfaces.h"
#include "telemetry_pack.h"
#include "telemetry_types.h"

#include "mocks/mock_block_storage.h"
#include "mocks/mock_clock.h"

namespace {

using amtis::test::MockBlockStorage;
using amtis::test::MockClock;

constexpr uint8_t kMac[6] = {0x90u, 0xDAu, 0x72u, 0x4Au, 0xE3u, 0x10u};

const uint8_t kHeaderRaw[32] = {
    0x41u, 0x4Du, 0x54u, 0x53u, 0x02u, 0x20u, 0x90u, 0xDAu,
    0x72u, 0x4Au, 0xE3u, 0x10u, 0x07u, 0x00u, 0x00u, 0x00u,
    0x00u, 0xA8u, 0xDAu, 0x76u, 0x9Bu, 0x01u, 0x00u, 0x00u,
    0xD6u, 0xF4u, 0x78u, 0xE5u, 0x22u, 0x00u, 0x5Du, 0x52u,
};

class TestStorage final : public amtis::IBlockStorage {
public:
    bool begin() noexcept override { return base_.begin(); }

    bool open_append(const char* path) noexcept override {
        path_ = (path == nullptr) ? std::string() : std::string(path);
        mode_ = Mode::APPEND;
        return base_.open_append(path);
    }

    bool open_read(const char* path) noexcept override {
        path_ = (path == nullptr) ? std::string() : std::string(path);
        mode_ = Mode::READ;
        return base_.open_read(path);
    }

    bool open_read_write(const char* path) noexcept override {
        path_ = (path == nullptr) ? std::string() : std::string(path);
        mode_ = Mode::READ_WRITE;
        return base_.open_read_write(path);
    }

    bool seek(uint32_t offset) noexcept override {
        if (mode_ == Mode::APPEND) {
            base_.close();
            if (!base_.open_read_write(path_.c_str())) {
                mode_ = Mode::NONE;
                return false;
            }
            mode_ = Mode::READ_WRITE;
        }
        return base_.seek(offset);
    }

    size_t write(const uint8_t* data, size_t len) noexcept override {
        return base_.write(data, len);
    }

    size_t read(uint8_t* dst, size_t len) noexcept override { return base_.read(dst, len); }
    bool truncate(uint32_t size) noexcept override { return base_.truncate(size); }
    bool sync() noexcept override { return base_.sync(); }

    void close() noexcept override {
        base_.close();
        mode_ = Mode::NONE;
    }

    bool exists(const char* path) noexcept override { return base_.exists(path); }
    bool rename(const char* from, const char* to) noexcept override {
        return base_.rename(from, to);
    }
    bool remove(const char* path) noexcept override { return base_.remove(path); }
    size_t file_size(const char* path) noexcept override { return base_.file_size(path); }
    bool list_dir(const char* dir, amtis::IFileVisitor& visitor) noexcept override {
        return base_.list_dir(dir, visitor);
    }
    uint64_t free_bytes() noexcept override { return base_.free_bytes(); }
    uint64_t total_bytes() noexcept override { return base_.total_bytes(); }
    const std::map<std::string, MockBlockStorage::File>& files() const noexcept {
        return base_.files();
    }

    void set_quota(uint64_t free_bytes, uint64_t total_bytes) noexcept {
        base_.set_quota(free_bytes, total_bytes);
    }
    void fail_next_write() noexcept { base_.fail_next_write(); }
    void fail_next_sync() noexcept { base_.fail_next_sync(); }

private:
    enum class Mode : uint8_t { NONE, APPEND, READ, READ_WRITE };

    MockBlockStorage base_;
    std::string path_;
    Mode mode_ = Mode::NONE;
};

class TickingClock final : public amtis::IClock {
public:
    explicit TickingClock(uint32_t step_ms) noexcept : step_ms_(step_ms) {}

    uint32_t monotonic_ms() noexcept override {
        const uint32_t value = now_ms_;
        now_ms_ += step_ms_;
        return value;
    }

    uint64_t monotonic_us() noexcept override {
        return static_cast<uint64_t>(monotonic_ms()) * 1000u;
    }

    uint64_t wall_unix_ms() noexcept override { return 1767225600000ULL; }

    bool set_wall_unix_ms(uint64_t unix_ms) noexcept override {
        (void)unix_ms;
        return true;
    }

private:
    uint32_t step_ms_;
    uint32_t now_ms_ = 0u;
};

amtis::FileHeaderV2 make_header(uint32_t boot_count, uint64_t start_unix_ms,
                                int8_t boot_temp_c) {
    amtis::FileHeaderV2 h{};
    std::memcpy(h.magic, amtis::kMagic, 4);
    h.schema_ver = amtis::kSchemaVersion;
    h.record_size = amtis::kRecordSize;
    std::memcpy(h.device_mac, kMac, 6);
    h.boot_count = boot_count;
    h.start_unix_ms = start_unix_ms;
    h.fw_git_hash = 3849909462u;
    h.boot_temp_c = boot_temp_c;
    h.max_temp_c = 0;
    amtis::seal_file_header(h);
    return h;
}

amtis::TelemetryRecordV2 make_telemetry(uint64_t seq) {
    amtis::TelemetryRecordV2 r{};
    r.unix_ms = 1767225600000ULL + seq;
    r.lat_e7 = 457489000;
    r.lon_e7 = 212087000;
    r.alt_mm = 85000;
    r.speed_cms = static_cast<uint16_t>(seq & 0xFFFFULL);
    r.heading_cdeg = 9000u;
    r.hacc_cm = 150u;
    r.pdop_c = 123u;
    r.fix_flags = 0x1Du;
    r.sats = 12u;
    amtis::seal_telemetry_record(r);
    return r;
}

amtis::DiagRecordV2 make_diag(uint64_t seq) {
    amtis::DiagRecordV2 d{};
    d.unix_ms = 1767225600000ULL + seq;
    d.mcu_temp_c = 42;
    d.reset_reason = 1u;
    d.free_sram_kb = 200u;
    d.rb_high_water = 512u;
    d.storage_max_write_ms = 12u;
    d.uart_rx_drops = 0u;
    d.storage_write_errors = 0u;
    d.uptime_sec = 120u;
    d.housing_temp_c = 35;
    d.record_type = 0u;
    amtis::seal_diag_record(d);
    return d;
}

void append_block(std::vector<uint8_t>& out, const void* block) {
    const uint8_t* bytes = static_cast<const uint8_t*>(block);
    out.insert(out.end(), bytes, bytes + 32u);
}

bool write_bytes(amtis::IBlockStorage& fs, const char* path, const uint8_t* data,
                 size_t len) {
    if (!fs.open_append(path)) {
        return false;
    }
    size_t written = 0u;
    if (len != 0u) {
        written = fs.write(data, len);
    }
    const bool ok = (written == len) && fs.sync();
    fs.close();
    return ok;
}

bool write_vector(amtis::IBlockStorage& fs, const char* path,
                  const std::vector<uint8_t>& bytes) {
    return write_bytes(fs, path, bytes.data(), bytes.size());
}

bool read_prefix(amtis::IBlockStorage& fs, const char* path, uint8_t* out, size_t len) {
    if (!fs.open_read(path)) {
        return false;
    }
    const size_t got = fs.read(out, len);
    fs.close();
    return got == len;
}

std::vector<uint8_t> make_part(const amtis::FileHeaderV2& header,
                               const std::vector<amtis::TelemetryRecordV2>& telemetry,
                               const std::vector<amtis::DiagRecordV2>& diag,
                               const std::vector<uint8_t>& tail) {
    std::vector<uint8_t> bytes;
    bytes.reserve(32u + (telemetry.size() + diag.size()) * 32u + tail.size());
    append_block(bytes, &header);
    for (const amtis::TelemetryRecordV2& r : telemetry) {
        append_block(bytes, &r);
    }
    for (const amtis::DiagRecordV2& d : diag) {
        append_block(bytes, &d);
    }
    bytes.insert(bytes.end(), tail.begin(), tail.end());
    return bytes;
}

void test_start_ride_header_and_sector_flush() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    TEST_ASSERT_TRUE(rec.start_ride(kMac, 7u, 1767225600000ULL, 3849909462u, 34));
    TEST_ASSERT_TRUE(rec.is_recording());
    TEST_ASSERT_EQUAL_STRING("RID_7_1767225600000.bin.part", rec.active_path());
    TEST_ASSERT_EQUAL_UINT32(32u, fs.file_size(rec.active_path()));
    const auto& opened = fs.files().at("RID_7_1767225600000.bin.part");
    TEST_ASSERT_EQUAL_UINT32(32u, opened.data.size());
    TEST_ASSERT_EQUAL_MEMORY(kHeaderRaw, opened.data.data(), 32u);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(opened.data.data()));

    for (uint32_t i = 0u; i < 127u; ++i) {
        const amtis::TelemetryRecordV2 r = make_telemetry(i);
        TEST_ASSERT_TRUE(rec.append_telemetry(r));
    }
    TEST_ASSERT_EQUAL_UINT32(32u, fs.file_size(rec.active_path()));

    const amtis::TelemetryRecordV2 r127 = make_telemetry(127u);
    TEST_ASSERT_TRUE(rec.append_telemetry(r127));
    TEST_ASSERT_EQUAL_UINT32(32u + amtis::RideRecorder::kStageCapacity,
                             fs.file_size(rec.active_path()));

    const amtis::TelemetryRecordV2 r128 = make_telemetry(128u);
    TEST_ASSERT_TRUE(rec.append_telemetry(r128));
    TEST_ASSERT_EQUAL_UINT32(32u + amtis::RideRecorder::kStageCapacity,
                             fs.file_size(rec.active_path()));

    TEST_ASSERT_TRUE(rec.close_ride(34));
    TEST_ASSERT_EQUAL_UINT32(32u + amtis::RideRecorder::kStageCapacity + 32u,
                             fs.file_size("RID_7_1767225600000.bin"));

    uint8_t header[32];
    TEST_ASSERT_TRUE(read_prefix(fs, "RID_7_1767225600000.bin", header, 32u));
    TEST_ASSERT_TRUE(amtis::verify_block_crc(header));
    amtis::FileHeaderV2 closed{};
    std::memcpy(&closed, header, sizeof(closed));
    TEST_ASSERT_EQUAL_INT8(34, closed.boot_temp_c);
    TEST_ASSERT_EQUAL_INT8(34, closed.max_temp_c);
}

void test_sync_cadence_5000ms_and_close_rename() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    TEST_ASSERT_TRUE(rec.start_ride(kMac, 8u, 1767225601000ULL, 0x12345678u, 30));
    TEST_ASSERT_TRUE(rec.append_telemetry(make_telemetry(0u)));
    TEST_ASSERT_EQUAL_UINT32(32u, fs.file_size(rec.active_path()));

    clk.advance_ms(4999u);
    TEST_ASSERT_TRUE(rec.poll_sync());
    TEST_ASSERT_EQUAL_UINT32(32u, fs.file_size(rec.active_path()));

    clk.advance_ms(1u);
    TEST_ASSERT_TRUE(rec.poll_sync());
    TEST_ASSERT_EQUAL_UINT32(64u, fs.file_size(rec.active_path()));

    TEST_ASSERT_TRUE(rec.append_telemetry(make_telemetry(1u)));
    TEST_ASSERT_TRUE(rec.close_ride(45));
    TEST_ASSERT_FALSE(rec.is_recording());
    TEST_ASSERT_NULL(rec.active_path());

    TEST_ASSERT_FALSE(fs.exists("RID_8_1767225601000.bin.part"));
    TEST_ASSERT_TRUE(fs.exists("RID_8_1767225601000.bin"));
    TEST_ASSERT_EQUAL_UINT32(96u, fs.file_size("RID_8_1767225601000.bin"));

    uint8_t header[32];
    TEST_ASSERT_TRUE(read_prefix(fs, "RID_8_1767225601000.bin", header, 32u));
    TEST_ASSERT_TRUE(amtis::verify_block_crc(header));
    amtis::FileHeaderV2 h{};
    std::memcpy(&h, header, 32u);
    TEST_ASSERT_EQUAL_INT8(45, h.max_temp_c);
    TEST_ASSERT_EQUAL_INT8(30, h.boot_temp_c);
}

void test_close_ride_uncalibrated_keeps_boot_temp() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    TEST_ASSERT_TRUE(rec.start_ride(kMac, 9u, 1767225602000ULL, 0x0u, 34));
    TEST_ASSERT_TRUE(rec.append_telemetry(make_telemetry(0u)));
    TEST_ASSERT_TRUE(rec.close_ride(amtis::kTempUncalibrated));

    amtis::FileHeaderV2 h{};
    TEST_ASSERT_TRUE(read_prefix(fs, "RID_9_1767225602000.bin",
                                 reinterpret_cast<uint8_t*>(&h), 32u));
    TEST_ASSERT_EQUAL_INT8(34, h.max_temp_c);
    TEST_ASSERT_TRUE(amtis::verify_block_crc(reinterpret_cast<const uint8_t*>(&h)));
}

void test_write_latency_and_error_counters() {
    TestStorage fs;
    TickingClock clk(3u);
    amtis::RideRecorder rec(fs, clk);

    TEST_ASSERT_TRUE(rec.start_ride(kMac, 10u, 1767225603000ULL, 0x0u, 20));
    TEST_ASSERT_EQUAL_UINT16(3u, rec.max_write_ms());
    TEST_ASSERT_EQUAL_UINT16(0u, rec.write_errors());

    fs.fail_next_write();
    for (uint32_t i = 0u; i < 128u; ++i) {
        const amtis::TelemetryRecordV2 r = make_telemetry(i);
        const bool appended = rec.append_telemetry(r);
        if (i + 1u == 128u) {
            TEST_ASSERT_FALSE(appended);
        }
    }
    TEST_ASSERT_EQUAL_UINT16(1u, rec.write_errors());

    const amtis::TelemetryRecordV2 recovery = make_telemetry(200u);
    TEST_ASSERT_TRUE(rec.append_telemetry(recovery));
    TEST_ASSERT_EQUAL_UINT16(1u, rec.write_errors());

    rec.reset_interval_metrics();
    TEST_ASSERT_EQUAL_UINT16(0u, rec.max_write_ms());
    TEST_ASSERT_EQUAL_UINT16(0u, rec.write_errors());
}

void test_start_ride_write_failure_counted() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    fs.fail_next_sync();
    TEST_ASSERT_FALSE(rec.start_ride(kMac, 11u, 1767225604000ULL, 0x0u, 20));
    TEST_ASSERT_FALSE(rec.is_recording());
    TEST_ASSERT_EQUAL_UINT16(1u, rec.write_errors());
}

void test_recovery_truncates_partial_tail() {
    const size_t tails[] = {1u, 15u, 31u};
    for (size_t t = 0u; t < 3u; ++t) {
        TestStorage fs;
        MockClock clk;
        amtis::RideRecorder rec(fs, clk);

        const size_t tail_len = tails[t];
        std::vector<uint8_t> tail(tail_len, 0xAAu);
        const std::vector<amtis::TelemetryRecordV2> telemetry = {make_telemetry(1u),
                                                                 make_telemetry(2u)};
        const std::vector<uint8_t> bytes =
            make_part(make_header(12u, 5000ULL, 20), telemetry,
                      std::vector<amtis::DiagRecordV2>(), tail);
        TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_12_5000.bin.part", bytes));

        const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 55);
        TEST_ASSERT_EQUAL_UINT32(1u, stats.promoted);
        TEST_ASSERT_EQUAL_UINT32(0u, stats.discarded);
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(tail_len), stats.truncated_bytes);
        TEST_ASSERT_FALSE(fs.exists("rides/RID_12_5000.bin.part"));
        TEST_ASSERT_EQUAL_UINT32(32u + 2u * 32u, fs.file_size("rides/RID_12_5000.bin"));

        amtis::FileHeaderV2 h{};
        TEST_ASSERT_TRUE(read_prefix(fs, "rides/RID_12_5000.bin",
                                     reinterpret_cast<uint8_t*>(&h), 32u));
        TEST_ASSERT_EQUAL_INT8(55, h.max_temp_c);
        TEST_ASSERT_TRUE(amtis::verify_block_crc(reinterpret_cast<const uint8_t*>(&h)));
    }
}

void test_recovery_mid_file_crc_corruption() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    amtis::TelemetryRecordV2 bad = make_telemetry(2u);
    reinterpret_cast<uint8_t*>(&bad)[10] ^= 0xFFu;

    std::vector<uint8_t> bytes;
    const amtis::FileHeaderV2 header = make_header(13u, 6000ULL, 21);
    const amtis::TelemetryRecordV2 first = make_telemetry(1u);
    const amtis::TelemetryRecordV2 third = make_telemetry(3u);
    append_block(bytes, &header);
    append_block(bytes, &first);
    append_block(bytes, &bad);
    append_block(bytes, &third);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_13_6000.bin.part", bytes));

    const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 60);
    TEST_ASSERT_EQUAL_UINT32(1u, stats.promoted);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.discarded);
    TEST_ASSERT_EQUAL_UINT32(64u, stats.truncated_bytes);
    TEST_ASSERT_EQUAL_UINT32(64u, fs.file_size("rides/RID_13_6000.bin"));

    uint8_t block[32];
    TEST_ASSERT_TRUE(read_prefix(fs, "rides/RID_13_6000.bin", block, 32u));
    TEST_ASSERT_TRUE(amtis::verify_block_crc(block));
    const amtis::FileHeaderV2 patched = [&]() {
        amtis::FileHeaderV2 tmp{};
        std::memcpy(&tmp, block, 32u);
        return tmp;
    }();
    TEST_ASSERT_EQUAL_INT8(60, patched.max_temp_c);
}

void test_recovery_discards_invalid_parts() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    TEST_ASSERT_TRUE(write_bytes(fs, "rides/RID_20_1.bin.part", nullptr, 0u));

    std::vector<uint8_t> short_part;
    const amtis::FileHeaderV2 short_header = make_header(21u, 2ULL, 20);
    append_block(short_part, &short_header);
    short_part.resize(40u, 0x00u);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_21_2.bin.part", short_part));

    std::vector<uint8_t> corrupt_header;
    amtis::FileHeaderV2 bad_header = make_header(22u, 3ULL, 20);
    reinterpret_cast<uint8_t*>(&bad_header)[10] ^= 0x5Au;
    const amtis::TelemetryRecordV2 rec1 = make_telemetry(1u);
    append_block(corrupt_header, &bad_header);
    append_block(corrupt_header, &rec1);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_22_3.bin.part", corrupt_header));

    const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 50);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.promoted);
    TEST_ASSERT_EQUAL_UINT32(3u, stats.discarded);
    TEST_ASSERT_FALSE(fs.exists("rides/RID_20_1.bin.part"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_21_2.bin.part"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_22_3.bin.part"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_20_1.bin"));
}

void test_recovery_discards_short_and_header_only_parts() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    const char* paths[] = {
        "rides/RID_30_100.bin.part",
        "rides/RID_31_200.bin.part",
        "rides/RID_32_300.bin.part",
        "rides/RID_33_400.bin.part",
    };
    const size_t sizes[] = {0u, 1u, 15u, 31u};
    for (size_t i = 0u; i < 4u; ++i) {
        std::vector<uint8_t> bytes(sizes[i], 0x7Fu);
        TEST_ASSERT_TRUE(write_vector(fs, paths[i], bytes));
    }

    std::vector<uint8_t> header_only;
    const amtis::FileHeaderV2 header = make_header(34u, 500ULL, 20);
    append_block(header_only, &header);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_34_500.bin.part", header_only));

    const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 55);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.promoted);
    TEST_ASSERT_EQUAL_UINT32(5u, stats.discarded);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.truncated_bytes);

    for (size_t i = 0u; i < 4u; ++i) {
        TEST_ASSERT_FALSE(fs.exists(paths[i]));
    }
    TEST_ASSERT_FALSE(fs.exists("rides/RID_34_500.bin.part"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_30_100.bin"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_34_500.bin"));
}

void test_recovery_mixed_telemetry_and_diag() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    const std::vector<amtis::TelemetryRecordV2> telemetry = {make_telemetry(1u),
                                                             make_telemetry(3u)};
    const std::vector<amtis::DiagRecordV2> diag = {make_diag(2u)};
    const std::vector<uint8_t> bytes =
        make_part(make_header(23u, 7000ULL, 22), telemetry, diag,
                  std::vector<uint8_t>());
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_23_7000.bin.part", bytes));

    const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 44);
    TEST_ASSERT_EQUAL_UINT32(1u, stats.promoted);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.discarded);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.truncated_bytes);
    TEST_ASSERT_EQUAL_UINT32(128u, fs.file_size("rides/RID_23_7000.bin"));

    uint8_t blocks[4][32];
    TEST_ASSERT_TRUE(read_prefix(fs, "rides/RID_23_7000.bin", &blocks[0][0], 128u));
    for (size_t i = 0u; i < 4u; ++i) {
        TEST_ASSERT_TRUE(amtis::verify_block_crc(blocks[i]));
    }
    TEST_ASSERT_FALSE(amtis::is_diag_block(blocks[0]));
    TEST_ASSERT_FALSE(amtis::is_diag_block(blocks[1]));
    TEST_ASSERT_FALSE(amtis::is_diag_block(blocks[2]));
    TEST_ASSERT_TRUE(amtis::is_diag_block(blocks[3]));
}

void test_recovery_leaves_completed_files_untouched() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    std::vector<uint8_t> completed(80u, 0x5Cu);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_1_100.bin", completed));
    std::vector<uint8_t> synced(48u, 0x33u);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_2_200.bin.synced", synced));

    const amtis::RecoveryStats stats = rec.recover_orphaned_parts("rides", 50);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.promoted);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.discarded);
    TEST_ASSERT_EQUAL_UINT32(0u, stats.truncated_bytes);
    TEST_ASSERT_EQUAL_UINT32(80u, fs.file_size("rides/RID_1_100.bin"));
    TEST_ASSERT_EQUAL_UINT32(48u, fs.file_size("rides/RID_2_200.bin.synced"));

    uint8_t data[80];
    TEST_ASSERT_TRUE(read_prefix(fs, "rides/RID_1_100.bin", data, 80u));
    for (size_t i = 0u; i < 80u; ++i) {
        TEST_ASSERT_EQUAL_HEX8(0x5Cu, data[i]);
    }
}

void test_gc_removes_oldest_synced_only() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    std::vector<uint8_t> oldest(200u, 0x01u);
    std::vector<uint8_t> newer(300u, 0x02u);
    std::vector<uint8_t> part(200u, 0x03u);
    std::vector<uint8_t> bin(200u, 0x04u);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_1_100.bin.synced", oldest));
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_2_200.bin.synced", newer));
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_3_300.bin.part", part));
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_4_400.bin", bin));
    fs.set_quota(100u, 1000u);

    TEST_ASSERT_EQUAL_UINT32(1u, rec.run_storage_gc("rides"));
    TEST_ASSERT_FALSE(fs.exists("rides/RID_1_100.bin.synced"));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_2_200.bin.synced"));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_3_300.bin.part"));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_4_400.bin"));
    TEST_ASSERT_EQUAL_UINT32(300u, fs.file_size("rides/RID_2_200.bin.synced"));
    TEST_ASSERT_EQUAL_UINT32(200u, fs.file_size("rides/RID_3_300.bin.part"));
    TEST_ASSERT_EQUAL_UINT32(200u, fs.file_size("rides/RID_4_400.bin"));
}

void test_gc_noop_when_space_sufficient_or_unknown() {
    TestStorage fs;
    MockClock clk;
    amtis::RideRecorder rec(fs, clk);

    std::vector<uint8_t> synced(500u, 0x01u);
    TEST_ASSERT_TRUE(write_vector(fs, "rides/RID_1_100.bin.synced", synced));
    TEST_ASSERT_EQUAL_UINT32(0u, rec.run_storage_gc("rides"));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_1_100.bin.synced"));

    fs.set_quota(500u, 1000u);
    TEST_ASSERT_EQUAL_UINT32(0u, rec.run_storage_gc("rides"));
    TEST_ASSERT_TRUE(fs.exists("rides/RID_1_100.bin.synced"));
}

} // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_start_ride_header_and_sector_flush);
    RUN_TEST(test_sync_cadence_5000ms_and_close_rename);
    RUN_TEST(test_close_ride_uncalibrated_keeps_boot_temp);
    RUN_TEST(test_write_latency_and_error_counters);
    RUN_TEST(test_start_ride_write_failure_counted);
    RUN_TEST(test_recovery_truncates_partial_tail);
    RUN_TEST(test_recovery_mid_file_crc_corruption);
    RUN_TEST(test_recovery_discards_invalid_parts);
    RUN_TEST(test_recovery_discards_short_and_header_only_parts);
    RUN_TEST(test_recovery_mixed_telemetry_and_diag);
    RUN_TEST(test_recovery_leaves_completed_files_untouched);
    RUN_TEST(test_gc_removes_oldest_synced_only);
    RUN_TEST(test_gc_noop_when_space_sufficient_or_unknown);
    return UNITY_END();
}