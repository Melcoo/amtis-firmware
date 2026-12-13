#include "core/ubx_protocol.h"

#include "telemetry_pack.h"

namespace amtis {
namespace {

uint16_t rd_u16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd_u32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t rd_i32(const uint8_t* p) noexcept {
    return static_cast<int32_t>(rd_u32(p));
}

} // namespace

int64_t days_from_civil(int32_t y_in, uint8_t m, uint8_t d) noexcept {
    int64_t y = y_in;
    y -= (m <= 2) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = static_cast<uint32_t>(y - era * 400);
    const int32_t mp = static_cast<int32_t>(m) + ((m > 2) ? -3 : 9);
    const uint32_t doy =
        static_cast<uint32_t>((153 * mp + 2) / 5 + static_cast<int32_t>(d) - 1);
    const uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool ubx_utc_to_unix_ms(uint16_t y, uint8_t m, uint8_t d, uint8_t hh, uint8_t mm,
                        uint8_t ss, int32_t nano, uint64_t& out_ms) noexcept {
    if (m < 1u || m > 12u || d < 1u || d > 31u || hh > 23u || mm > 59u || ss > 60u) {
        return false;
    }
    const int64_t days = days_from_civil(static_cast<int32_t>(y), m, d);
    const int64_t sec =
        days * 86400 + static_cast<int64_t>(hh) * 3600 + static_cast<int64_t>(mm) * 60 +
        static_cast<int64_t>(ss);
    int64_t q = static_cast<int64_t>(nano) / 1000000;
    const int64_t r = static_cast<int64_t>(nano) % 1000000;
    if (r != 0 && nano < 0) {
        q -= 1;
    }
    const int64_t total_ms = sec * 1000 + q;
    if (total_ms < 0) {
        return false;
    }
    out_ms = static_cast<uint64_t>(total_ms);
    return true;
}

size_t build_m10_valset_frame(uint8_t* out, size_t cap, uint16_t meas_rate_ms) noexcept {
    static constexpr size_t kFrameLen = 52;
    static constexpr size_t kPayloadLen = 44;
    if (out == nullptr || cap < kFrameLen || gnss_meas_ms_to_rate_hz(meas_rate_ms) == 0u) {
        return 0;
    }

    struct Entry {
        uint32_t key;
        uint8_t size;
        uint32_t value;
    };
    const Entry entries[7] = {
        {0x20110021u, 1u, 4u},
        {0x30210001u, 2u, static_cast<uint32_t>(meas_rate_ms)},
        {0x30210002u, 2u, 1u},
        {0x40520001u, 4u, 115200u},
        {0x10740001u, 1u, 1u},
        {0x10740002u, 1u, 0u},
        {0x20910007u, 1u, 1u},
    };

    out[0] = 0xB5u;
    out[1] = 0x62u;
    out[2] = 0x06u;
    out[3] = 0x8Au;
    out[4] = static_cast<uint8_t>(kPayloadLen & 0xFFu);
    out[5] = static_cast<uint8_t>((kPayloadLen >> 8) & 0xFFu);
    out[6] = 0x00u;
    out[7] = 0x03u;
    out[8] = 0x00u;
    out[9] = 0x00u;

    size_t p = 10;
    for (const Entry& e : entries) {
        out[p++] = static_cast<uint8_t>(e.key & 0xFFu);
        out[p++] = static_cast<uint8_t>((e.key >> 8) & 0xFFu);
        out[p++] = static_cast<uint8_t>((e.key >> 16) & 0xFFu);
        out[p++] = static_cast<uint8_t>((e.key >> 24) & 0xFFu);
        for (uint8_t i = 0; i < e.size; ++i) {
            const uint32_t shift = static_cast<uint32_t>(i) * 8u;
            out[p++] = static_cast<uint8_t>((e.value >> shift) & 0xFFu);
        }
    }

    uint32_t a = 0;
    uint32_t b = 0;
    for (size_t i = 2; i < 6 + kPayloadLen; ++i) {
        a += static_cast<uint32_t>(out[i]);
        b += a;
    }
    out[6 + kPayloadLen] = static_cast<uint8_t>(a & 0xFFu);
    out[7 + kPayloadLen] = static_cast<uint8_t>(b & 0xFFu);
    return kFrameLen;
}

UbxParser::UbxParser(const UbxParseCallbacks& cb) noexcept : cb_(cb), payload_{} {
    reset();
}

void UbxParser::reset() noexcept {
    state_ = RxState::SYNC1;
    cls_ = 0;
    id_ = 0;
    len_ = 0;
    idx_ = 0;
    discard_ = 0;
    ck_a_ = 0;
    ck_b_ = 0;
    recv_ck_a_ = 0;
    drops_ = 0;
    last_ack_ = UbxAckState::NONE;
}

void UbxParser::feed(const uint8_t* data, size_t len) noexcept {
    if (data == nullptr) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        feed_byte(data[i]);
    }
}

void UbxParser::feed_byte(uint8_t b) noexcept {
    switch (state_) {
    case RxState::SYNC1:
        if (b == 0xB5u) {
            state_ = RxState::SYNC2;
        }
        break;
    case RxState::SYNC2:
        if (b == 0x62u) {
            state_ = RxState::CLASS;
        } else if (b != 0xB5u) {
            state_ = RxState::SYNC1;
        }
        break;
    case RxState::CLASS:
        cls_ = b;
        ck_a_ = b;
        ck_b_ = b;
        state_ = RxState::ID;
        break;
    case RxState::ID:
        id_ = b;
        ck_a_ = static_cast<uint8_t>(ck_a_ + b);
        ck_b_ = static_cast<uint8_t>(ck_b_ + ck_a_);
        state_ = RxState::LEN1;
        break;
    case RxState::LEN1:
        len_ = b;
        ck_a_ = static_cast<uint8_t>(ck_a_ + b);
        ck_b_ = static_cast<uint8_t>(ck_b_ + ck_a_);
        state_ = RxState::LEN2;
        break;
    case RxState::LEN2:
        len_ = static_cast<uint16_t>(len_ | static_cast<uint16_t>(b << 8));
        ck_a_ = static_cast<uint8_t>(ck_a_ + b);
        ck_b_ = static_cast<uint8_t>(ck_b_ + ck_a_);
        if (len_ > kMaxPayload) {
            ++drops_;
            discard_ = static_cast<uint32_t>(len_) + 2u;
            state_ = RxState::DISCARD;
        } else {
            idx_ = 0;
            state_ = (len_ == 0u) ? RxState::CK_A : RxState::PAYLOAD;
        }
        break;
    case RxState::PAYLOAD:
        payload_[idx_++] = b;
        ck_a_ = static_cast<uint8_t>(ck_a_ + b);
        ck_b_ = static_cast<uint8_t>(ck_b_ + ck_a_);
        if (idx_ >= len_) {
            state_ = RxState::CK_A;
        }
        break;
    case RxState::CK_A:
        recv_ck_a_ = b;
        state_ = RxState::CK_B;
        break;
    case RxState::CK_B:
        if (b == ck_b_ && recv_ck_a_ == ck_a_) {
            dispatch_frame();
        } else {
            ++drops_;
        }
        state_ = RxState::SYNC1;
        break;
    case RxState::DISCARD:
        if (discard_ > 0u) {
            --discard_;
        }
        if (discard_ == 0u) {
            state_ = RxState::SYNC1;
        }
        break;
    }
}

void UbxParser::dispatch_frame() noexcept {
    if (cls_ == 0x01u && id_ == 0x07u && len_ == kNavPvtPayload) {
        handle_nav_pvt();
        return;
    }
    if (cls_ == 0x05u) {
        if (id_ == 0x01u && len_ == 2u) {
            last_ack_ = UbxAckState::ACK;
            if (cb_.on_ack != nullptr) {
                cb_.on_ack(cb_.ctx, payload_[0], payload_[1], true);
            }
        } else if (id_ == 0x00u && len_ == 2u) {
            last_ack_ = UbxAckState::NAK;
            if (cb_.on_ack != nullptr) {
                cb_.on_ack(cb_.ctx, payload_[0], payload_[1], false);
            }
        }
    }
}

void UbxParser::handle_nav_pvt() noexcept {
    const uint8_t* p = payload_;
    const uint8_t valid = p[11];
    const uint8_t fix_type = p[20];
    const bool valid_date = (valid & 0x01u) != 0u;
    const bool valid_time = (valid & 0x02u) != 0u;
    if (!valid_date || !valid_time || fix_type < 2u) {
        return;
    }

    uint64_t unix_ms = 0;
    if (!ubx_utc_to_unix_ms(rd_u16(p + 4), p[6], p[7], p[8], p[9], p[10], rd_i32(p + 16),
                            unix_ms)) {
        return;
    }

    TelemetryRecordV2 rec{};
    rec.unix_ms = unix_ms;
    rec.lat_e7 = rd_i32(p + 28);
    rec.lon_e7 = rd_i32(p + 24);
    rec.alt_mm = rd_i32(p + 36);
    rec.speed_cms = gspeed_mms_to_cms_clamped(rd_i32(p + 60));
    rec.heading_cdeg = headmot_e5_to_cdeg_normalized(rd_i32(p + 64));
    rec.hacc_cm = hacc_mm_to_cm_clamped(rd_u32(p + 40));
    rec.pdop_c = pdop_clamped(rd_u16(p + 76));
    const uint8_t flags = p[21];
    rec.fix_flags = pack_fix_flags((flags & 0x01u) != 0u, (flags & 0x02u) != 0u,
                                   (flags & 0x20u) != 0u, fix_type);
    rec.sats = p[23];

    if (cb_.on_telemetry != nullptr) {
        seal_telemetry_record(rec);
        cb_.on_telemetry(cb_.ctx, rec);
    }
}

uint32_t UbxParser::uart_rx_drops() const noexcept {
    return drops_;
}

UbxAckState UbxParser::last_ack() const noexcept {
    return last_ack_;
}

} // namespace amtis