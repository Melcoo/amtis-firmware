#include "hal/esp_breadcrumb.h"

#if defined(ESP_PLATFORM)

#include <esp_attr.h>
#include <esp_system.h>

namespace amtis {

namespace {
RTC_NOINIT_ATTR RtcCrashBreadcrumb g_crash_breadcrumb;
}

bool EspBreadcrumb::load(RtcCrashBreadcrumb& out) noexcept {
    if (!DiagnosticsEngine::validate_breadcrumb(g_crash_breadcrumb)) {
        return false;
    }
    out = g_crash_breadcrumb;
    return true;
}

void EspBreadcrumb::record(const RtcCrashBreadcrumb& breadcrumb) noexcept {
    RtcCrashBreadcrumb sealed = breadcrumb;
    DiagnosticsEngine::seal_breadcrumb(sealed);
    g_crash_breadcrumb = sealed;
}

void EspBreadcrumb::clear() noexcept {
    g_crash_breadcrumb = RtcCrashBreadcrumb{};
    g_crash_breadcrumb.magic = 0u;
}

ResetReason EspBreadcrumb::reset_reason() noexcept {
    const uint8_t reason = static_cast<uint8_t>(esp_reset_reason());

    switch (static_cast<esp_reset_reason_t>(reason)) {
    case ESP_RST_POWERON:
        return ResetReason::POWERON;
    case ESP_RST_EXT:
        return ResetReason::EXT;
    case ESP_RST_SW:
        return ResetReason::SW;
    case ESP_RST_PANIC:
        return ResetReason::PANIC;
    case ESP_RST_INT_WDT:
        return ResetReason::INT_WDT;
    case ESP_RST_TASK_WDT:
        return ResetReason::TASK_WDT;
    case ESP_RST_WDT:
        return ResetReason::WDT;
    case ESP_RST_DEEPSLEEP:
        return ResetReason::DEEPSLEEP;
    case ESP_RST_BROWNOUT:
        return ResetReason::BROWNOUT;
    case ESP_RST_SDIO:
        return ResetReason::SDIO;
    case ESP_RST_UNKNOWN:
    default:
        break;
    }

    if (reason == static_cast<uint8_t>(ResetReason::USB)) {
        return ResetReason::USB;
    }
    return ResetReason::UNKNOWN;
}

}

#endif