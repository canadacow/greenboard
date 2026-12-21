#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <spdlog/spdlog.h>

namespace bench {

// Intel 8259A Programmable Interrupt Controller.
//
// 28-pin DIP. Manages 8 prioritized interrupt request lines (IR0-IR7)
// and interfaces with the CPU via INT and ~INTA.
//
// Pin functions (from BRD, U2 on 5150):
//   Pin  1: ~CS     (input, chip select from address decode)
//   Pin  2: ~WR     (input, write strobe)
//   Pin  3: ~RD     (input, read strobe)
//   Pin  4-11: D7-D0 (bidirectional data bus)
//   Pin 12-13: CAS0-1 (cascade, NC on 5150 -- single PIC)
//   Pin 14: GND
//   Pin 15: CAS2    (cascade, NC on 5150)
//   Pin 16: ~SP/~EN (slave program / enable buffer)
//   Pin 17: INT     (output, interrupt request to CPU)
//   Pin 18-25: IR0-IR7 (input, interrupt request lines)
//   Pin 26: ~INTA   (input, interrupt acknowledge from 8288)
//   Pin 27: A0      (input, register select)
//   Pin 28: VCC     (+5V)
//
// 5150 configuration: edge-triggered, single PIC (no cascade), master mode.
// BIOS init: ICW1=0x13, ICW2=0x08 (IRQ0=INT 08h), ICW4=0x09 (8086 mode).
//
// Callback IC -- never yields, completes all work in on_cycle().
class IC_8259A : public CallbackComponent {
public:
    IC_8259A();

    void install(Socket& socket);

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(irr_, isr_, imr_, vector_base_, icw1_, icw4_needed_, single_mode_,
           edge_triggered_, auto_eoi_, mode_8086_, ir_prev_, read_isr_,
           inta_count_, inta_level_, init_state_, initialized_,
           wr_prev_, cs_prev_, rd_prev_, inta_prev_, write_latched_);
    }

    // Debug accessors
    uint8_t irr() const { return irr_; }
    uint8_t isr() const { return isr_; }
    uint8_t imr() const { return imr_; }

    struct Pins {
        // Data bus pins (D0-D7)
        Pin d[8];       // D0=pin11, D1=pin10, ..., D7=pin4

        // Input pins
        Pin cs;         // Pin  1: ~CS
        Pin wr;         // Pin  2: ~WR
        Pin rd;         // Pin  3: ~RD
        Pin ir[8];      // Pin 18-25: IR0-IR7
        Pin inta;       // Pin 26: ~INTA
        Pin a0;         // Pin 27: A0

        // Output pins
        Pin intr;       // Pin 17: INT
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level wr_cur   = p.wr.level();
        Level cs_cur   = p.cs.level();
        Level rd_cur   = p.rd.level();
        Level inta_cur = p.inta.level();

        // Quiet gate: chip not selected and no INTA activity, this cycle or
        // last. Every branch in the bus cascade below is provably a no-op:
        // writes/reads need ~CS Low, edge paths need a Low in the prevs,
        // write_latched_ was cleared on the deselect cycle, and
        // release_data() is an empty pin release. Only the IR sampling
        // at the bottom remains live.
        if (cs_cur != Level::Low && inta_cur != Level::Low &&
            cs_prev_ != Level::Low && inta_prev_ != Level::Low) [[likely]] {
            wr_prev_ = wr_cur;
            cs_prev_ = cs_cur;
            rd_prev_ = rd_cur;
            inta_prev_ = inta_cur;
        } else {

        // Bus write: ~WR and ~CS both active, but deferred one eval.
        // ~WR falls at T2 but data propagates through xcvrs at T3.
        // Fire on the second eval where both are low (wr_prev_ already Low).
        if (wr_cur == Level::Low && cs_cur == Level::Low &&
            wr_prev_ == Level::Low && !write_latched_) {
            on_bus_write(p);
            write_latched_ = true;
        }

        if (wr_cur != Level::Low || cs_cur != Level::Low)
            write_latched_ = false;

        // Bus read: continuously drive data while ~RD and ~CS both active.
        // Edge-only driving fails when another driver (U8 nudge) overwrites AD
        // between the falling edge and the 8088's read_data() in a later wave.
        if (rd_cur == Level::Low && cs_cur == Level::Low)
            on_bus_read(p);

        // Release data bus when ~RD or ~CS goes inactive
        if ((rd_cur == Level::High && rd_prev_ != Level::High) ||
            (cs_cur == Level::High && cs_prev_ != Level::High))
            release_data(p);

        // ~INTA falling edge
        if (inta_cur == Level::Low && inta_prev_ != Level::Low)
            on_inta_falling(p);

        // ~INTA rising edge: release data bus after second pulse
        if (inta_cur == Level::High && inta_prev_ != Level::High && inta_count_ >= 2) {
            release_data(p);
            inta_count_ = 0;
            inta_level_ = -1;
        }

        wr_prev_ = wr_cur;
        cs_prev_ = cs_cur;
        rd_prev_ = rd_cur;
        inta_prev_ = inta_cur;
        }  // quiet gate

        // IRQ line changes -- edge detection.
        // Sample all 8 IR pins branchlessly into one byte, then bail on the
        // (overwhelmingly common) no-change cycle. Per-bit work only runs
        // for bits that actually transitioned.
        uint8_t ir_now = 0;
        for (int i = 0; i < 8; ++i)
            ir_now |= uint8_t(p.ir[i].level() == Level::High) << i;
        if (ir_now == ir_prev_)
            return;

        uint8_t rising  = uint8_t(ir_now & ~ir_prev_);
        uint8_t falling = uint8_t(~ir_now & ir_prev_);
        ir_prev_ = ir_now;

        if (rising && edge_triggered_) {
            irr_ |= rising;
            if (rising & (1 << 6)) {
                log_irq6_edge();
            }
            evaluate_int(p);
        }
        if (falling && !edge_triggered_) {
            irr_ &= uint8_t(~falling);
            evaluate_int(p);
        }
    }

    // Direction of the D0-D7 block (see install()). Inlined by compiled
    // DAG code; the direction lambda calls it with pins_.
    __forceinline BidirDir dir_data(const Pins& p) const {
        if (p.rd.level() == Level::Low && p.cs.level() == Level::Low)
            return BidirDir::Output;
        if (p.inta.level() == Level::Low)
            return BidirDir::Output;
        if (p.wr.level() == Level::Low && p.cs.level() == Level::Low)
            return BidirDir::Input;
        return BidirDir::HiZ;
    }

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

private:
    // Initialization state machine
    enum class InitState { Ready, WaitICW2, WaitICW3, WaitICW4 };

    __forceinline void on_bus_write(const Pins& p) {
        uint8_t data = read_data(p);
        bool a0 = p.a0.level() == Level::High;

        if (!a0 && (data & 0x10)) {
            // ICW1: A0=0, D4=1
            icw1_ = data;
            edge_triggered_ = !(data & 0x08);
            single_mode_    =  (data & 0x02);
            icw4_needed_    =  (data & 0x01);
            init_state_ = InitState::WaitICW2;
            initialized_ = false;

            imr_ = 0;
            isr_ = 0;
            irr_ = 0;
            auto_eoi_ = false;
            read_isr_ = false;
            inta_count_ = 0;
            inta_level_ = -1;

            p.intr.drive(Level::Low);
            return;
        }

        // Initialization sequence
        if (init_state_ == InitState::WaitICW2 && a0) {
            vector_base_ = data & 0xF8;
            if (!single_mode_)
                init_state_ = InitState::WaitICW3;
            else if (icw4_needed_)
                init_state_ = InitState::WaitICW4;
            else {
                init_state_ = InitState::Ready;
                initialized_ = true;
                evaluate_int(p);
            }
            return;
        }

        if (init_state_ == InitState::WaitICW3 && a0) {
            if (icw4_needed_)
                init_state_ = InitState::WaitICW4;
            else {
                init_state_ = InitState::Ready;
                initialized_ = true;
                evaluate_int(p);
            }
            return;
        }

        if (init_state_ == InitState::WaitICW4 && a0) {
            mode_8086_ = (data & 0x01);
            auto_eoi_  = (data & 0x02);
            init_state_ = InitState::Ready;
            initialized_ = true;

            for (int i = 0; i < 8; ++i) {
                if (p.ir[i].level() == Level::High) {
                    ir_prev_ |= (1 << i);
                    if (edge_triggered_)
                        irr_ |= (1 << i);
                }
            }
            evaluate_int(p);
            return;
        }

        if (!initialized_) return;

        if (a0) {
            imr_ = data;
            evaluate_int(p);
            return;
        }

        if ((data & 0x18) == 0x00) {
            int eoi_type = (data >> 5) & 0x07;
            switch (eoi_type) {
                case 0x01: {
                    int lvl = highest_priority_irq(isr_);
                    if (lvl >= 0)
                        isr_ &= ~(1 << lvl);
                    break;
                }
                case 0x03: {
                    int lvl = data & 0x07;
                    isr_ &= ~(1 << lvl);
                    break;
                }
                case 0x05: {
                    int lvl = highest_priority_irq(isr_);
                    if (lvl >= 0)
                        isr_ &= ~(1 << lvl);
                    break;
                }
                default:
                    break;
            }
            evaluate_int(p);
        } else if ((data & 0x18) == 0x08) {
            if (data & 0x02)
                read_isr_ = (data & 0x01);
        }
    }

    __forceinline void on_bus_read(const Pins& p) {
        if (!initialized_) return;
        bool a0 = p.a0.level() == Level::High;

        uint8_t val = a0 ? imr_ : (read_isr_ ? isr_ : irr_);
        drive_data(p, val);
    }

    __forceinline void on_inta_falling(const Pins& p) {
        if (!initialized_) return;

        inta_count_++;

        if (inta_count_ == 1) {
            inta_level_ = highest_priority_irq(irr_ & ~imr_);
            if (inta_level_ >= 0) {
                if (inta_level_ == 6)
                    log_irq6_ack();
                isr_ |= (1 << inta_level_);
                irr_ &= ~(1 << inta_level_);
                p.intr.drive(Level::Low);
            }
        } else if (inta_count_ == 2) {
            if (inta_level_ >= 0) {
                uint8_t vector;
                if (mode_8086_)
                    vector = vector_base_ | inta_level_;
                else
                    vector = vector_base_ | (inta_level_ << 2);
                drive_data(p, vector);

                if (auto_eoi_)
                    isr_ &= ~(1 << inta_level_);
            }
            evaluate_int(p);
        }
    }

    __forceinline void evaluate_int(const Pins& p) {
        if (!initialized_) return;

        uint8_t pending = irr_ & ~imr_;
        int req = highest_priority_irq(pending);

        if (req >= 0) {
            int svc = highest_priority_irq(isr_);
            if (svc < 0 || req < svc) {
                if (req == 6) {
                    log_irq6_intr(svc);
                }
                p.intr.drive(Level::High);
                return;
            }
            if (req == 6) {
                log_irq6_blocked(svc, req);
            }
        }

        p.intr.drive(Level::Low);
    }

    // Log statements live in their own never-inlined functions so the
    // formatting machinery stays out of the force-inlined chip logic.
    __declspec(noinline) void log_irq6_edge() {
        spdlog::info("[8259A] IRQ6 edge -> IRR={:02X} IMR={:02X} ISR={:02X} masked={} "
                     "blocked_by_isr={}",
                     irr_, imr_, isr_,
                     (imr_ & (1 << 6)) ? 1 : 0,
                     (isr_ & ((1 << 6) - 1)) ? 1 : 0);
    }
    __declspec(noinline) void log_irq6_ack() {
        spdlog::info("[8259A] INTA: acknowledging IRQ6, vector={:02X}", vector_base_ | 6);
    }
    __declspec(noinline) void log_irq6_intr(int svc) {
        spdlog::info("[8259A] INTR=High for IRQ6 (ISR={:02X} svc={})", isr_, svc);
    }
    __declspec(noinline) void log_irq6_blocked(int svc, int req) {
        spdlog::info("[8259A] IRQ6 blocked by ISR: ISR={:02X} svc={} req={}", isr_, svc, req);
    }

    __forceinline void drive_data(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i)
            p.d[i].drive((value >> i) & 1 ? Level::High : Level::Low);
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

    __forceinline int highest_priority_irq(uint8_t reg) const {
        for (int i = 0; i < 8; ++i) {
            if (reg & (1 << i))
                return i;
        }
        return -1;
    }

    Pins pins_{};

    // Internal registers
    uint8_t irr_ = 0;    // Interrupt Request Register
    uint8_t isr_ = 0;    // In-Service Register
    uint8_t imr_ = 0;    // Interrupt Mask Register (OCW1)
    uint8_t vector_base_ = 0;  // ICW2: base interrupt vector (upper 5 bits)

    // ICW state
    uint8_t icw1_ = 0;
    bool icw4_needed_ = false;
    bool single_mode_ = true;  // true = no cascade (5150)
    bool edge_triggered_ = true;

    // ICW4 options
    bool auto_eoi_ = false;
    bool mode_8086_ = true;

    // Edge detection: previous IR pin levels (for edge-triggered mode)
    uint8_t ir_prev_ = 0;

    // OCW3 state: what to read on A0=0 read
    bool read_isr_ = false;  // false=IRR, true=ISR

    // INTA state: track first/second pulse
    int inta_count_ = 0;
    int inta_level_ = -1;  // which IRQ is being acknowledged

    // Initialization state
    InitState init_state_ = InitState::Ready;
    bool initialized_ = false;

    // Edge tracking for on_cycle
    Level wr_prev_ = Level::HiZ;
    Level cs_prev_ = Level::HiZ;
    Level rd_prev_ = Level::HiZ;
    Level inta_prev_ = Level::HiZ;
    bool write_latched_ = false;

    BENCH_CG_PINS(false)
};

} // namespace bench
