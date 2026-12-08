#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockNvsStore final : public INvsStore {
public:
    bool begin() noexcept override {
        begun_ = true;
        return true;
    }

    bool get_u32(const char* key, uint32_t& out) noexcept override {
        if (key == nullptr) {
            return false;
        }
        const auto it = u32_.find(std::string(key));
        if (it == u32_.end()) {
            return false;
        }
        out = it->second;
        return true;
    }

    bool set_u32(const char* key, uint32_t value) noexcept override {
        if (key == nullptr) {
            return false;
        }
        u32_[std::string(key)] = value;
        return true;
    }

    bool get_blob(const char* key, uint8_t* out, size_t cap, size_t& out_len) noexcept override {
        if (key == nullptr || out == nullptr) {
            return false;
        }
        const auto it = blobs_.find(std::string(key));
        if (it == blobs_.end() || it->second.size() > cap) {
            return false;
        }
        for (size_t i = 0; i < it->second.size(); ++i) {
            out[i] = it->second[i];
        }
        out_len = it->second.size();
        return true;
    }

    bool set_blob(const char* key, const uint8_t* data, size_t len) noexcept override {
        if (key == nullptr || (data == nullptr && len != 0u)) {
            return false;
        }
        std::vector<uint8_t> value;
        value.reserve(len);
        for (size_t i = 0; i < len; ++i) {
            value.push_back(data[i]);
        }
        blobs_[std::string(key)] = value;
        return true;
    }

    bool commit() noexcept override {
        ++commit_count_;
        return !fail_commit_;
    }

    void fail_commit(bool fail) noexcept { fail_commit_ = fail; }
    void erase(const char* key) noexcept {
        if (key == nullptr) {
            return;
        }
        u32_.erase(std::string(key));
        blobs_.erase(std::string(key));
    }
    bool has_key(const char* key) const noexcept {
        if (key == nullptr) {
            return false;
        }
        const std::string k(key);
        return u32_.find(k) != u32_.end() || blobs_.find(k) != blobs_.end();
    }

    uint32_t commit_count() const noexcept { return commit_count_; }
    bool begun() const noexcept { return begun_; }
    const std::map<std::string, uint32_t>& u32_map() const noexcept { return u32_; }
    const std::map<std::string, std::vector<uint8_t>>& blob_map() const noexcept { return blobs_; }

private:
    bool begun_ = false;
    bool fail_commit_ = false;
    uint32_t commit_count_ = 0u;
    std::map<std::string, uint32_t> u32_;
    std::map<std::string, std::vector<uint8_t>> blobs_;
};

} // namespace test
} // namespace amtis