#pragma once

#include "core/diagnostics.h"
#include "telemetry_types.h"

namespace amtis {

class EspBreadcrumb final {
public:
    EspBreadcrumb() = delete;

    static bool load(RtcCrashBreadcrumb& out) noexcept;
    static void record(const RtcCrashBreadcrumb& breadcrumb) noexcept;
    static void clear() noexcept;
    static ResetReason reset_reason() noexcept;
};

}