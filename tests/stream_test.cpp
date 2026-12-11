#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <string>

#include "../src/config.h"
#include "../src/pcm.h"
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

static std::vector<uint8_t> sound(uint32_t index, int frames, int16_t value, bool first = false) {
    std::vector<uint8_t> p = {'P', 'T', 'O', 'N', 0, 0, 0, 0};
    for (int k = 0; k < 4; k++) p.push_back(uint8_t(index >> (8 * k)));
    p.insert(p.end(), {uint8_t(first), 0, 0, 0});
    for (int k = 0; k < frames * 2; k++) {
        p.push_back(uint8_t(value));
        p.push_back(uint8_t(value >> 8));
    }
    return p;
}

static void testSound() {
    PcmQueue q;
    int16_t out[2000];
    const auto push = [&q](const std::vector<uint8_t> &p) {
        assert(PcmQueue::isSound(p.data(), p.size()));
        q.push(p.data(), p.size());
    };
    push(sound(0, 360, -5, true));
    push(sound(360, 360, 6));
    push(sound(360, 360, 9));  // a copy
    assert(q.frames() == 720 && q.take(out, 1000) == 720 && out[0] == -5 && out[719] == -5 && out[720] == 6);

    push(sound(1080, 360, 7));  // 720 is lost: silence in its place
    assert(q.lost == 1 && q.take(out, 1000) == 720 && out[0] == 0 && out[720] == 7);

    push(sound(1440, 360, 8));
    push(sound(0, 360, 1, true));  // a new stream drops the old one
    assert(q.take(out, 1000) == 360 && out[0] == 1);

    push(sound(0xffffff00u, 256, 1, true));  // the index wraps
    push(sound(0, 100, 2));
    assert(q.frames() == 356);
    for (uint32_t k = 0; k < 100; k++) push(sound(100 + k * 360, 360, 3));
    assert(q.frames() == PcmQueue::MaxFrames && q.overruns > 0);
    assert(!PcmQueue::isSound(reinterpret_cast<const uint8_t *>("PTON"), 4));
}

int main() {
    testSound();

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
    assert(c.set("sound", "plughw:CARD=Go,DEV=0") && c.set("sound", "off"));
    assert(!c.set("sound", "file:x,raw") && !c.set("sound", "plughw:0|id") && !c.set("sound", ""));
    std::puts("ok");
}
