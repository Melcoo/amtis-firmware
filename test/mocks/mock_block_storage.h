#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockBlockStorage final : public IBlockStorage {
public:
    struct File {
        std::vector<uint8_t> data;
        bool synced = false;
    };

    enum class Mode : uint8_t { NONE, APPEND, READ, READ_WRITE };

    MockBlockStorage() noexcept = default;

    bool begin() noexcept override {
        begun_ = true;
        return true;
    }

    bool open_append(const char* path) noexcept override {
        return open_impl(path, Mode::APPEND);
    }

    bool open_read(const char* path) noexcept override {
        return open_impl(path, Mode::READ);
    }

    bool open_read_write(const char* path) noexcept override {
        return open_impl(path, Mode::READ_WRITE);
    }

    bool seek(uint32_t offset) noexcept override {
        if (!opened_) {
            return false;
        }
        File* f = current_file();
        if (f == nullptr || static_cast<size_t>(offset) > f->data.size()) {
            return false;
        }
        pos_ = static_cast<size_t>(offset);
        return true;
    }

    size_t write(const uint8_t* data, size_t len) noexcept override {
        if (!opened_ || data == nullptr || (mode_ != Mode::APPEND && mode_ != Mode::READ_WRITE)) {
            return 0u;
        }
        if (fail_next_write_ || fail_after_bytes_ == 0u) {
            fail_next_write_ = false;
            ++injected_write_failures_;
            return 0u;
        }
        File* f = current_file();
        if (f == nullptr) {
            return 0u;
        }
        size_t allowed = len;
        if (fail_after_bytes_ < allowed) {
            allowed = fail_after_bytes_;
        }
        if (quota_enabled_) {
            const uint64_t used = used_bytes() - static_cast<uint64_t>(f->data.size());
            const uint64_t capacity = total_bytes_quota_ > used ? total_bytes_quota_ - used : 0u;
            if (capacity < static_cast<uint64_t>(allowed)) {
                allowed = static_cast<size_t>(capacity);
            }
        }
        if (allowed == 0u) {
            return 0u;
        }
        if (mode_ == Mode::APPEND) {
            pos_ = f->data.size();
        }
        if (pos_ + allowed > f->data.size()) {
            f->data.resize(pos_ + allowed, 0u);
        }
        for (size_t i = 0; i < allowed; ++i) {
            f->data[pos_ + i] = data[i];
        }
        pos_ += allowed;
        f->synced = false;
        total_write_latency_ms_ += write_latency_ms_;
        ++write_calls_;
        if (fail_after_bytes_ <= allowed) {
            fail_after_bytes_ = 0u;
        } else {
            fail_after_bytes_ -= allowed;
        }
        return allowed;
    }

    size_t read(uint8_t* dst, size_t len) noexcept override {
        if (!opened_ || dst == nullptr || mode_ == Mode::APPEND) {
            return 0u;
        }
        File* f = current_file();
        if (f == nullptr || pos_ >= f->data.size()) {
            return 0u;
        }
        size_t allowed = len;
        const size_t avail = f->data.size() - pos_;
        if (avail < allowed) {
            allowed = avail;
        }
        for (size_t i = 0; i < allowed; ++i) {
            dst[i] = f->data[pos_ + i];
        }
        pos_ += allowed;
        return allowed;
    }

    bool truncate(uint32_t size) noexcept override {
        if (!opened_ || mode_ == Mode::READ) {
            return false;
        }
        File* f = current_file();
        if (f == nullptr || static_cast<size_t>(size) > f->data.size()) {
            return false;
        }
        f->data.resize(static_cast<size_t>(size));
        f->synced = false;
        if (pos_ > f->data.size()) {
            pos_ = f->data.size();
        }
        return true;
    }

    bool sync() noexcept override {
        if (!opened_) {
            return false;
        }
        if (fail_sync_) {
            fail_sync_ = false;
            return false;
        }
        File* f = current_file();
        if (f == nullptr) {
            return false;
        }
        f->synced = true;
        ++sync_calls_;
        return true;
    }

    void close() noexcept override {
        opened_ = false;
        mode_ = Mode::NONE;
        path_.clear();
        pos_ = 0u;
    }

    bool exists(const char* path) noexcept override {
        if (path == nullptr) {
            return false;
        }
        return files_.find(std::string(path)) != files_.end();
    }

    bool rename(const char* from, const char* to) noexcept override {
        if (from == nullptr || to == nullptr) {
            return false;
        }
        const auto it = files_.find(std::string(from));
        if (it == files_.end()) {
            return false;
        }
        if (opened_ && path_ == from) {
            close();
        }
        files_[std::string(to)] = it->second;
        files_.erase(it);
        return true;
    }

    bool remove(const char* path) noexcept override {
        if (path == nullptr) {
            return false;
        }
        if (opened_ && path_ == path) {
            close();
        }
        return files_.erase(std::string(path)) > 0u;
    }

    size_t file_size(const char* path) noexcept override {
        if (path == nullptr) {
            return 0u;
        }
        const auto it = files_.find(std::string(path));
        if (it == files_.end()) {
            return 0u;
        }
        return it->second.data.size();
    }

    bool list_dir(const char* dir, IFileVisitor& visitor) noexcept override {
        const std::string prefix = (dir == nullptr) ? std::string() : std::string(dir) + "/";
        for (const auto& entry : files_) {
            if (!prefix.empty() && entry.first.compare(0u, prefix.size(), prefix) != 0) {
                continue;
            }
            if (!visitor.visit(entry.first.c_str(), entry.second.data.size())) {
                return false;
            }
        }
        return true;
    }

    uint64_t free_bytes() noexcept override {
        if (!quota_enabled_ || total_bytes_quota_ == 0u) {
            return free_bytes_quota_;
        }
        const uint64_t used = used_bytes();
        return total_bytes_quota_ > used ? total_bytes_quota_ - used : 0u;
    }

    uint64_t total_bytes() noexcept override {
        return quota_enabled_ ? total_bytes_quota_ : 0u;
    }

    void inject_write_failure(size_t after_bytes) noexcept { fail_after_bytes_ = after_bytes; }
    void fail_next_write() noexcept { fail_next_write_ = true; }
    void fail_next_sync() noexcept { fail_sync_ = true; }
    void set_write_latency_ms(uint32_t latency_ms) noexcept { write_latency_ms_ = latency_ms; }
    void set_quota(uint64_t free_bytes_value, uint64_t total_bytes_value) noexcept {
        quota_enabled_ = true;
        free_bytes_quota_ = free_bytes_value;
        total_bytes_quota_ = total_bytes_value;
    }
    void clear_files() noexcept {
        close();
        files_.clear();
    }

    uint32_t write_calls() const noexcept { return write_calls_; }
    uint32_t sync_calls() const noexcept { return sync_calls_; }
    uint32_t injected_write_failures() const noexcept { return injected_write_failures_; }
    uint64_t total_write_latency_ms() const noexcept { return total_write_latency_ms_; }
    const std::map<std::string, File>& files() const noexcept { return files_; }
    bool opened() const noexcept { return opened_; }
    Mode mode() const noexcept { return mode_; }

private:
    bool open_impl(const char* path, Mode mode) noexcept {
        close();
        if (path == nullptr) {
            return false;
        }
        const std::string key(path);
        auto it = files_.find(key);
        if (it == files_.end()) {
            if (mode == Mode::READ) {
                return false;
            }
            it = files_.emplace(key, File{}).first;
        }
        path_ = key;
        mode_ = mode;
        opened_ = true;
        pos_ = (mode == Mode::APPEND) ? it->second.data.size() : 0u;
        return true;
    }

    File* current_file() noexcept {
        const auto it = files_.find(path_);
        return (it == files_.end()) ? nullptr : &it->second;
    }

    uint64_t used_bytes() const noexcept {
        uint64_t used = 0u;
        for (const auto& entry : files_) {
            used += static_cast<uint64_t>(entry.second.data.size());
        }
        return used;
    }

    std::map<std::string, File> files_;
    bool begun_ = false;
    bool opened_ = false;
    Mode mode_ = Mode::NONE;
    std::string path_;
    size_t pos_ = 0u;
    bool quota_enabled_ = false;
    bool fail_sync_ = false;
    bool fail_next_write_ = false;
    size_t fail_after_bytes_ = static_cast<size_t>(-1);
    uint32_t write_latency_ms_ = 0u;
    uint64_t free_bytes_quota_ = 0u;
    uint64_t total_bytes_quota_ = 0u;
    uint32_t write_calls_ = 0u;
    uint32_t sync_calls_ = 0u;
    uint32_t injected_write_failures_ = 0u;
    uint64_t total_write_latency_ms_ = 0u;
};

} // namespace test
} // namespace amtis