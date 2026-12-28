#pragma once
#include <cstddef>
#include <cstdint>
namespace tachyon::narrow {
using U = unsigned long long;
using Pair = U __attribute__((vector_size(16), may_alias));

// Two interleaved streams of 44-bit unsigned words. Every 16 pairs become 11.
inline bool fits(const uint8_t* p, unsigned bytes) {
    const auto* src = reinterpret_cast<const Pair*>(p);
    if ((src[0][0] | src[bytes/16 - 1][1]) >> 44) return false;
    Pair a{}, b{}, c{}, d{};
    for (unsigned n = 0; n < bytes / 16; n += 4) {
        a |= src[n]; b |= src[n+1]; c |= src[n+2]; d |= src[n+3];
    }
    const Pair mask = (a|b)|(c|d);
    return ((mask[0] | mask[1]) >> 44) == 0;
}
inline void pack44(void* to, const void* from, unsigned bytes) {
    auto* dst=static_cast<Pair*>(to);
    auto* src=static_cast<const Pair*>(from);
    for (unsigned n=bytes / 256; n; --n, src+=16, dst+=11) {
        const Pair* data = src;
        dst[0] = (data[0] << 0) | (data[1] << 44);
        dst[1] = (data[1] >> 20) | (data[2] << 24);
        dst[2] = (data[2] >> 40) | (data[3] << 4) | (data[4] << 48);
        dst[3] = (data[4] >> 16) | (data[5] << 28);
        dst[4] = (data[5] >> 36) | (data[6] << 8) | (data[7] << 52);
        dst[5] = (data[7] >> 12) | (data[8] << 32);
        dst[6] = (data[8] >> 32) | (data[9] << 12) | (data[10] << 56);
        dst[7] = (data[10] >> 8) | (data[11] << 36);
        dst[8] = (data[11] >> 28) | (data[12] << 16) | (data[13] << 60);
        dst[9] = (data[13] >> 4) | (data[14] << 40);
        dst[10] = (data[14] >> 24) | (data[15] << 20);
    }
}
inline void unpack44(void* to, const void* from, unsigned bytes) {
    auto* dst=static_cast<Pair*>(to);
    auto* src=static_cast<const Pair*>(from);
    constexpr U low = (1ull<<44)-1;
    Pair mask{low,low};
    for(unsigned n=bytes/256; n; --n, src+=11, dst+=16) {
        dst[0] = ((src[0] << 0)) & mask;
        dst[1] = ((src[0] >> 44) | (src[1] << 20)) & mask;
        dst[2] = ((src[1] >> 24) | (src[2] << 40)) & mask;
        dst[3] = ((src[2] >> 4)) & mask;
        dst[4] = ((src[2] >> 48) | (src[3] << 16)) & mask;
        dst[5] = ((src[3] >> 28) | (src[4] << 36)) & mask;
        dst[6] = ((src[4] >> 8)) & mask;
        dst[7] = ((src[4] >> 52) | (src[5] << 12)) & mask;
        dst[8] = ((src[5] >> 32) | (src[6] << 32)) & mask;
        dst[9] = ((src[6] >> 12)) & mask;
        dst[10] = ((src[6] >> 56) | (src[7] << 8)) & mask;
        dst[11] = ((src[7] >> 36) | (src[8] << 28)) & mask;
        dst[12] = ((src[8] >> 16)) & mask;
        dst[13] = ((src[8] >> 60) | (src[9] << 4)) & mask;
        dst[14] = ((src[9] >> 40) | (src[10] << 24)) & mask;
        dst[15] = ((src[10] >> 20)) & mask;
    }
}
} // namespace tachyon::narrow
