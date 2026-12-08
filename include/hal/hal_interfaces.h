#pragma once

#include <cstddef>
#include <cstdint>

namespace amtis {

class IUartBus {
public:
    virtual ~IUartBus() = default;
    virtual bool begin(uint32_t baud, int rx_pin, int tx_pin) noexcept = 0;
    virtual size_t read(uint8_t* dst, size_t len) noexcept = 0;
    virtual size_t write(const uint8_t* src, size_t len) noexcept = 0;
    virtual size_t available() noexcept = 0;
    virtual void flush() noexcept = 0;
};

class IFileVisitor {
public:
    virtual ~IFileVisitor() = default;
    virtual bool visit(const char* path, size_t size) noexcept = 0;
};

class IBlockStorage {
public:
    virtual ~IBlockStorage() = default;
    virtual bool begin() noexcept = 0;
    virtual bool open_append(const char* path) noexcept = 0;
    virtual bool open_read(const char* path) noexcept = 0;
    virtual bool open_read_write(const char* path) noexcept = 0;
    virtual bool seek(uint32_t offset) noexcept = 0;
    virtual size_t write(const uint8_t* data, size_t len) noexcept = 0;
    virtual size_t read(uint8_t* dst, size_t len) noexcept = 0;
    virtual bool truncate(uint32_t size) noexcept = 0;
    virtual bool sync() noexcept = 0;
    virtual void close() noexcept = 0;
    virtual bool exists(const char* path) noexcept = 0;
    virtual bool rename(const char* from, const char* to) noexcept = 0;
    virtual bool remove(const char* path) noexcept = 0;
    virtual size_t file_size(const char* path) noexcept = 0;
    virtual bool list_dir(const char* dir, IFileVisitor& visitor) noexcept = 0;
    virtual uint64_t free_bytes() noexcept { return 0; }
    virtual uint64_t total_bytes() noexcept { return 0; }
};

class IClock {
public:
    virtual ~IClock() = default;
    virtual uint32_t monotonic_ms() noexcept = 0;
    virtual uint64_t monotonic_us() noexcept = 0;
    virtual uint64_t wall_unix_ms() noexcept = 0;
    virtual bool set_wall_unix_ms(uint64_t unix_ms) noexcept = 0;
};

class ITempSensor {
public:
    virtual ~ITempSensor() = default;
    virtual bool begin() noexcept = 0;
    // Core 0 only; auto-range above 75 C up to 125 C.
    virtual bool read_celsius(int8_t& out_c) noexcept = 0;
};

class INvsStore {
public:
    virtual ~INvsStore() = default;
    virtual bool begin() noexcept = 0;
    virtual bool get_u32(const char* key, uint32_t& out) noexcept = 0;
    virtual bool set_u32(const char* key, uint32_t value) noexcept = 0;
    virtual bool get_blob(const char* key, uint8_t* out, size_t cap, size_t& out_len) noexcept = 0;
    virtual bool set_blob(const char* key, const uint8_t* data, size_t len) noexcept = 0;
    virtual bool commit() noexcept = 0;
};

class INetworkClient {
public:
    struct Header {
        const char* name;
        const char* value;
    };

    virtual ~INetworkClient() = default;
    virtual bool begin() noexcept = 0;
    virtual bool connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept = 0;
    virtual void disconnect() noexcept = 0;
    virtual bool is_connected() noexcept = 0;
    virtual bool rssi_dbm(int8_t& out) noexcept = 0;
    virtual bool http_post(const char* url, const char* root_ca_pem, const Header* headers, size_t header_count, const uint8_t* body, size_t body_len, int32_t& out_status, uint8_t* resp_buf, size_t resp_cap, size_t& out_resp_len) noexcept = 0;
    virtual bool http_post_stream(const char* url, const char* root_ca_pem, const Header* headers, size_t header_count, size_t content_length, bool (*read_chunk)(void* ctx, uint8_t* dst, size_t cap, size_t& out_len), void* ctx, int32_t& out_status, uint8_t* resp_buf, size_t resp_cap, size_t& out_resp_len) noexcept = 0;
};

class IStatusLed {
public:
    enum class LedState : uint8_t {
        OFF = 0,
        ACQUIRING,
        LOGGING,
        SYNCING,
        IDLE_SYNCED,
        FAULT,
    };

    virtual ~IStatusLed() = default;
    virtual bool begin() noexcept = 0;
    virtual void set_state(LedState state) noexcept = 0;
    virtual void tick() noexcept = 0;
};

struct Sha256State {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t total_len;
    size_t buf_len;
};

class ICryptoProvider {
public:
    virtual ~ICryptoProvider() = default;
    virtual void sha256_init(Sha256State& st) noexcept = 0;
    virtual void sha256_update(Sha256State& st, const uint8_t* data, size_t len) noexcept = 0;
    virtual void sha256_final(Sha256State& st, uint8_t out[32]) noexcept = 0;
    virtual bool hmac_sha256(const uint8_t* key, size_t key_len,
                             const uint8_t* data, size_t data_len,
                             uint8_t out[32]) noexcept = 0;
    virtual bool random_bytes(uint8_t* dst, size_t len) noexcept = 0;
};

}
