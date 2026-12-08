#pragma once

#include <cstddef>
#include <cstdint>

#include "hal/esp_wifi.h"
#include "hal/hal_interfaces.h"

#if defined(ESP_PLATFORM)
#include <NetworkClientSecure.h>
#endif

namespace amtis {

class EspHttpClient final : public INetworkClient {
public:
    EspHttpClient() noexcept = default;

    bool begin() noexcept override;
    bool connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept override;
    void disconnect() noexcept override;
    bool is_connected() noexcept override;
    bool rssi_dbm(int8_t& out) noexcept override;
    bool http_post(const char* url, const char* root_ca_pem, const Header* headers,
                   size_t header_count, const uint8_t* body, size_t body_len,
                   int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                   size_t& out_resp_len) noexcept override;
    bool http_post_stream(const char* url, const char* root_ca_pem, const Header* headers,
                          size_t header_count, size_t content_length,
                          bool (*read_chunk)(void* ctx, uint8_t* dst, size_t cap,
                                             size_t& out_len),
                          void* ctx, int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                          size_t& out_resp_len) noexcept override;

private:
    EspWifi wifi_;
#if defined(ESP_PLATFORM)
    NetworkClientSecure tls_;
#endif
    bool radio_started_ = false;
};

class EspCryptoProvider final : public ICryptoProvider {
public:
    EspCryptoProvider() noexcept = default;

    void sha256_init(Sha256State& st) noexcept override;
    void sha256_update(Sha256State& st, const uint8_t* data, size_t len) noexcept override;
    void sha256_final(Sha256State& st, uint8_t out[32]) noexcept override;
    bool hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* data,
                     size_t data_len, uint8_t out[32]) noexcept override;
    bool random_bytes(uint8_t* dst, size_t len) noexcept override;
};

}