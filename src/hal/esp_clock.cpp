#include "hal/esp_clock.h"

#if defined(ESP_PLATFORM)

#include <cstring>
#include <limits>
#include <sys/time.h>

#include <esp_timer.h>
#include "esp_sntp.h"

namespace amtis {

namespace {
constexpr uint32_t kSntpSyncIntervalMs = 60u * 60u * 1000u;
}

EspClock::~EspClock() noexcept {
    stop_sntp();
}

uint32_t EspClock::monotonic_ms() noexcept {
    return static_cast<uint32_t>(monotonic_us() / 1000u);
}

uint64_t EspClock::monotonic_us() noexcept {
    const int64_t us = esp_timer_get_time();
    return us > 0 ? static_cast<uint64_t>(us) : 0u;
}

uint64_t EspClock::wall_unix_ms() noexcept {
    timeval tv{};
    if (::gettimeofday(&tv, nullptr) != 0 || tv.tv_sec < 0) {
        return 0u;
    }

    const uint64_t sec = static_cast<uint64_t>(tv.tv_sec);
    const uint64_t ms = static_cast<uint64_t>(tv.tv_usec / 1000);
    if (sec > (std::numeric_limits<uint64_t>::max() - ms) / 1000u) {
        return 0u;
    }
    return sec * 1000u + ms;
}

bool EspClock::set_wall_unix_ms(uint64_t unix_ms) noexcept {
    const uint64_t sec = unix_ms / 1000u;
    if (sec > static_cast<uint64_t>(std::numeric_limits<time_t>::max())) {
        return false;
    }

    timeval tv{};
    tv.tv_sec = static_cast<time_t>(sec);
    tv.tv_usec = static_cast<suseconds_t>((unix_ms % 1000u) * 1000u);
    return ::settimeofday(&tv, nullptr) == 0;
}

bool EspClock::begin_sntp(const char* server) noexcept {
    if (server == nullptr) {
        return false;
    }

    const size_t len = std::strlen(server);
    if (len == 0 || len >= sizeof(sntp_server_)) {
        return false;
    }

    if (sntp_started_ && std::strcmp(sntp_server_, server) == 0) {
        return true;
    }

    stop_sntp();
    std::memcpy(sntp_server_, server, len + 1u);

    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, sntp_server_);
    sntp_set_sync_interval(kSntpSyncIntervalMs);
    esp_sntp_init();
    sntp_started_ = true;
    return true;
}

bool EspClock::sntp_synced() noexcept {
    return sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
}

void EspClock::stop_sntp() noexcept {
    if (sntp_started_) {
        esp_sntp_stop();
        sntp_started_ = false;
    }
}

const char* EspClock::sntp_server() const noexcept {
    return sntp_server_;
}

}

#endif