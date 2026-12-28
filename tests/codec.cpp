#include "codec.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace rv;
alignas(16) static uint8_t original[Block], encoded[Block], decoded[Block];

static Word random_word() {
    static Word x = 0x3478359174489991ULL;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static Entry roundtrip() {
    Entry e{};
    classify(e, original);
    assert(valid(e, e.bytes));
    if (e.bytes) assert(!valid(e, e.bytes - 1));
    encode(e, encoded, original);
    std::memset(decoded, 0, Block);
    decode(e, decoded, encoded);
    assert(!std::memcmp(original, decoded, Block));
    return e;
}

int main() {
    assert(roundtrip().bytes == 0);
    std::memset(original, 0xff, Block);
    assert(roundtrip().bytes == 16 * (Block / Page));

    for (unsigned pass = 0; pass < 512; ++pass) {
        for (unsigned page = 0; page < Block / Page; ++page) {
            unsigned mode = pass ? random_word() % 5 : 4;
            Word first = mode ? random_word() : 0;
            Word delta = mode > 1 ? random_word() : 0;
            auto* dst = original + page * Page;
            for (unsigned j = 0; j < Words; ++j) {
                Word v = mode == 4 ? random_word() : first + j * delta;
                std::memcpy(dst + 8 * j, &v, 8);
            }
            if (mode == 3) dst[random_word() % Page] ^= 0x10;
        }
        auto e = roundtrip();
        if (!pass) assert(e.bytes == Block);
        e.tag[3] = 255;
        assert(!valid(e, Memory));
    }

    // Perturb each vector lane of a zero page, including the unsampled middle.
    std::memset(original, 0, Block);
    for (unsigned i = 0; i < Page; i += 8) {
        original[i] = 1;
        assert(roundtrip().bytes == Page);
        original[i] = 0;
    }
    Entry bad{};
    bad.offset = 0xfffffff0;
    assert(!valid(bad, Memory));
    bad.offset = 1;
    assert(!valid(bad, Memory));
    bad.offset = 0;
    bad.bytes = 16;
    assert(!valid(bad, Memory));
    std::puts("Codec passed 2,562 block round trips and malformed-entry checks");
}
