#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// Intel 8253-5 Programmable Interval Timer.
//
// 24-pin DIP. Three independent 16-bit down-counters, each with CLK,
// GATE, and OUT pins. Programmed via data bus using ~CS, ~RD, ~WR.
//
// Each call to on_cycle() is exactly one full PIT clock cycle.
// The bidir lambda (sampled before evaluate) determines what the PIT does:
//   Input  (~CS+~WR low): read data from bus, handle write
//   Output (~CS+~RD low): drive data bus with counter value
//   HiZ:                  just tick counters
// After handling any bus operation, all channels tick once.
//
// Counter modes:
//   Mode 0: Interrupt on terminal count
//   Mode 1: Hardware retriggerable one-shot
//   Mode 2: Rate generator (periodic pulse)
//   Mode 3: Square wave generator
//   Mode 4: Software triggered strobe
//   Mode 5: Hardware triggered strobe
class IC_8253 : public CallbackComponent {
public:
    IC_8253();

    void install(Socket& socket);

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        for (int i = 0; i < 3; ++i)
            ar(channels_[i].mode, channels_[i].bcd, channels_[i].rw_mode,
               channels_[i].programmed, channels_[i].count, channels_[i].reload,
               channels_[i].latch, channels_[i].latched,
               channels_[i].load_lsb_pending, channels_[i].load_lsb_value,
               channels_[i].read_msb_next, channels_[i].out, channels_[i].gate,
               channels_[i].counting, channels_[i].loaded, channels_[i].null_count);
        ar(data_bus_driven_, write_pending_, read_pending_, wr_prev_, rd_prev_,
           pit_timer_);
    }

    // Debug accessors for channel state
    struct ChannelInfo {
        uint8_t mode; uint8_t rw_mode; uint32_t count; uint32_t reload;
        bool out; bool gate; bool counting; bool loaded; bool null_count;
    };
    ChannelInfo channel_info(int ch) const {
        auto& c = channels_[ch];
        return {c.mode, c.rw_mode, c.count, c.reload,
                c.out, c.gate, c.counting, c.loaded, c.null_count};
    }

    struct Pins {
        Pin out[3];
        Pin clk[3];
        Pin gate[3];
        Pin data[8];
        Pin a0, a1;
        Pin cs, rd, wr;
    };

    // =========================================================================
    // One call = one full PIT clock cycle.
    // Bidir lambda already set the bus direction before we get here.
    // =========================================================================

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        bool cs_low = p.cs.level() == Level::Low;
        bool wr_low = p.wr.level() == Level::Low;
        bool rd_low = p.rd.level() == Level::Low;

        if (read_pending_ || write_pending_)
        {
            if (read_pending_) {
                handle_read(p);
                read_pending_ = false;
            }

            if (write_pending_) {
                handle_write(p);
                write_pending_ = false;
            }
        } else if ((rd_low && !rd_prev_) || (wr_low && !wr_prev_)) {
            // Edge detection: only trigger on falling edge of ~RD/~WR.
            if (rd_low && !rd_prev_) {
                read_pending_ = true;
            }
            if (wr_low && !wr_prev_) {
                write_pending_ = true;
            }
        } else if (data_bus_driven_ && !rd_low) {
            release_data_bus(p);
        }
        wr_prev_ = wr_low;
        rd_prev_ = rd_low;

        // PIT runs at 1/4 system CLK
        if (pit_timer_ % 4 == 0)
        {
            for (int i = 0; i < 3; ++i)
                channels_[i].gate = p.gate[i].level() == Level::High;

            for (int i = 0; i < 3; ++i)
                tick(p, i);
        }

        ++pit_timer_;
    }

    // Direction of the D0-D7 block (see install()). Inlined by compiled
    // DAG code; the direction lambda calls it with pins_.
    __forceinline BidirDir dir_data(const Pins& p) const {
        if (p.cs.level() != Level::Low) return BidirDir::HiZ;
        if (p.rd.level() == Level::Low) return BidirDir::Output;
        if (p.wr.level() == Level::Low) return BidirDir::Input;
        return BidirDir::HiZ;
    }

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

private:
    struct Channel {
        uint8_t mode = 0;
        bool bcd = false;
        uint8_t rw_mode = 0;       // 1=LSB, 2=MSB, 3=LSB+MSB
        bool programmed = false;

        uint32_t count = 0;        // Current counting element
        uint32_t reload = 0;       // Reload value (0 from software = 65536)
        uint16_t latch = 0;        // Latched count for reading
        bool latched = false;

        bool load_lsb_pending = false;
        uint8_t load_lsb_value = 0;
        bool read_msb_next = false;

        bool out = false;
        bool gate = true;
        bool counting = false;
        bool loaded = false;
        bool null_count = true;
    };

    // =========================================================================
    // Bus write
    // =========================================================================

    void handle_write(const Pins& p) {
        uint8_t data = 0;
        for (int i = 0; i < 8; ++i) {
            if (p.data[i].level() == Level::High)
                data |= (1 << i);
        }

        bool a0 = p.a0.level() == Level::High;
        bool a1 = p.a1.level() == Level::High;
        int addr = (a1 ? 2 : 0) | (a0 ? 1 : 0);


        if (addr == 3)
            write_control(p, data);
        else
            write_counter(p, addr, data);
    }

    // =========================================================================
    // Bus read
    // =========================================================================

    void handle_read(const Pins& p) {
        bool a0 = p.a0.level() == Level::High;
        bool a1 = p.a1.level() == Level::High;
        int addr = (a1 ? 2 : 0) | (a0 ? 1 : 0);

        if (addr < 3) {
            uint8_t val = read_counter(addr);
            drive_data_bus(p, val);
        }
    }

    // =========================================================================
    // Control word
    // =========================================================================

    void write_control(const Pins& p, uint8_t value) {
        int ch = (value >> 6) & 3;
        if (ch == 3) return;  // Read-back (8254 only)

        int rw = (value >> 4) & 3;
        if (rw == 0) {
            // Counter latch command.
            if (!channels_[ch].latched) {
                channels_[ch].latch = channels_[ch].count;
                channels_[ch].latched = true;
                channels_[ch].read_msb_next = false;
            }
            return;
        }

        Channel& c = channels_[ch];
        c.mode = (value >> 1) & 7;
        if (c.mode > 5) c.mode &= 3;
        c.bcd = (value & 1) != 0;
        c.rw_mode = rw;
        c.programmed = true;
        c.counting = false;
        c.loaded = false;
        c.null_count = true;
        c.load_lsb_pending = false;
        c.read_msb_next = false;
        c.latched = false;

        switch (c.mode) {
            case 0: c.out = false; break;
            case 1: c.out = true;  break;
            case 2: c.out = true;  break;
            case 3: c.out = true;  break;
            case 4: c.out = true;  break;
            case 5: c.out = true;  break;
        }
        update_out(p, ch);

    }

    // =========================================================================
    // Counter load
    // =========================================================================

    void write_counter(const Pins& p, int ch, uint8_t value) {
        Channel& c = channels_[ch];
        if (!c.programmed) return;

        // Mode 0, 8253 datasheet:
        //   "Write 1st byte stops the current counting."
        //   "Write 2nd byte starts the new count."
        //   OUT is set LOW on any data write (creates the edge for next TC).
        bool first_byte = (c.rw_mode != 3) || !c.load_lsb_pending;
        if (c.mode == 0 && first_byte) {
            c.out = false;
            update_out(p, ch);
            c.counting = false;
        }

        switch (c.rw_mode) {
            case 1:
                c.reload = value ? value : 256;
                c.loaded = true;
                c.null_count = true;
                c.counting = true;
                break;
            case 2: {
                uint16_t raw = static_cast<uint16_t>(value) << 8;
                c.reload = raw ? raw : 65536;
                c.loaded = true;
                c.null_count = true;
                c.counting = true;
                break;
            }
            case 3:
                if (!c.load_lsb_pending) {
                    c.load_lsb_value = value;
                    c.load_lsb_pending = true;
                } else {
                    uint16_t raw = (static_cast<uint16_t>(value) << 8) | c.load_lsb_value;
                    c.reload = raw ? raw : 65536;
                    c.load_lsb_pending = false;
                    c.loaded = true;
                    c.null_count = true;
                    c.counting = true;
                }
                break;
        }
    }

    // =========================================================================
    // Counter read
    // =========================================================================

    uint8_t read_counter(int ch) {
        Channel& c = channels_[ch];
        uint16_t val = c.latched ? c.latch : c.count;

        uint8_t result = 0;
        switch (c.rw_mode) {
            case 1:
                result = val & 0xFF;
                c.latched = false;
                break;
            case 2:
                result = (val >> 8) & 0xFF;
                c.latched = false;
                break;
            case 3:
                if (!c.read_msb_next) {
                    result = val & 0xFF;
                    c.read_msb_next = true;
                } else {
                    result = (val >> 8) & 0xFF;
                    c.read_msb_next = false;
                    c.latched = false;
                }
                break;
        }
        return result;
    }

    // =========================================================================
    // Tick -- one PIT clock cycle per channel
    // =========================================================================

    __forceinline void tick(const Pins& p, int ch) {
        Channel& c = channels_[ch];
        if (!c.programmed || !c.loaded) return;

        // Transfer reload -> count on first tick after load.
        if (c.null_count) {
            c.count = c.reload;
            c.null_count = false;
        }

        if (!c.counting) return;

        switch (c.mode) {
            case 0:
                // Interrupt on terminal count.
                // GATE low suspends counting.
                if (!c.gate) return;
                c.count = decrement(c.count, c.bcd);
                if (c.count == 0) {
                    c.out = true;
                    update_out(p, ch);
                }
                break;

            case 1:
                // Hardware retriggerable one-shot.
                // GATE rising edge reloads (handled in gate sampling).
                // Counts regardless of GATE level.
                c.count = decrement(c.count, c.bcd);
                if (c.count == 0) {
                    c.out = true;
                    c.counting = false;
                    update_out(p, ch);
                }
                break;

            case 2:
                // Rate generator.
                // GATE low suspends counting, forces OUT high.
                if (!c.gate) {
                    if (!c.out) { c.out = true; update_out(p, ch); }
                    return;
                }
                c.count = decrement(c.count, c.bcd);
                if (c.count == 1) {
                    c.out = false;
                    update_out(p, ch);
                } else if (c.count == 0) {
                    c.out = true;
                    c.count = c.reload;
                    update_out(p, ch);
                }
                break;

            case 3:
                // Square wave generator.
                // GATE low suspends counting, forces OUT high.
                if (!c.gate) {
                    if (!c.out) { c.out = true; update_out(p, ch); }
                    return;
                }
                // Decrements by 2 each tick. Toggle OUT when count expires.
                c.count -= 2;
                if (static_cast<int32_t>(c.count) <= 0) {
                    c.out = !c.out;
                    c.count = c.reload;
                    update_out(p, ch);
                }
                break;

            case 4:
                // Software triggered strobe.
                // GATE low suspends counting.
                if (!c.gate) return;
                c.count = decrement(c.count, c.bcd);
                if (c.count == 0) {
                    c.out = false;
                    update_out(p, ch);
                } else if (!c.out) {
                    c.out = true;
                    c.counting = false;
                    update_out(p, ch);
                }
                break;

            case 5:
                // Hardware triggered strobe.
                // Counts regardless of GATE level.
                c.count = decrement(c.count, c.bcd);
                if (c.count == 0) {
                    c.out = false;
                    update_out(p, ch);
                } else if (!c.out) {
                    c.out = true;
                    c.counting = false;
                    update_out(p, ch);
                }
                break;
        }
    }

    // =========================================================================
    // Helpers
    // =========================================================================

    uint32_t decrement(uint32_t val, bool bcd) {
        if (!bcd)
            return val - 1;
        if (val == 0) return 0x9999;
        uint16_t result = 0;
        int borrow = 1;
        for (int i = 0; i < 4; ++i) {
            int digit = (val >> (i * 4)) & 0xF;
            digit -= borrow;
            if (digit < 0) { digit += 10; borrow = 1; }
            else borrow = 0;
            result |= (digit & 0xF) << (i * 4);
        }
        return result;
    }

    __forceinline void update_out(const Pins& p, int ch) {
        // Channel 1 drives DRQ0 for DMA refresh. Suppress it to avoid
        // refresh cycles complicating the DAG permutation ordering.
        if (ch == 1) return;
        p.out[ch].drive(channels_[ch].out ? Level::High : Level::Low);
    }

    __forceinline void drive_data_bus(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i)
            p.data[i].drive((value & (1 << i)) ? Level::High : Level::Low);
        data_bus_driven_ = true;
    }

    __forceinline void release_data_bus(const Pins& p) {
        if (data_bus_driven_) {
            for (int i = 0; i < 8; ++i) {
                Pin d = p.data[i];   // release() is non-const
                d.release();
            }
            data_bus_driven_ = false;
        }
    }

    Channel channels_[3];

    Pins pins_{};
    Pin pin_vcc_;

    bool data_bus_driven_ = false;
    bool write_pending_ = false;
    bool read_pending_ = false;
    bool wr_prev_ = false;  // ~WR was low last cycle
    bool rd_prev_ = false;  // ~RD was low last cycle

    uint64_t pit_timer_ = 0;

    BENCH_CG_PINS(false)
};

} // namespace bench
