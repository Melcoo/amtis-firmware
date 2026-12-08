#pragma once

#include "hal/hal_interfaces.h"

namespace amtis {

class EspStorage final : public IBlockStorage {
public:
    enum class Backend : uint8_t {
        LittleFs = 0,
        Sd,
    };

    explicit EspStorage(Backend backend = default_backend()) noexcept;
    ~EspStorage() noexcept override;

    bool begin() noexcept override;
    bool open_append(const char* path) noexcept override;
    bool open_read(const char* path) noexcept override;
    bool open_read_write(const char* path) noexcept override;
    bool seek(uint32_t offset) noexcept override;
    size_t write(const uint8_t* data, size_t len) noexcept override;
    size_t read(uint8_t* dst, size_t len) noexcept override;
    bool truncate(uint32_t size) noexcept override;
    bool sync() noexcept override;
    void close() noexcept override;
    bool exists(const char* path) noexcept override;
    bool rename(const char* from, const char* to) noexcept override;
    bool remove(const char* path) noexcept override;
    size_t file_size(const char* path) noexcept override;
    bool list_dir(const char* dir, IFileVisitor& visitor) noexcept override;
    uint64_t free_bytes() noexcept override;
    uint64_t total_bytes() noexcept override;

    static constexpr Backend default_backend() noexcept {
#if defined(AMTIS_STORAGE_SD)
        return Backend::Sd;
#else
        return Backend::LittleFs;
#endif
    }

private:
    bool normalize_path_(const char* path, char* out, size_t cap) const noexcept;
    bool open_(const char* path, int flags, bool truncate) noexcept;

    Backend backend_;
    int fd_ = -1;
    bool mounted_ = false;
    char mount_point_[16] = {};
};

}