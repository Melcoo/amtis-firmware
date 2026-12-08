#include "crc16.h"

namespace amtis {

uint16_t crc16_ccitt_false(const uint8_t* data, size_t len) noexcept {
    if ((data == nullptr) || (len == 0u)) {
        return 0xFFFFu;
    }
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc = static_cast<uint16_t>(crc ^ static_cast<unsigned int>(data[i] << 8));
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000u) != 0u) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021u);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

}
