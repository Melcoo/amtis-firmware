#pragma once

#include <cstddef>
#include <cstdint>

#include "telemetry_types.h"

namespace amtis {

int64_t days_from_civil(int32_t y, uint8_t m, uint8_t d) noexcept;

bool ubx_utc_to_unix_ms(uint16_t y, uint8_t m, uint8_t d, uint8_t hh, uint8_t mm,
                        uint8_t ss, int32_t nano, uint64_t& out_ms) noexcept;

size_t build_m10_valset_frame(uint8_t* out, size_t cap) noexcept;

enum class UbxAckState : uint8_t {
    NONE = 0,
    ACK,
    NAK,
};

struct UbxParseCallbacks {
    void (*on_telemetry)(void*, const TelemetryRecordV2&);
    void (*on_ack)(void*, uint8_t cls, uint8_t id, bool acked);
    void* ctx;
};

class UbxParser {
public:
    static constexpr size_t kMaxPayload = 128;
    static constexpr size_t kNavPvtPayload = 92;

    explicit UbxParser(const UbxParseCallbacks& cb) noexcept;

    void reset() noexcept;
    void feed(const uint8_t* data, size_t len) noexcept;
    void feed_byte(uint8_t b) noexcept;

    uint32_t uart_rx_drops() const noexcept;
    UbxAckState last_ack() const noexcept;

private:
    enum class RxState : uint8_t {
        SYNC1 = 0,
        SYNC2,
        CLASS,
        ID,
        LEN1,
        LEN2,
        PAYLOAD,
        CK_A,
        CK_B,
        DISCARD,
    };

    void dispatch_frame() noexcept;
    void handle_nav_pvt() noexcept;

    UbxParseCallbacks cb_;
    RxState state_;
    uint8_t cls_;
    uint8_t id_;
    uint16_t len_;
    uint16_t idx_;
    uint32_t discard_;
    uint8_t ck_a_;
    uint8_t ck_b_;
    uint8_t recv_ck_a_;
    uint32_t drops_;
    UbxAckState last_ack_;
    uint8_t payload_[kMaxPayload];
};

}