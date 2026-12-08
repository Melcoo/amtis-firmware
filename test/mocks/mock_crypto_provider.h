#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/sync_protocol.h"
#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockCryptoProvider final : public ICryptoProvider {
public:
    MockCryptoProvider() noexcept : seq_(0u) {
        inner_.set_random_source(&MockCryptoProvider::random_hook, this);
    }

    void sha256_init(Sha256State& st) noexcept override { inner_.sha256_init(st); }

    void sha256_update(Sha256State& st, const uint8_t* data, size_t len) noexcept override {
        inner_.sha256_update(st, data, len);
    }

    void sha256_final(Sha256State& st, uint8_t out[32]) noexcept override {
        inner_.sha256_final(st, out);
    }

    bool hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* data, size_t data_len,
                     uint8_t out[32]) noexcept override {
        return inner_.hmac_sha256(key, key_len, data, data_len, out);
    }

    bool random_bytes(uint8_t* dst, size_t len) noexcept override;
    void set_seed(uint64_t seed) noexcept { seq_ = seed; }
    void inject_nonce(const uint8_t* bytes, size_t len) noexcept {
        for (size_t i = 0; i < len; ++i) {
            nonce_queue_.push_back(bytes[i]);
        }
    }
    void clear_injected() noexcept { nonce_queue_.clear(); }

    const SoftwareCryptoProvider& inner() const noexcept { return inner_; }

private:
    static bool random_hook(void* ctx, uint8_t* dst, size_t len) noexcept;

    SoftwareCryptoProvider inner_;
    uint64_t seq_;
    std::vector<uint8_t> nonce_queue_;
};

inline bool MockCryptoProvider::random_hook(void* ctx, uint8_t* dst, size_t len) noexcept {
    MockCryptoProvider* self = static_cast<MockCryptoProvider*>(ctx);
    if (self == nullptr || dst == nullptr) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!self->nonce_queue_.empty()) {
            dst[i] = self->nonce_queue_.front();
            self->nonce_queue_.erase(self->nonce_queue_.begin());
        } else {
            const uint64_t mixed = self->seq_ * 6364136223846793005ULL + 1442695040888963407ULL;
            dst[i] = static_cast<uint8_t>((mixed >> 56) & 0xFFu);
            self->seq_ += 1u;
        }
    }
    return true;
}

inline bool MockCryptoProvider::random_bytes(uint8_t* dst, size_t len) noexcept {
    return inner_.random_bytes(dst, len);
}

} // namespace test
} // namespace amtis