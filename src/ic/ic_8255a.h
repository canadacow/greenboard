#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// Intel 8255A-5 Programmable Peripheral Interface.
//
// 40-pin DIP. Three 8-bit I/O ports (A, B, C) with programmable
// direction. Mode 0 only (the 5150 doesn't use modes 1 or 2).
//
// Pin functions (from BRD, U36 on 5150):
//   Pin  1-4:  PA3, PA2, PA1, PA0  (I/O)
//   Pin  5:    ~RD                  (input, read strobe = ~XIOR)
//   Pin  6:    ~CS                  (input, chip select = ~PPI_CS)
//   Pin  7:    GND
//   Pin  8:    A1                   (input, register select)
//   Pin  9:    A0                   (input, register select)
//   Pin 10-13: PC7, PC6, PC5, PC4  (I/O, upper nibble)
//   Pin 14-17: PC0, PC1, PC2, PC3  (I/O, lower nibble)
//   Pin 18-25: PB0-PB7             (I/O)
//   Pin 26:    VCC                  (+5V)
//   Pin 27-34: D7-D0               (bidirectional data bus)
//   Pin 35:    RESET                (input)
//   Pin 36:    ~WR                  (input, write strobe = ~XIOW)
//   Pin 37-40: PA7, PA6, PA5, PA4  (I/O)
//
// Register select (A1, A0):
//   00: Port A       01: Port B
//   10: Port C       11: Control register (write only)
//
// 5150 usage (control word 0x99):
//   Port A = input (SW1 switches or keyboard scancode)
//   Port B = output (speaker, cassette, keyboard control)
//   Port C upper = input (PCK, IO_CH_CK, T/C2, CASS_DATA_IN)
//   Port C lower = output (directly connected to SW2 on Model B)
//
// Callback IC -- never yields, completes all work in on_cycle().
class IC_8255A : public CallbackComponent {
public:
    IC_8255A();

    void install(Socket& socket);

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(control_, latch_a_, latch_b_, latch_c_,
           pa_input_, pb_input_, pc_upper_input_, pc_lower_input_,
           reset_prev_, wr_prev_, cs_prev_, rd_prev_, write_pending_);
    }

    struct Pins {
        // Data bus pins D0-D7
        Pin d[8];

        // Port A pins (PA0=pin4, PA1=pin3, PA2=pin2, PA3=pin1, PA4=pin40, ..., PA7=pin37)
        Pin pa[8];

        // Port B pins (PB0=pin18 .. PB7=pin25)
        Pin pb[8];

        // Port C pins (PC0=pin14, PC1=pin15, PC2=pin16, PC3=pin17,
        //              PC4=pin13, PC5=pin12, PC6=pin11, PC7=pin10)
        Pin pc[8];

        // Control pins
        Pin cs;      // Pin  6: ~CS
        Pin rd;      // Pin  5: ~RD
        Pin wr;      // Pin 36: ~WR
        Pin a0;      // Pin  9: A0
        Pin a1;      // Pin  8: A1
        Pin reset;   // Pin 35: RESET
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level reset_cur = p.reset.level();
        Level wr_cur = p.wr.level();
        Level cs_cur = p.cs.level();
        Level rd_cur = p.rd.level();

        // RESET rising edge
        if (reset_cur == Level::High && reset_prev_ != Level::High)
            on_reset(p);

        // Bus write: deferred pattern -- data settles one cycle after ~WR+~CS assert.
        if (write_pending_) {
            write_pending_ = false;
            on_bus_write(p);
        } else if ((wr_cur == Level::Low && wr_prev_ != Level::Low && cs_cur == Level::Low) ||
                   (cs_cur == Level::Low && cs_prev_ != Level::Low && wr_cur == Level::Low)) {
            write_pending_ = true;
        }

        // Bus read: ~RD falling while ~CS active
        if (rd_cur == Level::Low && rd_prev_ != Level::Low && cs_cur == Level::Low)
            on_bus_read(p);
        if (cs_cur == Level::Low && cs_prev_ != Level::Low && rd_cur == Level::Low)
            on_bus_read(p);

        // Release data bus when ~RD or ~CS goes inactive
        if ((rd_cur == Level::High && rd_prev_ != Level::High) ||
            (cs_cur == Level::High && cs_prev_ != Level::High))
            release_data(p);

        reset_prev_ = reset_cur;
        wr_prev_ = wr_cur;
        cs_prev_ = cs_cur;
        rd_prev_ = rd_cur;
    }

protected:
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

private:
    __forceinline void on_reset(const Pins& p) {
        // Reset: all ports set to input mode, all latches cleared
        control_ = 0x9B;
        latch_a_ = 0;
        latch_b_ = 0;
        latch_c_ = 0;
        pa_input_ = true;
        pb_input_ = true;
        pc_upper_input_ = true;
        pc_lower_input_ = true;

        write_pending_ = false;

        // Release all port pins (go HiZ since all are now inputs)
        for (int i = 0; i < 8; ++i) {
            Pin pa = p.pa[i];   // release() is non-const
            Pin pb = p.pb[i];
            Pin pc = p.pc[i];
            pa.release();
            pb.release();
            pc.release();
        }

    }

    __forceinline void on_bus_write(const Pins& p) {
        uint8_t data = read_data(p);
        bool a0 = p.a0.level() == Level::High;
        bool a1 = p.a1.level() == Level::High;
        int port = (a1 ? 2 : 0) | (a0 ? 1 : 0);


        switch (port) {
            case 0:  // Port A
                latch_a_ = data;
                if (!pa_input_) write_port_a(p, data);
                break;

            case 1:  // Port B
                latch_b_ = data;
                if (!pb_input_) write_port_b(p, data);
                break;

            case 2:  // Port C
                latch_c_ = data;
                write_port_c(p, data);
                break;

            case 3:  // Control register
                if (data & 0x80) {
                    // Mode set
                    control_ = data;
                    pa_input_       = (data & 0x10) != 0;
                    pc_upper_input_ = (data & 0x08) != 0;
                    pb_input_       = (data & 0x02) != 0;
                    pc_lower_input_ = (data & 0x01) != 0;

                    // Clear output latches
                    latch_a_ = 0;
                    latch_b_ = 0;
                    latch_c_ = 0;

                    // Drive output ports, release input ports
                    if (!pa_input_) write_port_a(p, 0); else {
                        for (int i = 0; i < 8; ++i) {
                            Pin pa = p.pa[i];   // release() is non-const
                            pa.release();
                        }
                    }
                    if (!pb_input_) write_port_b(p, 0); else {
                        for (int i = 0; i < 8; ++i) {
                            Pin pb = p.pb[i];   // release() is non-const
                            pb.release();
                        }
                    }
                    write_port_c(p, 0);  // handles mixed input/output

                } else {
                    // Bit set/reset on Port C
                    int bit = (data >> 1) & 0x07;
                    if (data & 0x01)
                        latch_c_ |= (1 << bit);
                    else
                        latch_c_ &= ~(1 << bit);
                    write_port_c(p, latch_c_);
                }
                break;
        }
    }

    __forceinline void on_bus_read(const Pins& p) {
        bool a0 = p.a0.level() == Level::High;
        bool a1 = p.a1.level() == Level::High;
        int port = (a1 ? 2 : 0) | (a0 ? 1 : 0);

        switch (port) {
            case 0: {
                uint8_t val = pa_input_ ? read_port_a(p) : latch_a_;
                drive_data(p, val);
                break;
            }
            case 1:  drive_data(p, pb_input_ ? read_port_b(p) : latch_b_); break;
            case 2:  drive_data(p, read_port_c(p)); break;
            case 3:  drive_data(p, control_); break;  // some 8255 variants allow reading control
        }
    }

    __forceinline uint8_t read_port_a(const Pins& p) const {
        uint8_t val = 0;
        for (int i = 0; i < 8; ++i) {
            if (p.pa[i].level() == Level::High)
                val |= (1 << i);
        }
        return val;
    }

    __forceinline uint8_t read_port_b(const Pins& p) const {
        uint8_t val = 0;
        for (int i = 0; i < 8; ++i) {
            if (p.pb[i].level() == Level::High)
                val |= (1 << i);
        }
        return val;
    }

    __forceinline uint8_t read_port_c(const Pins& p) const {
        uint8_t val = 0;
        for (int i = 0; i < 8; ++i) {
            bool is_input = (i >= 4) ? pc_upper_input_ : pc_lower_input_;
            if (is_input) {
                // Input: read pin level
                if (p.pc[i].level() == Level::High)
                    val |= (1 << i);
            } else {
                // Output: return latch value
                val |= (latch_c_ & (1 << i));
            }
        }
        return val;
    }

    __forceinline void write_port_a(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i) {
            p.pa[i].drive((value >> i) & 1 ? Level::High : Level::Low);
        }
    }

    __forceinline void write_port_b(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i) {
            p.pb[i].drive((value >> i) & 1 ? Level::High : Level::Low);
        }
    }

    __forceinline void write_port_c(const Pins& p, uint8_t value) {
        // Port C has split direction: upper and lower nibbles independent
        for (int i = 0; i < 4; ++i) {
            if (!pc_lower_input_)
                p.pc[i].drive((value >> i) & 1 ? Level::High : Level::Low);
            else if (pc_lower_input_) {
                Pin pc = p.pc[i];   // release() is non-const
                pc.release();
            }
        }
        for (int i = 4; i < 8; ++i) {
            if (!pc_upper_input_)
                p.pc[i].drive((value >> i) & 1 ? Level::High : Level::Low);
            else if (pc_upper_input_) {
                Pin pc = p.pc[i];   // release() is non-const
                pc.release();
            }
        }
    }

    __forceinline void drive_data(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i) {
            p.d[i].drive((value >> i) & 1 ? Level::High : Level::Low);
        }
    }

    __forceinline void release_data(const Pins& p) {
        for (int i = 0; i < 8; ++i) {
            Pin d = p.d[i];   // release() is non-const
            d.release();
        }
    }

    __forceinline uint8_t read_data(const Pins& p) const {
        uint8_t val = 0;
        for (int i = 0; i < 8; ++i) {
            if (p.d[i].level() == Level::High)
                val |= (1 << i);
        }
        return val;
    }

    Pins pins_{};
    Pin pin_vcc_;    // Pin 26: VCC

    // Internal state
    uint8_t control_ = 0x9B;  // default: all ports input
    uint8_t latch_a_ = 0;     // output latch for port A
    uint8_t latch_b_ = 0;     // output latch for port B
    uint8_t latch_c_ = 0;     // output latch for port C

    // Direction flags (derived from control word)
    bool pa_input_ = true;
    bool pb_input_ = true;
    bool pc_upper_input_ = true;
    bool pc_lower_input_ = true;

    // Edge tracking
    Level reset_prev_ = Level::HiZ;
    Level wr_prev_ = Level::HiZ;
    Level cs_prev_ = Level::HiZ;
    Level rd_prev_ = Level::HiZ;
    bool write_pending_ = false;   // deferred write: data settles one cycle after ~WR falls

    BENCH_CG_PINS(false)
};

} // namespace bench
