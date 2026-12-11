// The picture stream ("VPXR"): one UDP datagram carries 1440 bytes of the RGB frame.
//
//   0  'V' 'P' 'X' 'R'
//   4  frame number   u16 big endian
//   6  fragment index u16   position in the frame: index * 1440
//   8  fragments sent u16   how many datagrams belong to this frame (only changed ones are sent)
//  10  width, height  u16 each
//  14  flags          bit 0: key frame (all fragments)
//  15  reserved
//  16  RGB bytes, top row first
//
// Back to the sender, same socket: 'VPXD' 0x04 frame(u16) when the frame is on the wall, 'VPXD' 0x03 when
// part of a frame was lost and the next one has to be complete.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

class FrameAssembler {
public:
    static constexpr size_t Header = 16, Chunk = 1440;
    enum class Result { Ignored, WrongSize, Partial, Complete };

    FrameAssembler(int width, int height) : w_(width), h_(height), fb_(size_t(width) * height * 3) {
        seen_.resize((fb_.size() + Chunk - 1) / Chunk);
    }

    // `lost` is set when this datagram starts a new frame although the previous one was incomplete.
    Result add(const uint8_t *p, size_t n, bool *lost) {
        *lost = false;
        if (n <= Header || std::memcmp(p, "VPXR", 4) != 0) return Result::Ignored;
        const uint16_t frame = be(p + 4), index = be(p + 6), count = be(p + 8);
        if (be(p + 10) != w_ || be(p + 12) != h_) return Result::WrongSize;
        const size_t len = n - Header, off = size_t(index) * Chunk;
        if (index >= seen_.size() || count == 0 || count > seen_.size() || off + len > fb_.size() ||
            len != (off + Chunk <= fb_.size() ? Chunk : fb_.size() - off))
            return Result::Ignored;

        if (!open_ || frame != frame_) {
            const auto ahead = static_cast<int16_t>(frame - frame_);
            if (known_ && ahead < 0 && ahead > -8) return Result::Ignored;  // a late one of an older frame
            if (known_ && frame == frame_) return Result::Ignored;          // a duplicate of the finished frame
            *lost = open_;
            frame_ = frame;
            count_ = count;
            got_ = 0;
            open_ = known_ = true;
            std::fill(seen_.begin(), seen_.end(), false);
        }
        if (seen_[index]) return Result::Ignored;
        seen_[index] = true;
        std::memcpy(fb_.data() + off, p + Header, len);
        if (++got_ < count_) return Result::Partial;
        open_ = false;
        return Result::Complete;
    }

    // A new sender starts with any frame number.
    void reset() { open_ = known_ = false; }

    uint16_t frame() const { return frame_; }
    const std::vector<uint8_t> &pixels() const { return fb_; }

private:
    static uint16_t be(const uint8_t *p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

    const int w_, h_;
    std::vector<uint8_t> fb_;
    std::vector<bool> seen_;
    uint16_t frame_ = 0, count_ = 0, got_ = 0;
    bool open_ = false, known_ = false;
};
