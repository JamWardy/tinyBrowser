#include "util/uuid.h"

#include <cstdint>
#include <random>

namespace util {

std::string random_uuid() {
    static std::random_device device;
    uint8_t b[16];
    for (auto& x : b) x = static_cast<uint8_t>(device());
    b[6] = (b[6] & 0x0F) | 0x40;  // version 4
    b[8] = (b[8] & 0x3F) | 0x80;  // the variant
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
        out += hex[b[i] >> 4];
        out += hex[b[i] & 15];
    }
    return out;
}

}  // namespace util
