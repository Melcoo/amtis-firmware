#pragma once

#include <cstddef>
#include <cstdint>

#include "core/diagnostics.h"
#include "hal/hal_interfaces.h"

namespace amtis {

inline constexpr size_t kUploadMaxBytes = 52428800u;
inline constexpr size_t kHealthJsonCap = 16384u;
inline constexpr size_t kNonceBytes = 16u;
inline constexpr size_t kSha256Bytes = 32u;

struct UploadConfig {
    const char* base_url;
    const char* root_ca_pem;
    uint8_t device_key[32];
    uint8_t device_mac[6];
    uint32_t timeout_ms;
    char device_id[18];
};

class SoftwareCryptoProvider final : public ICryptoProvider {
public:
    using RandomBytesFn = bool (*)(void* ctx, uint8_t* dst, size_t len) noexcept;

    SoftwareCryptoProvider() noexcept;
    explicit SoftwareCryptoProvider(RandomBytesFn fn, void* ctx = nullptr) noexcept;

    void set_random_source(RandomBytesFn fn, void* ctx) noexcept;

    void sha256_init(Sha256State& st) noexcept override;
    void sha256_update(Sha256State& st, const uint8_t* data, size_t len) noexcept override;
    void sha256_final(Sha256State& st, uint8_t out[32]) noexcept override;
    bool hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* data,
                     size_t data_len, uint8_t out[32]) noexcept override;
    bool random_bytes(uint8_t* dst, size_t len) noexcept override;

private:
    static bool fallback_random(void* ctx, uint8_t* dst, size_t len) noexcept;

    RandomBytesFn random_fn_;
    void* random_ctx_;
    uint64_t prng_;
};

bool format_device_id(const uint8_t mac[6], char out[18]) noexcept;

bool is_valid_ride_filename(const char* name) noexcept;

bool build_canonical_string(const char* method, const char* path, const char* device_id,
                            uint64_t timestamp_s, const char nonce_hex[33],
                            size_t content_len, const char sha256_hex[65], char* out,
                            size_t cap, size_t& out_len) noexcept;

struct SignedHeaders {
    char device_id[18];
    char timestamp[24];
    char nonce[33];
    char content_sha256[65];
    char hmac_sig[65];
};

bool sign_request(ICryptoProvider& crypto, const uint8_t key[32], const char* method,
                  const char* path, const char* device_id, uint64_t timestamp_s,
                  size_t content_len, const char sha256_hex[65],
                  SignedHeaders& out) noexcept;

bool verify_upload_ack(int32_t http_status, const uint8_t* resp, size_t len,
                       const char expected_sha256[65],
                       uint32_t expected_record_count) noexcept;

bool upload_ride_file(IBlockStorage& fs, INetworkClient& net, ICryptoProvider& crypto,
                      const UploadConfig& cfg, const char* path, const char* ride_filename,
                      uint64_t now_unix_s, int32_t* out_http_status = nullptr) noexcept;

bool post_health_snapshot(INetworkClient& net, ICryptoProvider& crypto,
                          const UploadConfig& cfg, const HealthSnapshot& snap,
                          uint64_t now_unix_s, int32_t* out_http_status = nullptr) noexcept;

}