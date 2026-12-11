#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <string>

#include "../src/config.h"
#include "../src/stream.h"

using R = FrameAssembler::Result;

static std::vector<uint8_t> datagram(int frame, int index, int count, size_t len, uint8_t fill, int w = 32, int h = 32) {
    std::vector<uint8_t> p = {'V', 'P', 'X', 'R'};
    for (const int v : {frame, index, count, w, h}) {
        p.push_back(uint8_t(v >> 8));
        p.push_back(uint8_t(v));
    }
    p.resize(16, 0);
    p.resize(16 + len, fill);
    return p;
}

int main() {
    // 32 x 32 x 3 = 3072 bytes: two full fragments and one of 192 bytes
    FrameAssembler f(32, 32);
    bool lost;
    const auto add = [&](const std::vector<uint8_t> &p) { return f.add(p.data(), p.size(), &lost); };

    assert(add(datagram(7, 1, 3, 1440, 2)) == R::Partial && !lost);
    assert(add(datagram(7, 1, 3, 1440, 2)) == R::Ignored);
    assert(add(datagram(7, 2, 3, 192, 3)) == R::Partial);
    assert(add(datagram(7, 0, 3, 1440, 1)) == R::Complete);
    assert(f.pixels()[0] == 1 && f.pixels()[1440] == 2 && f.pixels()[3071] == 3);

    // only the changed part
    assert(add(datagram(8, 1, 1, 1440, 9)) == R::Complete && !lost);
    assert(f.pixels()[0] == 1 && f.pixels()[1440] == 9);

    // late and repeated ones change nothing
    assert(add(datagram(7, 0, 3, 1440, 50)) == R::Ignored);
    assert(add(datagram(8, 0, 1, 1440, 50)) == R::Ignored);
    assert(f.pixels()[0] == 1);

    // an incomplete frame is reported with the next one
    assert(add(datagram(9, 0, 2, 1440, 4)) == R::Partial);
    assert(add(datagram(10, 0, 1, 1440, 5)) == R::Complete && lost);

    // the counter wraps
    f.reset();
    assert(add(datagram(65535, 0, 1, 1440, 6)) == R::Complete);
    assert(add(datagram(0, 0, 1, 1440, 7)) == R::Complete && !lost);

    // nothing outside the frame
    assert(add(datagram(1, 3, 1, 1440, 1)) == R::Ignored);
    assert(add(datagram(1, 2, 1, 1440, 1)) == R::Ignored);
    assert(add(datagram(1, 0, 0, 1440, 1)) == R::Ignored);
    assert(add(datagram(1, 0, 1, 100, 1)) == R::Ignored);
    assert(add(datagram(1, 0, 1, 1440, 1, 64, 32)) == R::WrongSize);
    assert(add({'V', 'P', 'X', 'R'}) == R::Ignored);

    Config c;
    assert(c.set("rows", "32") && c.rows == 32);
    assert(!c.set("rows", "32x") && !c.set("rows", "") && !c.set("rows", "999") && !c.set("nope", "1"));
    assert(c.set("rgb", "GBR") && !c.set("rgb", "RRR"));
    assert(!c.set("name", "a\"b") && !c.set("name", "<b>") && !c.set("name", "a\nb") && c.set("name", "Hallway"));
    std::puts("ok");
}
