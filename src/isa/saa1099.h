#pragma once
// Philips SAA1099 -- microprocessor controlled stereo sound generator.
//
// Six square-wave tone channels, each with independent 4-bit left/right
// amplitude, 8-bit frequency and 3-bit octave. Two noise generators
// (one per channel triple) and two envelope generators.
//
// Register layout (Philips datasheet):
//   0x00-0x05  amplitude channel 0-5: bits 0-3 left, bits 4-7 right
//   0x08-0x0D  frequency channel 0-5 (8 bit)
//   0x10-0x12  octave: bits 0-2 even channel, bits 4-6 odd channel
//   0x14       frequency enable, one bit per channel
//   0x15       noise enable, one bit per channel
//   0x16       noise generator params: bits 0-1 gen 0, bits 4-5 gen 1
//   0x18-0x19  envelope generator 0/1:
//              b0 reverse right, b1-3 mode, b4 3-bit resolution,
//              b5 external clock, b7 enable
//   0x1C       b0 all channels enable, b1 sync and reset generators
//
// Tone period is (511 - frequency) << (8 - octave) master clock cycles
// per half wave. The generator is clocked in units of clock_divider (256)
// master cycles, which is also the sample rate of the output stream:
// 7159090 / 256 = 27965 Hz on a Game Blaster.
//
// Behaviour follows the MAME saa1099 device (Juergen Buchmueller,
// Manuel Abadia), which is the reference implementation used by DOSBox
// and DOSBox-X. Kept free of any host audio or bus concepts so it can be
// unit tested and serialized on its own.

#include <cereal/cereal.hpp>
#include <cstdint>

namespace bench {

class SAA1099 {
public:
    // Master clock cycles consumed per generated sample.
    static constexpr int CLOCK_DIVIDER = 256;

    SAA1099() { reset(); }

    void reset() {
        for (int i = 0; i < 6; ++i) {
            channel_[i] = Channel{};
            // Envelope factor 16 means "no envelope" (unity gain).
            channel_[i].envelope[0] = 16;
            channel_[i].envelope[1] = 16;
        }
        for (int i = 0; i < 2; ++i) {
            noise_[i] = Noise{};
            noise_params_[i] = 0;
            env_enable_[i] = false;
            env_reverse_right_[i] = false;
            env_mode_[i] = 0;
            env_bits_[i] = false;
            env_clock_[i] = false;
            env_step_[i] = 0;
        }
        all_ch_enable_ = false;
        sync_state_ = false;
        selected_reg_ = 0;
    }

    // Address register write (odd port on the Game Blaster).
    void control_w(uint8_t data) {
        selected_reg_ = data & 0x1F;
        if (selected_reg_ == 0x18 || selected_reg_ == 0x19) {
            // Selecting an envelope register clocks the externally
            // clocked envelope generators.
            if (env_clock_[0]) envelope_clock(0);
            if (env_clock_[1]) envelope_clock(1);
        }
    }

    // Data register write (even port on the Game Blaster).
    void data_w(uint8_t data) {
        const int reg = selected_reg_;
        switch (reg) {
        case 0x00: case 0x01: case 0x02:
        case 0x03: case 0x04: case 0x05: {
            const int ch = reg & 7;
            channel_[ch].amplitude[0] = AMPLITUDE[data & 0x0F];
            channel_[ch].amplitude[1] = AMPLITUDE[(data >> 4) & 0x0F];
            break;
        }
        case 0x08: case 0x09: case 0x0A:
        case 0x0B: case 0x0C: case 0x0D:
            channel_[reg & 7].frequency = data;
            break;
        case 0x10: case 0x11: case 0x12: {
            const int ch = (reg - 0x10) << 1;
            channel_[ch + 0].octave = data & 0x07;
            channel_[ch + 1].octave = (data >> 4) & 0x07;
            break;
        }
        case 0x14:
            for (int ch = 0; ch < 6; ++ch)
                channel_[ch].freq_enable = ((data >> ch) & 1) != 0;
            break;
        case 0x15:
            for (int ch = 0; ch < 6; ++ch)
                channel_[ch].noise_enable = ((data >> ch) & 1) != 0;
            break;
        case 0x16:
            noise_params_[0] = data & 0x03;
            noise_params_[1] = (data >> 4) & 0x03;
            break;
        case 0x18: case 0x19: {
            const int ch = reg - 0x18;
            env_reverse_right_[ch] = (data & 0x01) != 0;
            env_mode_[ch] = (data >> 1) & 0x07;
            env_bits_[ch] = (data & 0x10) != 0;
            env_clock_[ch] = (data & 0x20) != 0;
            env_enable_[ch] = (data & 0x80) != 0;
            env_step_[ch] = 0;
            // Apply the new setting immediately: disabling an envelope
            // must restore unity gain even with no further clocking.
            envelope_apply(ch);
            break;
        }
        case 0x1C:
            all_ch_enable_ = (data & 0x01) != 0;
            sync_state_ = (data & 0x02) != 0;
            if (sync_state_) {
                for (int i = 0; i < 6; ++i) {
                    channel_[i].level = 0;
                    channel_[i].counter = channel_[i].period();
                }
            }
            break;
        default:
            break;
        }
    }

    // Generate one stereo sample. Advances all generators by
    // CLOCK_DIVIDER master clock cycles. Output is the raw channel sum:
    // up to 6 channels * 32767, so the caller must scale by 6 (and by 2
    // again when summing the two chips of a Game Blaster).
    void tick_sample(int32_t& out_left, int32_t& out_right) {
        if (!all_ch_enable_) {
            out_left = 0;
            out_right = 0;
            return;
        }

        // Noise generator rate. Params 0-2 are fixed divisors; param 3
        // slaves the noise clock to the tone generator of channel 0/3.
        for (int n = 0; n < 2; ++n) {
            noise_[n].freq = (noise_params_[n] == 3)
                                 ? (int)channel_[n * 3].period()
                                 : (256 << noise_params_[n]);
        }

        int32_t left = 0;
        int32_t right = 0;

        for (int ch = 0; ch < 6; ++ch) {
            Channel& c = channel_[ch];
            while (c.counter <= 0) {
                c.counter += (int)c.period();
                c.level ^= 1;
                // Envelope generators are clocked by the tone generator
                // of channel 1 / channel 4 when not externally clocked.
                if (ch == 1 && !env_clock_[0]) envelope_clock(0);
                if (ch == 4 && !env_clock_[1]) envelope_clock(1);
            }
            c.counter -= CLOCK_DIVIDER;

            // level: 0 = off, 1 = full amplitude, 2 = half amplitude.
            uint8_t level = 0;
            const uint8_t noise_out = (uint8_t)(noise_[ch / 3].level & 1);
            const uint8_t tone_out = (uint8_t)(c.level & 1);
            if (c.noise_enable) {
                if (c.freq_enable)
                    level = noise_out ? (uint8_t)(tone_out << 1) : tone_out;
                else
                    level = noise_out;
            } else if (c.freq_enable) {
                level = tone_out;
            }

            if (level > 0) {
                left += c.amplitude[0] * c.envelope[0] / 16 / level;
                right += c.amplitude[1] * c.envelope[1] / 16 / level;
            }
        }

        // Noise shift registers: polynomial x^18 + x^11 + x (0x20400).
        for (int n = 0; n < 2; ++n) {
            while (noise_[n].counter <= 0) {
                noise_[n].counter += noise_[n].freq;
                if (((noise_[n].level & 0x20000) == 0) !=
                    ((noise_[n].level & 0x0400) == 0))
                    noise_[n].level = (noise_[n].level << 1) | 1;
                else
                    noise_[n].level <<= 1;
            }
            noise_[n].counter -= CLOCK_DIVIDER;
        }

        out_left = left;
        out_right = right;
    }

    bool enabled() const { return all_ch_enable_; }

    template <class Archive> void serialize(Archive& ar) {
        for (int i = 0; i < 6; ++i) {
            ar(channel_[i].frequency, channel_[i].freq_enable,
               channel_[i].noise_enable, channel_[i].octave,
               channel_[i].amplitude[0], channel_[i].amplitude[1],
               channel_[i].envelope[0], channel_[i].envelope[1],
               channel_[i].counter, channel_[i].level);
        }
        for (int i = 0; i < 2; ++i)
            ar(noise_[i].counter, noise_[i].freq, noise_[i].level);
        ar(cereal::binary_data(noise_params_, sizeof(noise_params_)),
           cereal::binary_data(env_enable_, sizeof(env_enable_)),
           cereal::binary_data(env_reverse_right_, sizeof(env_reverse_right_)),
           cereal::binary_data(env_mode_, sizeof(env_mode_)),
           cereal::binary_data(env_bits_, sizeof(env_bits_)),
           cereal::binary_data(env_clock_, sizeof(env_clock_)),
           cereal::binary_data(env_step_, sizeof(env_step_)));
        ar(all_ch_enable_, sync_state_, selected_reg_);
    }

private:
    struct Channel {
        uint8_t frequency = 0;
        bool freq_enable = false;
        bool noise_enable = false;
        uint8_t octave = 0;
        uint16_t amplitude[2] = {0, 0};
        uint8_t envelope[2] = {16, 16};   // 0-15, or 16 for "no envelope"
        int counter = 0;
        uint8_t level = 0;
        // Master clock cycles per half wave.
        uint32_t period() const {
            return (uint32_t)(511 - frequency) << (8 - octave);
        }
    };

    struct Noise {
        int counter = 0;
        int freq = 0;
        uint32_t level = 0xFFFFFFFFu;     // polynomial shift register
    };

    // Advance an envelope generator one step, then apply it.
    void envelope_clock(int ch) {
        if (env_enable_[ch]) {
            // Step 0..63, then loop within the upper half (32..63).
            env_step_[ch] = (uint8_t)(((env_step_[ch] + 1) & 0x3F) |
                                      (env_step_[ch] & 0x20));
        }
        envelope_apply(ch);
    }

    // Write the current envelope value into the channel triple.
    void envelope_apply(int ch) {
        uint8_t l, r;
        if (env_enable_[ch]) {
            uint8_t mask = 15;
            if (env_bits_[ch]) mask &= (uint8_t)~1;  // 3-bit resolution
            const uint8_t v = (uint8_t)(ENVELOPE[env_mode_[ch]][env_step_[ch]] & mask);
            l = v;
            r = env_reverse_right_[ch]
                    ? (uint8_t)((15 - ENVELOPE[env_mode_[ch]][env_step_[ch]]) & mask)
                    : v;
        } else {
            l = r = 16;  // envelope off: unity gain
        }
        for (int i = 0; i < 3; ++i) {
            channel_[ch * 3 + i].envelope[0] = l;
            channel_[ch * 3 + i].envelope[1] = r;
        }
    }

    static constexpr uint16_t AMPLITUDE[16] = {
         0 * 32767 / 16,  1 * 32767 / 16,  2 * 32767 / 16,  3 * 32767 / 16,
         4 * 32767 / 16,  5 * 32767 / 16,  6 * 32767 / 16,  7 * 32767 / 16,
         8 * 32767 / 16,  9 * 32767 / 16, 10 * 32767 / 16, 11 * 32767 / 16,
        12 * 32767 / 16, 13 * 32767 / 16, 14 * 32767 / 16, 15 * 32767 / 16,
    };

    // Eight envelope shapes, 64 steps each.
    static constexpr uint8_t ENVELOPE[8][64] = {
        // 0: zero amplitude
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        // 1: maximum amplitude
        {15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
         15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
         15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
         15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15 },
        // 2: single decay
        {15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        // 3: repetitive decay
        {15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 },
        // 4: single triangular
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        // 5: repetitive triangular
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
          0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
         15,14,13,12,11,10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 },
        // 6: single attack
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        // 7: repetitive attack
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
          0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
          0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
          0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15 },
    };

    Channel channel_[6];
    Noise noise_[2];
    uint8_t noise_params_[2] = {0, 0};
    bool env_enable_[2] = {false, false};
    bool env_reverse_right_[2] = {false, false};
    uint8_t env_mode_[2] = {0, 0};
    bool env_bits_[2] = {false, false};
    bool env_clock_[2] = {false, false};
    uint8_t env_step_[2] = {0, 0};
    bool all_ch_enable_ = false;
    bool sync_state_ = false;
    uint8_t selected_reg_ = 0;
};

} // namespace bench
