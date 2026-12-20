#pragma once
// Creative Music System / Game Blaster (Creative Labs CT-1300B).
//
// Two Philips SAA1099 sound generators (marked CMS-301 on retail cards),
// giving 12 square-wave voices with per-voice stereo amplitude, two noise
// generators and two envelope generators per chip.
//
// Both chips are clocked at 7.159 MHz -- exactly half the ISA bus OSC
// (14.318 MHz) -- so the card is paced against the bus OSC reference
// rather than any assumed CPU rate, the same way the SixPakPlus UART
// crystal is handled.
//
// I/O map, 16 ports from a jumper-selected base (210/220/230/240/250/260,
// default 220):
//   2x0  W  SAA1099 #1 (left pair)  data
//   2x1  W  SAA1099 #1 (left pair)  address
//   2x2  W  SAA1099 #2 (right pair) data
//   2x3  W  SAA1099 #2 (right pair) address
//   2x4  R  always 0x7F -- fixed identification byte
//   2x6  W  CT-1302 detection latch
//   2x7  W  CT-1302 detection latch
//   2xA  R  CT-1302 detection latch readback
//   2xB  R  CT-1302 detection latch readback
//
// Detection: one latch, written at 2x6 or 2x7 and read back at 2xA or
// 2xB. Port 2x4 independently reads 0x7F. Taken from Creative's own
// software (disassembled):
//   TESTCARD.EXE 1.00  out 2x7 <- 5Ah, in 2xA, must be 5Ah; later
//                      out 2x6 <- (x xor 5Ah), in 2xA, must match.
//   CMSDRV.COM 3.10    out 2x7 <- checksum of its own code, in 2xB,
//                      must be A0h.
//
// The SAA1099s themselves are write-only.
//
// Rendering: the chips generate finished stereo samples at their own
// 7159090/256 = 27965 Hz rate; each sample pair is summed across the two
// chips and pushed to a CMSAudio ring, which resamples to the host rate
// on the audio thread. No float math in the DAG.

#include "isa/isa_card.h"
#include "isa/isa_bus.h"
#include "isa/saa1099.h"
#include "audio/cms_audio.h"
#include "core/component.h"
#include <cereal/cereal.hpp>
#include <spdlog/spdlog.h>
#include <cstdint>
#include <vector>

namespace bench {

class ISA_CMS final : public ISA_Card, public Component {
public:
    // base: jumper-selected I/O base (0x210/0x220/0x230/0x240/0x250/0x260).
    explicit ISA_CMS(uint16_t base = 0x220)
        : Component("GameBlaster"), base_(base) {}

    const std::string& card_name() const override { return name_; }

    // Attach the host audio sink. Not owned, not serialized.
    void connect_audio(CMSAudio* audio) { audio_ = audio; }

    // Tests: record every sample pair the card produces, in order.
    void capture_to(std::vector<CMSRing::Frame>* out) { capture_ = out; }

    // --- Component overrides (clocked by ISA_Bus) ---
    void power_on() override { on_power_on(); }
    void power_off() override {}
    bool is_powered() const override { return true; }

    void on_cycle(Fiber) override { advance(1); }

    // Catch-up clocked: the card drives no bus line by itself, so only
    // its port handlers and the audio stream can observe it. The bus
    // advances it before every port access and at least every
    // ISA_Bus::LAZY_MAX_CLKS.
    bool lazy_clocked() const override { return true; }
    uint64_t advance(uint64_t clks) override {
        // The card's own 7.159 MHz clock (OSC/2) free-runs against the
        // bus; pace it as a ratio to the bus OSC reference (3 OSC per
        // CLK). Integer only -- no assumed CPU rate, no float in the DAG.
        xtal_acc_ += clks * ISA_Bus::OSC_PER_CLK * (uint64_t)XTAL_HZ;
        uint32_t chip_cycles = (uint32_t)(xtal_acc_ / ISA_Bus::OSC_HZ);
        xtal_acc_ -= (uint64_t)chip_cycles * ISA_Bus::OSC_HZ;
        if (!chip_cycles) return UINT64_MAX;

        // Each generated sample consumes CLOCK_DIVIDER chip cycles.
        sample_acc_ += chip_cycles;
        while (sample_acc_ >= SAA1099::CLOCK_DIVIDER) {
            sample_acc_ -= SAA1099::CLOCK_DIVIDER;
            int32_t l0 = 0, r0 = 0, l1 = 0, r1 = 0;
            saa_[0].tick_sample(l0, r0);
            saa_[1].tick_sample(l1, r1);
            // Sum both chips and bring the result into 16 bits. Each
            // chip peaks at 6 voices of up to 32767, so the sum peaks
            // at 32767*12; dividing by 12 uses the whole int16 range
            // without clipping. The audio thread scales by 1/32767.
            int16_t l = (int16_t)clamp16((l0 + l1) / 12);
            int16_t r = (int16_t)clamp16((r0 + r1) / 12);
            if (audio_)
                audio_->push(l, r);
            if (capture_)
                capture_->push_back(CMSRing::Frame{l, r});
        }
        return UINT64_MAX;
    }
protected:
    void subscribe_to(Signal&) override {}
public:

    void on_power_on() override {
        saa_[0].reset();
        saa_[1].reset();
        detect_latch_ = 0xFF;
        xtal_acc_ = 0;
        sample_acc_ = 0;
    }

    // --- ISA_Card overrides ---
    bool claims_port(uint16_t port) override {
        return port >= base_ && port < (uint16_t)(base_ + 16);
    }
    bool claims_mmio(uint32_t) override { return false; }

    uint8_t on_io_read(uint16_t port) override {
        uint8_t v;
        switch (port - base_) {
        case 0x4:
            // Fixed identification byte -- the CT-1302 signature.
            v = 0x7F;
            break;
        case 0xA:
        case 0xB:
            // The byte last written to 2x6/2x7.
            v = detect_latch_;
            break;
        default:
            // The SAA1099s are write-only; the bus floats high.
            v = 0xFF;
            break;
        }
        if (io_log_)
            spdlog::info("[CMS] IN  {:03X} -> {:02X}", port, v);
        return v;
    }

    void on_io_write(uint16_t port, uint8_t val) override {
        if (io_log_)
            spdlog::info("[CMS] OUT {:03X} <- {:02X}", port, val);
        switch (port - base_) {
        case 0x0: saa_[0].data_w(val);    break;
        case 0x1: saa_[0].control_w(val); break;
        case 0x2: saa_[1].data_w(val);    break;
        case 0x3: saa_[1].control_w(val); break;
        case 0x6:
        case 0x7:
            detect_latch_ = val;
            break;
        default:
            break;
        }
    }

    // Temporary: log every I/O access to this card.
    void set_io_log(bool on) { io_log_ = on; }

    uint8_t on_mmio_read(uint32_t) override { return 0xFF; }
    void    on_mmio_write(uint32_t, uint8_t) override {}

    void card_save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void card_load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(base_, detect_latch_, xtal_acc_, sample_acc_);
        saa_[0].serialize(ar);
        saa_[1].serialize(ar);
    }

    uint16_t io_base() const { return base_; }

private:
    // Both SAA1099s run at half the bus oscillator.
    static constexpr uint32_t XTAL_HZ = ISA_Bus::OSC_HZ / 2;  // 7159090

    static int32_t clamp16(int32_t v) {
        return (v < -32768) ? -32768 : (v > 32767) ? 32767 : v;
    }

    std::string name_{"Game Blaster"};
    uint16_t base_;
    SAA1099 saa_[2];          // [0] = ports 2x0/2x1, [1] = ports 2x2/2x3
    uint8_t detect_latch_ = 0xFF;   // CT-1302 latch: written 2x6/2x7, read 2xA/2xB
    uint64_t xtal_acc_ = 0;   // Hz accumulator for the 7.159 MHz clock
    uint32_t sample_acc_ = 0; // chip cycles toward the next sample
    CMSAudio* audio_ = nullptr;
    std::vector<CMSRing::Frame>* capture_ = nullptr;
    bool io_log_ = false;
};

} // namespace bench
