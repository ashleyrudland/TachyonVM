#pragma once
#include "shared.hpp"

namespace rv {
// Each page is zero, a sequence of 64-bit words with a constant increment,
// or raw. Verify every word, including wrapping increments.
enum Tag : uint8_t { Zero, Series, Raw };
using Word = unsigned long long;
using Pair = Word __attribute__((vector_size(16), may_alias));
constexpr auto Words = Page / sizeof(Word);
struct Entry {
    uint32_t offset, bytes;
    uint8_t tag[Block / Page];
};
static_assert(sizeof(Entry) == 16);

inline bool linear(const uint8_t* p, Word start, Word delta) {
    const auto* v = reinterpret_cast<const Pair*>(p);
    Pair expect{start, start + delta}, step{2 * delta, 2 * delta};
    if (v[Words / 2 - 1][1] != start + delta * (Words - 1)) return false;
    Pair mask{0, 0};
    for (unsigned j = 0; j < Words / 2; j += 4) {
        mask |= (v[j] ^ expect) | (v[j+1] ^ (expect + step));
        expect += step + step;
        mask |= (v[j+2] ^ expect) | (v[j+3] ^ (expect + step));
        expect += step + step;
    }
    return (mask[0] | mask[1]) == 0;
}

inline void classify(Entry& e, const uint8_t* src) {
    e.bytes = 0;
    for (auto& tag : e.tag) {
        const auto first = *reinterpret_cast<const Pair*>(src);
        if (!linear(src, first[0], first[1] - first[0])) {
            tag = Raw;
            e.bytes += Page;
        } else if (first[0] | first[1]) {
            tag = Series;
            e.bytes += 16;
        } else tag = Zero;
        src += Page;
    }
}

inline void encode(const Entry& e, uint8_t* dst, const uint8_t* src) {
    if (e.bytes == Block) {
        std::memcpy(dst, src, Block);
        return;
    }
    for (auto tag : e.tag) {
        if (tag == Raw) {
            std::memcpy(dst, src, Page);
            dst += Page;
        } else if (tag == Series) {
            std::memcpy(dst, src, 16);
            dst += 16;
        }
        src += Page;
    }
}

inline bool valid(const Entry& e, uint32_t available) {
    if (e.offset > available || e.bytes > available - e.offset || (e.offset & 15)) return false;
    unsigned size = 0;
    for (auto tag : e.tag) {
        if (tag > Raw) return false;
        size += tag == Series ? 16 : tag == Raw ? Page : 0;
    }
    return size == e.bytes;
}

// Decode into a new zero-filled mapping. Zero pages stay unallocated.
inline void decode(const Entry& e, uint8_t* dst, const uint8_t* src) {
    if (e.bytes == Block) {
        std::memcpy(dst, src, Block);
        return;
    }
    for (auto tag : e.tag) {
        if (tag == Raw) {
            std::memcpy(dst, src, Page);
            src += Page;
        } else if (tag == Series) {
            auto first = *reinterpret_cast<const Pair*>(src);
            Word d = first[1] - first[0];
            Pair step{2*d, 2*d};
            auto* out = reinterpret_cast<Pair*>(dst);
            for (unsigned j = 0; j < Words / 2; ++j) {
                out[j] = first;
                first += step;
            }
            src += 16;
        }
        dst += Page;
    }
}
}
