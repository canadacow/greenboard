#pragma once
// Game Blaster / CMS audio output -- stereo sample ring + miniaudio playback.
//
// Unlike the PC speaker (which pushes one raw digital bit per system CLK
// and does its analog modeling in the audio callback), the SAA1099 is a
// digital synthesizer: the card generates finished stereo samples at the
// chip's own rate (7.159 MHz / 256 = 27965 Hz) and this class resamples
// them to the host output rate.
//
// Same dynamic rate control approach as PCSpeaker: the consumption rate
// bends +/-0.5% around a target ring fill so host jitter and emulated
// clock drift become inaudible pitch wobble rather than dropouts.
//
// Usage:
//   CMSAudio audio;
//   audio.init();
//   cms_card->connect_audio(&audio);
//   // ... run sim ...
//   audio.shutdown();

#include <atomic>
#include <cstdint>

namespace bench {

// SAA1099 sample rate on a Game Blaster: 7159090 / 256.
static constexpr uint32_t CMS_SAMPLE_RATE = 27965;
// Host playback rate. The ring is resampled from CMS_SAMPLE_RATE to this.
static constexpr uint32_t CMS_OUTPUT_RATE = 48000;

// Lock-free SPSC ring of stereo int16 frames produced by the card.
// 65536 frames at 27965 Hz = ~2.3 s of buffer.
struct CMSRing {
    static constexpr uint32_t SIZE = 65536;  // must be power of 2

    struct Frame { int16_t l, r; };

    Frame* buf = nullptr;
    alignas(64) std::atomic<uint32_t> write{0};
    uint32_t cached_read = 0;                // producer-local copy of read
    alignas(64) std::atomic<uint32_t> read{0};
    alignas(64) std::atomic<uint64_t> drops{0};

    CMSRing() { buf = new Frame[SIZE](); }
    ~CMSRing() { delete[] buf; }

    CMSRing(const CMSRing&) = delete;
    CMSRing& operator=(const CMSRing&) = delete;

    void push(int16_t l, int16_t r) {
        uint32_t w = write.load(std::memory_order_relaxed);
        if (w - cached_read >= SIZE) {
            cached_read = read.load(std::memory_order_acquire);
            if (w - cached_read >= SIZE) {
                // Ring full: drop rather than lap the reader.
                drops.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        buf[w & (SIZE - 1)] = Frame{l, r};
        write.store(w + 1, std::memory_order_release);
    }

    bool pop(Frame& f) {
        uint32_t r = read.load(std::memory_order_relaxed);
        uint32_t w = write.load(std::memory_order_acquire);
        if (r == w) return false;
        f = buf[r & (SIZE - 1)];
        read.store(r + 1, std::memory_order_release);
        return true;
    }

    uint32_t available() const {
        return write.load(std::memory_order_acquire) -
               read.load(std::memory_order_relaxed);
    }
};

class CMSAudio {
public:
    CMSAudio() = default;
    ~CMSAudio();

    CMSAudio(const CMSAudio&) = delete;
    CMSAudio& operator=(const CMSAudio&) = delete;

    bool init(uint32_t sample_rate = CMS_OUTPUT_RATE);
    void shutdown();

    // Called from the card whenever the SAA1099s produce a sample pair.
    void push(int16_t l, int16_t r) { ring_.push(l, r); }

    struct Impl;
private:
    Impl* impl_ = nullptr;
    CMSRing ring_;
};

} // namespace bench
