#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
// Full types -- the per-cycle logic below is defined inline and calls
// IC_74S245::set_driving and IC_74S373 / IC_74LS670::set_dma_output.
#include "ic/ic_74s245.h"
#include "ic/ic_74s373.h"
#include "ic/ic_74ls670.h"

namespace bench {

// Intel 8288 Bus Controller.
//
// 20-pin DIP. Decodes 8088 status lines (S0-S2) into system bus
// control signals in maximum mode.
//
// Pin functions (from BRD/datasheet):
//   Pin  1: GND
//   Pin  2: CLK      (input, system clock from 8284A)
//   Pin  3: ~S1      (input, status from 8088)
//   Pin  4: ~DEN     (output, data enable -- controls 74S245 transceivers)
//   Pin  5: ALE      (output, address latch enable -- gates 74S373 latches)
//   Pin  6: CEN      (input, command enable -- from AEN_BRD)
//   Pin  7: ~MEMR    (output, memory read -- active low)
//   Pin  8: ~MEMW    (output, memory write -- active low)
//   Pin  9: NC
//   Pin 10: GND
//   Pin 11: NC
//   Pin 12: ~IOW     (output, I/O write -- active low)
//   Pin 13: ~IOR     (output, I/O read -- active low)
//   Pin 14: ~INTA    (output, interrupt acknowledge -- active low)
//   Pin 15: ~AEN     (input, address enable from DMA)
//   Pin 16: DT/~R    (output, data transmit/receive direction)
//   Pin 17: NC
//   Pin 18: ~S2      (input, status from 8088)
//   Pin 19: ~S0      (input, status from 8088)
//   Pin 20: VCC      (+5V)
//
// Bus cycle decoding (active low status):
//   ~S2 ~S1 ~S0 | Cycle
//    0   0   0  | INTA  (interrupt acknowledge)
//    0   0   1  | IOR   (I/O read)
//    0   1   0  | IOW   (I/O write)
//    0   1   1  | Halt
//    1   0   0  | Fetch (opcode fetch = memory read)
//    1   0   1  | MemR  (memory read)
//    1   1   0  | MemW  (memory write)
//    1   1   1  | Passive (no bus cycle)
//
// Timing (reactive to CLK rising edge):
//   T1: ALE asserted, DT/~R set for read/write direction
//   T2: ALE deasserted, command strobe active, DEN active
//   T3: Command stays active
//   T4: Command deasserted, DEN deasserted, back to idle
//
// Inline IC -- runs in the fixed-point loop so ALE/~DEN/commands are
// visible to other inlines (74S373 latches, 74S245 transceivers) in the
// same evaluation cycle, before fibers resume.
class IC_8288 : public CallbackComponent {
public:
    IC_8288();

    void install(Socket& socket);

    // Pre-set transceiver directions so they copy on the correct eval,
    // before the bidir lambda catches up.
    // U8 (AD<->D), U13 (D<->XD), U12 (D<->MD), U14 (cmd strobes).
    void set_xcvr(IC_74S245* u8, IC_74S245* u13 = nullptr,
                  IC_74S245* u12 = nullptr, IC_74S245* u14 = nullptr);
    void set_addr_latches(IC_74S373* u18, IC_74LS670* u19);
    void set_addr_hi(Pin a18, Pin a19) {
        pins_.a18 = a18; pins_.a19 = a19;
        declare_async_input(pins_.a18); declare_async_input(pins_.a19);
    }

    // Bus recovery state machine (B0-B4):
    //   B0 (hold=4): detected, do nothing (DMA write finishing)
    //   B1 (hold=3): un-inhibit, re-assert commands, nudge xcvrs
    //   B2 (hold=2): RAS falls, row latched, CAS settling
    //   B3 (hold=1): CAS falls, nudge again
    //   B4 (hold=0): DRAM reads, CPU reads, DMA unblocked
    // bus_hold() keeps READY Low during B0-B3 (hold > 0).
    bool bus_hold() const { return bus_hold_ > 0; }
    bool inhibited() const { return inhibited_; }
    int bus_hold_count() const { return bus_hold_; }
    bool cpu_bus_busy() const { return commanding_; }
    int cycle_type() const { return (int)cycle_; }

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(cycle_, prev_active_, commanding_, inhibited_, bus_hold_);
    }

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        // Output pins (we drive these)
        Pin ale;    // Pin  5: ALE
        Pin den;    // Pin  4: ~DEN (active low)
        Pin dtr;    // Pin 16: DT/~R
        Pin memr;   // Pin  7: ~MEMR (active low)
        Pin memw;   // Pin  8: ~MEMW (active low)
        Pin ior;    // Pin 13: ~IOR (active low)
        Pin iow;    // Pin 12: ~IOW (active low)
        Pin inta;   // Pin 14: ~INTA (active low)

        // Input pins (we read / subscribe to these)
        Pin clk;    // Pin  2: CLK
        Pin s0;     // Pin 19: ~S0
        Pin s1;     // Pin  3: ~S1
        Pin s2;     // Pin 18: ~S2
        Pin cen;    // Pin  6: CEN (command enable)
        Pin aen;    // Pin 15: ~AEN

        // Command strobe pin per bus cycle, indexed by BusCycle. Passive/Halt
        // map to Pin{} (dummy slot 0: writes vanish), so asserting the command
        // for the current cycle is one unguarded indexed drive -- no switch.
        Pin cmd[8];

        // U12 gate: only nudge U12 when address is in RAM range (A18=0, A19=0 for 256KB).
        Pin a18;
        Pin a19;
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        on_clk_rising(p);
    }

private:
    // Bus cycle type decoded from S0-S2
    enum class BusCycle { Passive, INTA, IOR, IOW, Halt, Fetch, MemR, MemW };


    __forceinline BusCycle decode_status(const Pins& p) const {
        // Status lines are active low from the 8088.
        bool s0 = p.s0.level() == Level::Low;   // active
        bool s1 = p.s1.level() == Level::Low;   // active
        bool s2 = p.s2.level() == Level::Low;   // active

        //  ~S2 ~S1 ~S0 | Cycle
        //   0   0   0  | INTA     (s2=1, s1=1, s0=1 active)
        //   0   0   1  | IOR      (s2=1, s1=1, s0=0)
        //   0   1   0  | IOW      (s2=1, s1=0, s0=1)
        //   0   1   1  | Halt     (s2=1, s1=0, s0=0)
        //   1   0   0  | Fetch    (s2=0, s1=1, s0=1)
        //   1   0   1  | MemR     (s2=0, s1=1, s0=0)
        //   1   1   0  | MemW     (s2=0, s1=0, s0=1)
        //   1   1   1  | Passive  (s2=0, s1=0, s0=0)
        //
        // The table uses pin-level values (0=Low on pin = active).
        // Our booleans s0/s1/s2 are true when the pin is active (Low).
        // Branchless: index a table instead of an 8-way switch.
        static constexpr BusCycle kDecode[8] = {
            BusCycle::Passive,  // 0: none active
            BusCycle::MemW,     // 1: s0 active only
            BusCycle::MemR,     // 2: s1 active only
            BusCycle::Fetch,    // 3: s1+s0 active
            BusCycle::Halt,     // 4: s2 active only
            BusCycle::IOW,      // 5: s2+s0 active
            BusCycle::IOR,      // 6: s2+s1 active
            BusCycle::INTA,     // 7: all active
        };
        int code = (int(s2) << 2) | (int(s1) << 1) | int(s0);
        return kDecode[code];
    }

    __forceinline void release_command(const Pins& p) {
        // Deassert all command strobes (active low -> High).
        p.memr.drive(Level::High);
        p.memw.drive(Level::High);
        p.ior.drive(Level::High);
        p.iow.drive(Level::High);
        p.inta.drive(Level::High);
    }

    // Follow the CPU's status lines on a clock where DMA owns the bus or
    // the bus is being handed back. The CPU may start a bus cycle then (it
    // is held in wait states until the bus returns). ALE must still latch
    // its address and the cycle type must be recorded; otherwise the
    // command re-asserted after DMA is the previous cycle's, at the
    // previous address and with the previous transceiver direction.
    // The command itself asserts only when may_command. Returns true when
    // this clock is T1.
    __forceinline bool follow_status(const Pins& p, bool may_command) {
        BusCycle bus = decode_status(p);
        bool active = (bus != BusCycle::Passive && bus != BusCycle::Halt);
        bool t1 = !prev_active_ && active;
        if (t1) {
            if (commanding_ && !inhibited_) {
                release_command(p);
                p.den.drive(Level::High);
                disable_xcvr();
            }
            commanding_ = false;
            cycle_ = bus;
            bool is_write = (bus == BusCycle::IOW || bus == BusCycle::MemW);
            p.ale.drive(Level::High);
            p.dtr.drive(is_write ? Level::High : Level::Low);
        } else if (prev_active_ && active) {
            p.ale.drive(Level::Low);
            if (may_command && !commanding_) {
                p.cmd[(int)cycle_].drive(Level::Low);
                commanding_ = true;
                p.den.drive(Level::Low);
                nudge_xcvr(p);
            }
        }
        prev_active_ = active;
        return t1;
    }

    __forceinline void on_clk_rising(const Pins& p) {
        // If ~AEN is active (Low), DMA owns the bus -- 8288 is inhibited.
        // Per 82C88 datasheet: CEN LOW forces command outputs inactive but
        // does NOT reset the internal state machine.  Preserve state_/cycle_
        // so the command re-asserts when DMA releases the bus.
        // pin_aen_ (pin 15) = ~RDY/WAIT from U82 FF2 Q (synced with 8284A ~AEN1).
        // pin_cen_ (pin 6)  = AEN_BRD from U98 1Q (DMA bus ownership).
        // Inhibit when DMA owns bus (AEN_BRD High) AND wait state active (~RDY/WAIT Low).
        // When U82 Q goes High, ~RDY/WAIT=High, un-inhibit so 8288 can re-assert
        // commands in the same cycle READY goes High.
        // --- Bus recovery state machine (B0-B4) ---
        // While bus_hold_ > 0, DMA re-inhibit is blocked.
        // bus_hold() (checked by 8284A) returns true when bus_hold_ > 0.
        if (bus_hold_ > 0) {
            // Don't advance bus recovery until CEN goes High (AEN_BRD dropped,
            // CPU address latches enabled). Stall at current count.
            if (p.cen.level() != Level::High) {
                follow_status(p, false);
                return;
            }
            bus_hold_--;
            if (bus_hold_ == 2) {
                // CEN is High: DMA_AEN has dropped, and U14's DIR pin is
                // ~DMA_AEN, so it points from the 8288 to the X side again.
                // Turned here it is ready when a cycle starting on this
                // clock asserts its command on the next one. Left until
                // that command, ~XMEMR falls a clock after ~MEMR and a ROM
                // byte reaches the CPU after it has sampled.
                xcvr_c_->set_driving(IC_74S245::Driving::B);
                // B1: un-inhibit, re-assert commands, nudge transceivers.
                // Not when the CPU is in T1 this very clock: that cycle's
                // command asserts at its T2.
                bool t1 = follow_status(p, false);
                inhibited_ = false;
                if (!t1 && cycle_ != BusCycle::Passive && cycle_ != BusCycle::Halt) {
                    commanding_ = true;
                    p.cmd[(int)cycle_].drive(Level::Low);
                    p.den.drive(Level::Low);
                    nudge_xcvr(p);
                }
                return;
            } else if (bus_hold_ == 1) {
                // B2: CAS falls. Nudge transceivers again (not in T1, when
                // the CPU is driving its address on AD).
                bool t1 = follow_status(p, true);
                if (!t1) nudge_xcvr(p);
                return;
            } else {
                // B3: bus_hold_==0. DRAM reads. CPU reads. DMA unblocked.
                // A cycle whose T3 passed while the bus was away completes
                // on the next clock: queue the transceiver release that T3
                // would have queued. Then fall through to normal processing.
                bool active_now = false;
                {
                    BusCycle b = decode_status(p);
                    active_now = (b != BusCycle::Passive && b != BusCycle::Halt);
                }
                if (!prev_active_ && !active_now && commanding_)
                    disable_xcvr();
            }
        }

        // Normal inhibit check (skipped while bus_hold_ > 0 = bus recovery active).
        if (bus_hold_ == 0) {
            bool dma_owns_bus = p.cen.level() == Level::Low;
            bool wait_active  = p.aen.level() == Level::Low;
            bool should_inhibit = dma_owns_bus && wait_active;
            if (should_inhibit) {
                if (!inhibited_) {
                    release_command(p);
                    p.ale.drive(Level::Low);
                    p.den.drive(Level::High);
                    disable_xcvr();
                    inhibited_ = true;
                }
                follow_status(p, false);
                return;
            }
        }

        // Detect un-inhibit trigger: inhibited but should_inhibit is false.
        // Start B0 of bus recovery.
        if (inhibited_ && bus_hold_ == 0) {
            bus_hold_ = 3;  // B0: do nothing this cycle, 3 cycles to full recovery
            // Release DMA address latches so their bidirs revert to pin-driven
            u18_->set_dma_output(false);
            u19_->set_dma_output(false);
            follow_status(p, false);
            return;
        }

        BusCycle bus = decode_status(p);
        bool active = (bus != BusCycle::Passive && bus != BusCycle::Halt);

        if (!prev_active_ && active) {
            // passive->active: new bus cycle (T1).
            // If commands are held from previous cycle, release them first.
            if (commanding_) {
                release_command(p);
                p.den.drive(Level::High);
                disable_xcvr();
                commanding_ = false;
            }
            cycle_ = bus;
            bool is_write = (bus == BusCycle::IOW || bus == BusCycle::MemW);
            p.ale.drive(Level::High);
            p.dtr.drive(is_write ? Level::High : Level::Low);

        } else if (prev_active_ && active) {
            // active->active: T2. ALE falls, assert command, enable data.
            p.ale.drive(Level::Low);
            bool cen = p.cen.level() == Level::High;
            if (cen && !commanding_) {
                p.cmd[(int)cycle_].drive(Level::Low);
                commanding_ = true;
            }
            p.den.drive(Level::Low);
            nudge_xcvr(p);

        } else if (prev_active_ && !active) {
            // active->passive: entering T3. Commands stay active.
            // The T2 nudge already committed transceiver directions for this cycle's
            // bidir lambda (driving_ was set from pending_driving_ at bidir time).
            // Queue transceivers to disable for the NEXT evaluation's bidir lambda.
            // This ensures U8/U13 go HiZ before T1 of the next bus cycle, so they
            // don't drive stale data over the CPU's fresh address on AD0-7.
            disable_xcvr();

        } else {
            // passive->passive: Tw. Hold commands.
        }

        prev_active_ = active;
    }

    Pins pins_{};

    // Internal state
    BusCycle cycle_ = BusCycle::Passive;
    bool prev_active_ = false;   // status was active last cycle
    bool commanding_ = false;    // command strobe currently asserted
    bool inhibited_ = false;     // AEN/CEN inhibits outputs
    int bus_hold_ = 0;           // recovering bus from DMA, countdown cycles

    // Transceivers: direction pre-set after DT/~R changes.
    IC_74S245* xcvr_ = nullptr;    // U8: AD <-> D
    IC_74S245* xcvr_x_ = nullptr;  // U13: D <-> XD
    IC_74S245* xcvr_m_ = nullptr;  // U12: D <-> MD
    IC_74S245* xcvr_c_ = nullptr;  // U14: cmd strobes
    IC_74S373* u18_ = nullptr;    // DMA upper address latch
    IC_74LS670* u19_ = nullptr;   // DMA page register

    __forceinline void nudge_xcvr(const Pins& p) {
        // Pre-set transceiver directions so they copy on the correct eval,
        // before the bidir lambda catches up.
        bool is_write = (cycle_ == BusCycle::IOW || cycle_ == BusCycle::MemW);
        auto dir = is_write ? IC_74S245::Driving::B : IC_74S245::Driving::A;
        xcvr_->set_driving(dir);
        // U13 (D <-> XD): on a memory or port read it points XD->D only
        // when its own DIR pin says the data comes from the XD side (ROM,
        // on-board ports). INTA keeps the fixed XD->D direction.
        bool read_by_pin = (cycle_ == BusCycle::Fetch || cycle_ == BusCycle::MemR ||
                            cycle_ == BusCycle::IOR);
        xcvr_x_->set_driving(read_by_pin ? IC_74S245::Driving::AIfDir : dir);
        // U12: DIR=~XMEMR.  Memory read -> ~XMEMR=Low -> DIR=Low -> B->A (MD->D).
        // Memory write -> ~XMEMR=High -> DIR=High -> A->B (D->MD).
        // Only nudge for memory cycles AND only when ~RAM_ADDR_SEL is Low (RAM address).
        // For ROM addresses, ~RAM_ADDR_SEL is High and U12 must stay off.

        bool ram_selected = (p.a18.level() != Level::High && p.a19.level() != Level::High);
        if (ram_selected && (cycle_ == BusCycle::Fetch || cycle_ == BusCycle::MemR))
            xcvr_m_->set_driving(IC_74S245::Driving::A);  // B->A (MD->D)
        else if (ram_selected && cycle_ == BusCycle::MemW)
            xcvr_m_->set_driving(IC_74S245::Driving::B);  // A->B (D->MD)
        else
            xcvr_m_->set_driving(IC_74S245::Driving::None);  // I/O or ROM: disable
        // U14: CPU mode -> A->B (8288 commands to X-side)
        xcvr_c_->set_driving(IC_74S245::Driving::B);
    }

    __forceinline void disable_xcvr() {
        xcvr_->set_driving(IC_74S245::Driving::None);
        xcvr_x_->set_driving(IC_74S245::Driving::None);
        xcvr_m_->set_driving(IC_74S245::Driving::None);
        // U14 (cmd xcvr) stays enabled -- CPU always drives command bus.
    }

    BENCH_CG_PINS(false)
};

} // namespace bench
