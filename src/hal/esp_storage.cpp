#include "hal/esp_storage.h"

#if defined(ESP_PLATFORM)

#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

#include "board_pins.h"
#include "esp_littlefs.h"

namespace amtis {

namespace {
constexpr size_t kMaxPathLen = 256u;
constexpr char kLittleFsMount[] = "/littlefs";
constexpr char kSdMount[] = "/sd";
constexpr char kLittleFsPartition[] = "spiffs";

bool has_parent_reference(const char* path) noexcept {
    if (path == nullptr) {
        return false;
    }

    for (const char* p = path; *p != '\0'; ++p) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0') &&
            (p == path || p[-1] == '/')) {
            return true;
        }
    }
    return false;
}
}

EspStorage::EspStorage(Backend backend) noexcept : backend_(backend) {}

EspStorage::~EspStorage() noexcept {
    close();
    if (mounted_) {
        if (backend_ == Backend::LittleFs) {
            LittleFS.end();
        } else {
            SD.end();
        }
        mounted_ = false;
    }
}

bool EspStorage::begin() noexcept {
    if (mounted_) {
        return true;
    }

    close();
    if (backend_ == Backend::LittleFs) {
        std::memcpy(mount_point_, kLittleFsMount, sizeof(kLittleFsMount));
        mounted_ = LittleFS.begin(false, kLittleFsMount, 10, kLittleFsPartition);
    } else {
        std::memcpy(mount_point_, kSdMount, sizeof(kSdMount));
        static SPIClass sd_spi(FSPI);
        if (!sd_spi.begin(static_cast<int8_t>(pins::PIN_SD_SCK),
                          static_cast<int8_t>(pins::PIN_SD_MISO),
                          static_cast<int8_t>(pins::PIN_SD_MOSI),
                          static_cast<int8_t>(pins::PIN_SD_CS))) {
            mounted_ = false;
            return false;
        }
        mounted_ = SD.begin(static_cast<uint8_t>(pins::PIN_SD_CS), sd_spi, pins::SD_SPI_FREQ_HZ,
                            kSdMount, 10, false);
    }
    return mounted_;
}

bool EspStorage::normalize_path_(const char* path, char* out, size_t cap) const noexcept {
    if (path == nullptr || out == nullptr || cap < 2u || mount_point_[0] == '\0') {
        return false;
    }
    if (has_parent_reference(path)) {
        return false;
    }

    const size_t mount_len = std::strlen(mount_point_);
    if (std::strncmp(path, mount_point_, mount_len) == 0 &&
        (path[mount_len] == '/' || path[mount_len] == '\0')) {
        const size_t path_len = std::strlen(path);
        if (path_len + 1u > cap) {
            return false;
        }
        std::memcpy(out, path, path_len + 1u);
        return true;
    }

    const char* relative = path;
    while (*relative == '/') {
        ++relative;
    }

    const size_t relative_len = std::strlen(relative);
    if (mount_len + 1u + relative_len + 1u > cap) {
        return false;
    }

    std::memcpy(out, mount_point_, mount_len);
    out[mount_len] = '/';
    if (relative_len > 0u) {
        std::memcpy(out + mount_len + 1u, relative, relative_len);
    }
    out[mount_len + 1u + relative_len] = '\0';
    return true;
}

bool EspStorage::open_(const char* path, int flags, bool truncate) noexcept {
    close();

    char full_path[kMaxPathLen];
    if (!normalize_path_(path, full_path, sizeof(full_path))) {
        return false;
    }

    if (truncate) {
        flags |= O_TRUNC;
    }

    const int fd = ::open(full_path, flags, 0666);
    if (fd < 0) {
        return false;
    }
    fd_ = fd;
    return true;
}

bool EspStorage::open_append(const char* path) noexcept {
    if (!open_(path, O_RDWR | O_CREAT, false)) {
        return false;
    }
    if (::lseek(fd_, 0, SEEK_END) < 0) {
        close();
        return false;
    }
    return true;
}

bool EspStorage::open_read(const char* path) noexcept {
    return open_(path, O_RDONLY, false);
}

bool EspStorage::open_read_write(const char* path) noexcept {
    return open_(path, O_RDWR, false);
}

bool EspStorage::seek(uint32_t offset) noexcept {
    if (fd_ < 0 || offset > static_cast<uint32_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    return ::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) >= 0;
}

size_t EspStorage::write(const uint8_t* data, size_t len) noexcept {
    if (fd_ < 0 || (data == nullptr && len > 0u)) {
        return 0u;
    }

    size_t written = 0u;
    while (written < len) {
        const ssize_t result = ::write(fd_, data + written, len - written);
        if (result > 0) {
            written += static_cast<size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    return written;
}

size_t EspStorage::read(uint8_t* dst, size_t len) noexcept {
    if (fd_ < 0 || (dst == nullptr && len > 0u)) {
        return 0u;
    }

    size_t read_len = 0u;
    while (read_len < len) {
        const ssize_t result = ::read(fd_, dst + read_len, len - read_len);
        if (result > 0) {
            read_len += static_cast<size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    return read_len;
}

bool EspStorage::truncate(uint32_t size) noexcept {
    if (fd_ < 0 || size > static_cast<uint32_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    return ::ftruncate(fd_, static_cast<off_t>(size)) == 0;
}

bool EspStorage::sync() noexcept {
    return fd_ >= 0 && ::fsync(fd_) == 0;
}

void EspStorage::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool EspStorage::exists(const char* path) noexcept {
    char full_path[kMaxPathLen];
    if (!normalize_path_(path, full_path, sizeof(full_path))) {
        return false;
    }

    struct stat st {};
    return ::stat(full_path, &st) == 0;
}

bool EspStorage::rename(const char* from, const char* to) noexcept {
    char full_from[kMaxPathLen];
    char full_to[kMaxPathLen];
    if (!normalize_path_(from, full_from, sizeof(full_from)) ||
        !normalize_path_(to, full_to, sizeof(full_to))) {
        return false;
    }
    return ::rename(full_from, full_to) == 0;
}

bool EspStorage::remove(const char* path) noexcept {
    char full_path[kMaxPathLen];
    if (!normalize_path_(path, full_path, sizeof(full_path))) {
        return false;
    }
    return ::remove(full_path) == 0;
}

size_t EspStorage::file_size(const char* path) noexcept {
    char full_path[kMaxPathLen];
    if (!normalize_path_(path, full_path, sizeof(full_path))) {
        return 0u;
    }

    struct stat st {};
    if (::stat(full_path, &st) != 0 || st.st_size < 0) {
        return 0u;
    }
    if (static_cast<uint64_t>(st.st_size) >
        static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return 0u;
    }
    return static_cast<size_t>(st.st_size);
}

bool EspStorage::list_dir(const char* dir, IFileVisitor& visitor) noexcept {
    char full_dir[kMaxPathLen];
    if (!normalize_path_(dir, full_dir, sizeof(full_dir))) {
        return false;
    }

    DIR* handle = ::opendir(full_dir);
    if (handle == nullptr) {
        return false;
    }

    for (;;) {
        errno = 0;
        struct dirent* entry = ::readdir(handle);
        if (entry == nullptr) {
            if (errno != 0) {
                ::closedir(handle);
                return false;
            }
            break;
        }

        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char child_path[kMaxPathLen];
        const size_t dir_len = std::strlen(full_dir);
        const char* sep = (dir_len > 0u && full_dir[dir_len - 1u] == '/') ? "" : "/";
        const int written = std::snprintf(child_path, sizeof(child_path), "%s%s%s", full_dir,
                                          sep, entry->d_name);
        if (written < 0 || static_cast<size_t>(written) >= sizeof(child_path)) {
            ::closedir(handle);
            return false;
        }

        size_t child_size = 0u;
        struct stat st {};
        if (::stat(child_path, &st) == 0 && st.st_size > 0) {
            if (static_cast<uint64_t>(st.st_size) <=
                static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
                child_size = static_cast<size_t>(st.st_size);
            }
        }

        if (!visitor.visit(child_path, child_size)) {
            ::closedir(handle);
            return false;
        }
    }

    return ::closedir(handle) == 0;
}

uint64_t EspStorage::free_bytes() noexcept {
    if (backend_ == Backend::LittleFs) {
        size_t total = 0u;
        size_t used = 0u;
        if (::esp_littlefs_info(kLittleFsPartition, &total, &used) != ESP_OK) {
            return 0u;
        }
        return used <= total ? static_cast<uint64_t>(total - used) : 0u;
    }

    const uint64_t total = SD.totalBytes();
    const uint64_t used = SD.usedBytes();
    return total >= used ? total - used : 0u;
}

uint64_t EspStorage::total_bytes() noexcept {
    if (backend_ == Backend::LittleFs) {
        size_t total = 0u;
        size_t used = 0u;
        if (::esp_littlefs_info(kLittleFsPartition, &total, &used) != ESP_OK) {
            return 0u;
        }
        return static_cast<uint64_t>(total);
    }

    return SD.totalBytes();
}

}

#endif