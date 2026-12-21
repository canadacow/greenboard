#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
// Full types -- the per-cycle logic below is defined inline and calls
// IC_74S245::set_driving, IC_74S373 / IC_74LS670::set_dma_output and
// IC_8288::bus_hold.
#include "ic/ic_74s245.h"
#include "ic/ic_74s373.h"
#include "ic/ic_74ls670.h"
#include "ic/ic_8288.h"
#include <spdlog/spdlog.h>

namespace bench {

// Intel 8237A-5 DMA Controller.
//
// 40-pin DIP. 4-channel DMA controller with auto-initialize, single/block/
// demand transfer modes, and priority rotation.
//
// Pin functions (from BRD, U35 on 5150):
//   Pin  1: ~IOR    (I/O, I/O read strobe)
//   Pin  2: ~IOW    (I/O, I/O write strobe)
//   Pin  3: ~MEMR   (output, memory read during DMA)
//   Pin  4: ~MEMW   (output, memory write during DMA)
//   Pin  5: VCC     (+5V)
//   Pin  6: READY   (input, memory/IO ready)
//   Pin  7: HLDA    (input, hold acknowledge from CPU)
//   Pin  8: ADSTB   (output, address strobe -- latches upper address)
//   Pin  9: AEN     (output, address enable -- active during DMA)
//   Pin 10: HRQ     (output, hold request to CPU)
//   Pin 11: ~CS     (input, chip select)
//   Pin 12: CLK     (input, clock)
//   Pin 13: RESET   (input)
//   Pin 14-15: ~DACK2, ~DACK3  (output)
//   Pin 16-19: DREQ3-DREQ0     (input)
//   Pin 20: GND
//   Pin 21-23,26-30: DB7-DB0   (bidirectional data bus)
//   Pin 24-25: ~DACK1, ~DACK0  (output)
//   Pin 31: VCC
//   Pin 32-35: A0-A3           (I/O, address / register select)
//   Pin 36: ~EOP               (I/O, end of process / terminal count)
//   Pin 37-40: A4-A7           (output, upper address during DMA)
//
// DMA transfer cycle (from datasheet Figure 11):
//   S1: AEN high, drive A0-A7 (lower addr), DB0-DB7 (upper addr A8-A15),
//       ADSTB high, ~DACK asserted
//   S2: ADSTB falls (latches upper addr in 74S373), release DB,
//       assert ~MEMR/~MEMW strobes
//   S3: Wait state (extends read pulse; skipped in compressed timing)
//   S4: Transfer completes, deassert strobes, update addr/count, TC check
//
// 5150 usage:
//   CH0: DRAM refresh (auto-init, single transfer, DREQ0 from PIT ch1)
//   CH1-CH3: available for ISA peripherals
//
// Callback IC -- never yields, completes all work in on_cycle().
class IC_8237A : public CallbackComponent {
public:
    IC_8237A();

    void install(Socket& socket);

    // Transceivers the DMA controller nudges during transfers:
    //   U8  (AD<->D):  HiZ during DMA (CPU disconnected)
    //   U12 (D<->MD):  data path to/from DRAM
    //   U13 (D<->XD):  data path to/from ISA bus
    //   U14 (cmd):     B->A so DMA's ~MEMR/~MEMW reach system side
    void set_xcvr(IC_74S245* u8, IC_74S245* u12, IC_74S245* u13, IC_74S245* u14);
    void set_addr_latches(IC_74S373* u18, IC_74LS670* u19);
    void set_bus_ctrl(class IC_8288* bc) { bus_ctrl_ = bc; }

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        for (int i = 0; i < 4; ++i)
            ar(ch_[i].base_address, ch_[i].base_count,
               ch_[i].current_address, ch_[i].current_count,
               ch_[i].mode, ch_[i].masked, ch_[i].request, ch_[i].tc_reached);
        ar(command_, status_, temp_, flip_flop_, state_, active_ch_,
           disabled_, db_driving_, hrq_driven_, a_driving_,
           write_pending_, read_pending_, eop_pending_, mem2mem_write_,
           prev_upper_addr_, reset_prev_, iow_prev_, cs_prev_, ior_prev_,
           clk_prev_, hlda_prev_);
    }

    enum class State { SI, BusRequested, S1, S2, S3, S4, M2M_S1, M2M_S2, M2M_S3, M2M_S4, V_S1, V_S2, V_S3, V_S4 };
    State state() const { return state_; }
    int active_channel() const { return active_ch_; }

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        // Data bus pins: DB0=pin30, DB1=pin29, ..., DB5=pin23, DB4=pin26, ..., DB7=pin21
        Pin db[8];

        // Address pins (directly connected to bus for register select)
        Pin a[8];   // A0=pin32 .. A3=pin35, A4=pin37 .. A7=pin40

        // Control inputs
        Pin ior;    // Pin  1: ~IOR
        Pin iow;    // Pin  2: ~IOW
        Pin cs;     // Pin 11: ~CS
        Pin clk;    // Pin 12: CLK
        Pin reset;  // Pin 13: RESET
        Pin ready;  // Pin  6: READY
        Pin hlda;   // Pin  7: HLDA
        Pin eop;    // Pin 36: ~EOP
        Pin vcc;    // Pin  5: VCC

        // DREQ inputs
        Pin dreq[4];  // DREQ0=pin19, DREQ1=pin18, DREQ2=pin17, DREQ3=pin16

        // Outputs
        Pin hrq;      // Pin 10: HRQ
        Pin dack[4];  // DACK0=pin25, DACK1=pin24, DACK2=pin14, DACK3=pin15
        Pin memr;     // Pin  3: ~MEMR
        Pin memw;     // Pin  4: ~MEMW
        Pin adstb;    // Pin  8: ADSTB
        Pin aen;      // Pin  9: AEN
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level reset_cur = p.reset.level();

        Level iow_cur = iow_prev_;
        Level cs_cur = cs_prev_;
        Level ior_cur = ior_prev_;

        // BusRequested is the datasheet's S0: HRQ is out, HLDA has not come
        // back, and the CPU may still read and program the chip.
        if (state_ == State::SI || state_ == State::BusRequested) {
            iow_cur = p.iow.level();
            cs_cur = p.cs.level();
            ior_cur = p.ior.level();
        }

        Level clk_cur = p.clk.level();

        // DACKs have declare_output (not bidir-gated). Re-drive High every
        // cycle when DMA is inactive so U48 G1 sees a stable High.
        if (!is_dma_active()) {
            for (int i = 0; i < 4; ++i)
                p.dack[i].drive(Level::High);
        }

        // RESET rising edge
        if (reset_cur == Level::High && reset_prev_ != Level::High)
            on_reset(p);

        // Deferred bus operations: detect falling edge of ~IOW/~IOR + ~CS,
        // execute on the next cycle when data is stable.
        if (write_pending_) {
            on_bus_write(p);
            write_pending_ = false;
        } else if (iow_cur == Level::Low && cs_cur == Level::Low &&
                   !(iow_prev_ == Level::Low && cs_prev_ == Level::Low)) {
            write_pending_ = true;
        }

        if (read_pending_) {
            on_bus_read(p);
            read_pending_ = false;
        } else if (ior_cur == Level::Low && cs_cur == Level::Low &&
                   !(ior_prev_ == Level::Low && cs_prev_ == Level::Low)) {
            read_pending_ = true;
        }

        // Release data bus when read goes inactive
        if (db_driving_ && !(ior_cur == Level::Low && cs_cur == Level::Low))
            release_data(p);

        // DREQ changes -- check for new DMA requests.
        // evaluate_dreq() gates on HLDA Low per datasheet p.6.
        evaluate_dreq(p);

        // Advance state machine. Each call to on_cycle is one full cycle, always
        on_clk_falling(p);

        // DACKs are declare_output (always driven), so no re-drive needed.

        reset_prev_ = reset_cur;
        iow_prev_ = iow_cur;
        cs_prev_ = cs_cur;
        ior_prev_ = ior_cur;
        iow_prev_ = iow_cur;
        clk_prev_ = clk_cur;
        hlda_prev_ = p.hlda.level();
    }

    // Bidir block directions (see install() for what each block covers
    // and why). Inlined by compiled DAG code; the direction lambdas call
    // these with pins_.

    // ~IOR/~IOW
    __forceinline BidirDir dir_iorw(const Pins& /*p*/) const {
        return is_dma_active() ? BidirDir::Output : BidirDir::Input;
    }
    // ~CS
    __forceinline BidirDir dir_cs(const Pins& /*p*/) const {
        return (state_ != State::SI) ? BidirDir::HiZ : BidirDir::Input;
    }
    // HRQ, ~EOP
    __forceinline BidirDir dir_hrq_eop(const Pins& /*p*/) const {
        return state_ == State::BusRequested ? BidirDir::Output : BidirDir::HiZ;
    }
    // ADSTB, AEN
    __forceinline BidirDir dir_adstb_aen(const Pins& /*p*/) const {
        return is_dma_active() ? BidirDir::Output : BidirDir::HiZ;
    }
    // A0-A7
    __forceinline BidirDir dir_addr(const Pins& /*p*/) const {
        // BusRequested falls through to S1 (drives addr) in the same cycle.
        return (is_dma_active() || state_ == State::BusRequested)
            ? BidirDir::Output : BidirDir::Input;
    }
    // DB0-DB7
    __forceinline BidirDir dir_data(const Pins& p) const {
        // BusRequested falls through to S1 (drives upper addr on DB).
        if (state_ == State::S1 || state_ == State::BusRequested) return BidirDir::Output;
        if (is_dma_active()) return BidirDir::HiZ;  // async read during DMA
        return (p.cs.level() == Level::Low && p.ior.level() == Level::Low)
            ? BidirDir::Output : BidirDir::Input;
    }
    // ~MEMR/~MEMW
    __forceinline BidirDir dir_memrw(const Pins& /*p*/) const {
        return is_dma_active() ? BidirDir::Output : BidirDir::HiZ;
    }

private:
    __forceinline void on_reset(const Pins& p) {
        command_ = 0;
        status_ = 0;
        temp_ = 0;
        flip_flop_ = false;
        disabled_ = false;
        state_ = State::SI;
        active_ch_ = -1;
        prev_upper_addr_ = 0;
        eop_pending_ = false;

        for (int i = 0; i < 4; ++i) {
            ch_[i].masked = true;
            ch_[i].request = false;
            ch_[i].tc_reached = false;
        }

        // Deassert outputs
        write_pending_ = false;
        read_pending_ = false;
        p.hrq.drive(Level::Low); hrq_driven_ = false;
        p.eop.drive(Level::High);          // ~EOP inactive (active low)
        for (int i = 0; i < 4; ++i)
            p.dack[i].drive(Level::High);  // active low
        p.aen.drive(Level::Low);
        p.adstb.drive(Level::Low);

        release_data(p);
        release_address(p);

    }

    __forceinline void on_bus_write(const Pins& p) {
        uint8_t data = read_data(p);
        // Read A0-A3 for register select
        uint8_t reg = 0;
        for (int i = 0; i < 4; ++i) {
            if (p.a[i].level() == Level::High)
                reg |= (1 << i);
        }

        switch (reg) {
            case 0x00: case 0x02: case 0x04: case 0x06: {
                // Channel base/current address (write sets both)
                int ch = reg >> 1;
                if (!flip_flop_) {
                    ch_[ch].base_address = (ch_[ch].base_address & 0xFF00) | data;
                    ch_[ch].current_address = (ch_[ch].current_address & 0xFF00) | data;
                } else {
                    ch_[ch].base_address = (ch_[ch].base_address & 0x00FF) | (data << 8);
                    ch_[ch].current_address = (ch_[ch].current_address & 0x00FF) | (data << 8);
                }
                flip_flop_ = !flip_flop_;
                break;
            }
            case 0x01: case 0x03: case 0x05: case 0x07: {
                // Channel base/current word count
                int ch = (reg - 1) >> 1;
                if (!flip_flop_) {
                    ch_[ch].base_count = (ch_[ch].base_count & 0xFF00) | data;
                    ch_[ch].current_count = (ch_[ch].current_count & 0xFF00) | data;
                } else {
                    ch_[ch].base_count = (ch_[ch].base_count & 0x00FF) | (data << 8);
                    ch_[ch].current_count = (ch_[ch].current_count & 0x00FF) | (data << 8);
                    if (ch == 2)
                        log_ch2_count(ch);
                }
                flip_flop_ = !flip_flop_;
                break;
            }
            case 0x08:  // Command register
                command_ = data;
                disabled_ = (data & 0x04) != 0;
                evaluate_dreq(p);
                break;

            case 0x09: {  // Request register (software request)
                int ch = data & 0x03;
                ch_[ch].request = (data & 0x04) != 0;
                evaluate_dreq(p);
                break;
            }

            case 0x0A: {  // Single mask register
                int ch = data & 0x03;
                ch_[ch].masked = (data & 0x04) != 0;
                evaluate_dreq(p);
                break;
            }

            case 0x0B: {  // Mode register
                int ch = data & 0x03;
                ch_[ch].mode = data;
                break;
            }

            case 0x0C:  // Clear byte flip-flop
                flip_flop_ = false;
                break;

            case 0x0D:  // Master clear (same as hardware reset)
                on_reset(p);
                break;

            case 0x0E:  // Clear mask register (unmask all channels)
                for (int i = 0; i < 4; ++i)
                    ch_[i].masked = false;
                evaluate_dreq(p);
                break;

            case 0x0F:  // Write all mask bits
                for (int i = 0; i < 4; ++i)
                    ch_[i].masked = (data & (1 << i)) != 0;
                evaluate_dreq(p);
                break;
        }
    }

    __forceinline void on_bus_read(const Pins& p) {
        uint8_t reg = 0;
        for (int i = 0; i < 4; ++i) {
            if (p.a[i].level() == Level::High)
                reg |= (1 << i);
        }

        switch (reg) {
            case 0x00: case 0x02: case 0x04: case 0x06: {
                // Current address
                int ch = reg >> 1;
                uint8_t val = flip_flop_ ?
                    (ch_[ch].current_address >> 8) : (ch_[ch].current_address & 0xFF);
                drive_data(p, val);
                flip_flop_ = !flip_flop_;
                break;
            }
            case 0x01: case 0x03: case 0x05: case 0x07: {
                // Current word count
                int ch = (reg - 1) >> 1;
                uint8_t val = flip_flop_ ?
                    (ch_[ch].current_count >> 8) : (ch_[ch].current_count & 0xFF);
                drive_data(p, val);
                flip_flop_ = !flip_flop_;
                break;
            }
            case 0x08: {
                // Status register: bits 0-3 = TC reached (ch0-3), bits 4-7 = DREQ active
                uint8_t s = 0;
                for (int i = 0; i < 4; ++i) {
                    if (ch_[i].tc_reached) s |= (1 << i);
                    if (p.dreq[i].level() == Level::High)
                        s |= (1 << (i + 4));
                }
                drive_data(p, s);
                // Reading status clears TC flags
                for (int i = 0; i < 4; ++i)
                    ch_[i].tc_reached = false;
                break;
            }
            case 0x0D:
                // Temporary register
                drive_data(p, temp_);
                break;

            default:
                drive_data(p, 0xFF);
                break;
        }
    }

    __forceinline void evaluate_dreq(const Pins& p) {
        if (disabled_ || state_ != State::SI) return;

        // Datasheet p.6: "HRQ will go inactive and the 8237A will wait for
        // HLDA to go low before activating HRQ to service another channel."
        if (p.hlda.level() == Level::High) return;

        // Don't assert HRQ during bus recovery or while the CPU has an active
        // bus cycle.  Entering BusRequested changes bidir directions which
        // alters the DAG permutation -- must not happen mid-cycle.
        if (bus_ctrl_->bus_hold())
            return;

        // Fixed priority: CH0 highest
        for (int i = 0; i < 4; ++i) {
            if (ch_[i].masked) continue;
            Level pinLevel = p.dreq[i].level();

            bool dreq = (pinLevel == Level::High) || ch_[i].request;
            if (dreq) {
                // Assert HRQ, wait for HLDA
                active_ch_ = i;
                state_ = State::BusRequested;
                p.hrq.drive(Level::High); hrq_driven_ = true;
                return;
            }
        }
    }

    // ---------------------------------------------------------------------------
    // DMA transfer state machine (datasheet Figure 11)
    //
    // Each state is one CLK cycle.  Transitions happen on CLK falling edge.
    //
    //   SI  -- idle, poll DREQ -> BusRequested (HRQ high)
    //   BusRequested -- wait for HLDA -> S1
    //   S1  -- AEN high, drive A0-A7 + DB (upper addr), ADSTB high, ~DACK low
    //   S2  -- ADSTB falls (latches upper addr), release DB, assert ~MEMR/~MEMW
    //   S3  -- wait (extends read; skipped if compressed timing bit set)
    //   S4  -- deassert strobes, update addr/count, TC check, release or loop
    // ---------------------------------------------------------------------------

    __forceinline void on_clk_falling(const Pins& p) {
        // Deassert EOP from previous cycle
        if (eop_pending_) {
            p.eop.drive(Level::High);
            eop_pending_ = false;
        }

        switch (state_) {

        case State::SI:
            // Deferred bus release from end_dma_service.
            if (hrq_driven_ && active_ch_ < 0) {
                p.hrq.drive(Level::Low); hrq_driven_ = false;
                p.aen.drive(Level::Low);
                release_address(p);
                release_data(p);
            }
            break;

        case State::BusRequested:
            if (p.hlda.level() == Level::High) {
                auto& ch = ch_[active_ch_];
                uint8_t transfer_type = (ch.mode >> 2) & 0x03;
                if (transfer_type == 0x00) {
                    state_ = State::V_S1;
                    break;
                }
                state_ = State::S1;
            } else {
                break;
            }
            // Fall through to execute S1 in this same CLK cycle
            [[fallthrough]];

        case State::S1: {
            auto& ch = ch_[active_ch_];

            // AEN high -- signals external logic that DMA owns the bus
            p.aen.drive(Level::High);

            // Assert ~DACK for active channel (not during mem-to-mem per datasheet)
            if (!(command_ & 0x01))
                p.dack[active_ch_].drive(Level::Low);

            // Drive A0-A7 with lower 8 bits of current address
            for (int i = 0; i < 8; ++i)
                p.a[i].drive((ch.current_address >> i) & 1 ? Level::High : Level::Low);
            a_driving_ = true;

            // Drive DB0-DB7 with upper address byte (A8-A15) for 74S373 latch
            uint8_t upper = static_cast<uint8_t>(ch.current_address >> 8);
            drive_data(p, upper);

            prev_upper_addr_ = upper;

            // ADSTB high -- will fall at S2 entry, latching upper address
            p.adstb.drive(Level::High);

            // Nudge transceivers now (S1) so bidir lambdas pick up the
            // correct direction at the start of next evaluate (S2).
            //   U8  (AD<->D): HiZ -- CPU disconnected during DMA
            //   U14 (cmd):    B->A -- DMA's ~MEMR/~MEMW reach system side
            //   U13 (D<->XD): IO->mem write: A (XD->D), mem->IO read: B (D->XD)
            //   U12 (D<->MD): IO->mem write: B (D->MD), mem->IO read: A (MD->D)
            {
                // U8 (AD<->D): CPU disconnected during DMA
                xcvr_->set_driving(IC_74S245::Driving::None);
                // U14 (cmd) turns B->A by its DIR pin (~DMA_AEN), so the
                // DMA's ~MEMR/~MEMW reach the system side.

                if (command_ & 0x01) {
                    // Memory-to-memory: read phase (ch0)
                    // DRAM -> MD -> U12(MD->D) -> D -> U13(D->XD) -> XD -> 8237A DB
                    xcvr_m_->set_driving(IC_74S245::Driving::A);  // MD->D
                    xcvr_x_->set_driving(IC_74S245::Driving::B);  // D->XD
                } else {
                    // Normal IO DMA
                    // U13 must stay off during DMA or it tramples D with stale XD data.
                    xcvr_x_->set_driving(IC_74S245::Driving::None);
                    // U12 (D<->MD): data path between D bus and DRAM
                    uint8_t transfer_type = (ch.mode >> 2) & 0x03;
                    if (transfer_type == 0x01) {
                        xcvr_m_->set_driving(IC_74S245::Driving::B);  // D->MD
                    } else if (transfer_type == 0x02) {
                        xcvr_m_->set_driving(IC_74S245::Driving::A);  // MD->D
                    }
                }
            }

            // Enable DMA address latches so their bidir lambdas return Output
            // at the start of next cycle (S2), before ~DMA_AEN propagates.
            u18_->set_dma_output(true);
            u19_->set_dma_output(true);


            state_ = State::S2;
            break;
        }

        case State::S2: {
            // ADSTB falling edge latches upper address into external 74S373 (U18)
            p.adstb.drive(Level::Low);

            // Keep driving DB with upper address through S2 so U18 can latch
            // on ADSTB falling edge. Release deferred to S3.

            auto& ch = ch_[active_ch_];

            if (command_ & 0x01) {
                // Memory-to-memory: read phase uses ~MEMR only.
                p.memr.drive(Level::Low);
                // U12: MD->D (read from DRAM onto D bus)
                xcvr_m_->set_driving(IC_74S245::Driving::A);
            } else {
                // Normal DMA: assert strobes based on transfer type
                uint8_t transfer_type = (ch.mode >> 2) & 0x03;
                if (transfer_type == 0x01) {
                    p.memw.drive(Level::Low);
                    p.ior.drive(Level::Low);
                } else if (transfer_type == 0x02) {
                    p.memr.drive(Level::Low);
                    p.iow.drive(Level::Low);
                }
            }



            bool compressed = (command_ & 0x08) != 0;
            if (compressed) {
                // Compressed timing skips S3; release DB and check READY here.
                release_data(p);
                state_ = (p.ready.level() == Level::High) ? State::S4 : State::S2;
            } else {
                state_ = State::S3;
            }
            break;
        }

        case State::S3:
            // Release DB (was holding upper address for U18 latch in S2).
            release_data(p);
            // Datasheet p.4: "wait states (SW) can be inserted between
            // S2 or S3 and S4 by the use of the Ready line."
            // Channel 0 (DRAM refresh): RAS-only, no device asserts READY.
            if (active_ch_ != 0 && p.ready.level() != Level::High) break;  // Sw
            state_ = State::S4;
            break;

        case State::S4: {
            auto& ch = ch_[active_ch_];

            // Deassert all strobes
            p.memr.drive(Level::High);
            p.memw.drive(Level::High);
            p.ior.drive(Level::High);
            p.iow.drive(Level::High);

            // Memory-to-memory read phase complete: capture data, switch to write phase
            if ((command_ & 0x01) && !mem2mem_write_) {
                temp_ = read_data(p);

                // Update ch0 address (source)
                bool decrement = (ch.mode & 0x20) != 0;
                if (decrement) ch.current_address--;
                else           ch.current_address++;

                // If ch0 address hold (command bit 1), restore address
                if (command_ & 0x02)
                    ch.current_address = ch.base_address;

                // Switch to ch1 for write phase
                active_ch_ = 1;
                mem2mem_write_ = true;
                state_ = State::M2M_S1;
                break;
            }

            // Update address
            bool decrement = (ch.mode & 0x20) != 0;
            if (decrement)
                ch.current_address--;
            else
                ch.current_address++;

            // Terminal count check (ch1 for m2m, active_ch_ otherwise)
            bool tc = false;
            if (ch.current_count == 0) {
                tc = true;
                ch.tc_reached = true;

                p.eop.drive(Level::Low);
                eop_pending_ = true;

                if (ch.mode & 0x10) {
                    ch.current_address = ch.base_address;
                    ch.current_count = ch.base_count;
                } else {
                    ch.masked = true;
                }
            } else {
                ch.current_count--;
            }

            // Memory-to-memory write phase complete: loop back to ch0 read
            if (mem2mem_write_) {
                mem2mem_write_ = false;
                if (tc) {
                    end_dma_service(p);
                } else {
                    // Continue: switch back to ch0 for next read
                    active_ch_ = 0;
                    state_ = State::S1;
                }
                break;
            }

            // Normal DMA: determine whether to release the bus or continue
            uint8_t mode_type = (ch.mode >> 6) & 0x03;
            bool release_bus = false;

            if (mode_type == 0x01) {
                release_bus = true;
            } else if (mode_type == 0x00) {
                release_bus = tc || (p.dreq[active_ch_].level() != Level::High);
            } else if (mode_type == 0x02) {
                release_bus = tc;
            } else {
                release_bus = tc;
            }

            if (release_bus) {
                end_dma_service(p);
            } else {
                uint8_t new_upper = static_cast<uint8_t>(ch.current_address >> 8);
                if (new_upper != prev_upper_addr_) {
                    state_ = State::S1;
                } else {
                    for (int i = 0; i < 8; ++i)
                        p.a[i].drive((ch.current_address >> i) & 1 ? Level::High : Level::Low);
                    state_ = State::S2;
                }
            }
            break;
        }

        // =====================================================================
        // Memory-to-memory write phase (ch1 destination)
        // =====================================================================
        case State::M2M_S1: {
            auto& ch = ch_[1];

            // Drive ch1 address (destination)
            for (int i = 0; i < 8; ++i)
                p.a[i].drive((ch.current_address >> i) & 1 ? Level::High : Level::Low);
            a_driving_ = true;

            uint8_t upper = static_cast<uint8_t>(ch.current_address >> 8);
            drive_data(p, upper);
            prev_upper_addr_ = upper;

            p.adstb.drive(Level::High);

            // M2M write: 8237A DB -> XD -> U13(XD->D) -> D -> U12(D->MD) -> DRAM
            xcvr_m_->set_driving(IC_74S245::Driving::B);  // D->MD
            xcvr_x_->set_driving(IC_74S245::Driving::A);  // XD->D

            state_ = State::M2M_S2;
            break;
        }

        case State::M2M_S2: {
            p.adstb.drive(Level::Low);

            // Drive temp register data onto bus
            drive_data(p, temp_);

            // Assert ~MEMW
            p.memw.drive(Level::Low);


            bool compressed = (command_ & 0x08) != 0;
            state_ = compressed ? State::M2M_S4 : State::M2M_S3;
            break;
        }

        case State::M2M_S3:
            state_ = State::M2M_S4;
            break;

        case State::M2M_S4:
            // Deassert strobes, release data, fall through to S4 for count/TC
            p.memw.drive(Level::High);
            release_data(p);
            state_ = State::S4;  // S4 handles count, TC, and looping back to ch0
            break;

        // =====================================================================
        // Verify transfer state machine
        // Pulses DACK to acknowledge the device, cycles the address counter,
        // and fires TC when done.  Does not assert AEN, memory/IO strobes,
        // or drive the data bus -- the bus stays with the CPU.
        // =====================================================================

        case State::V_S1:
            // Assert DACK for the active channel
            if (!(command_ & 0x01))
                p.dack[active_ch_].drive(Level::Low);
            state_ = State::V_S2;
            break;

        case State::V_S2:
            // Hold DACK for one cycle (device latches)
            state_ = State::V_S3;
            break;

        case State::V_S3:
            // Deassert DACK
            p.dack[active_ch_].drive(Level::High);
            state_ = State::V_S4;
            break;

        case State::V_S4: {
            // Update address and count, check TC
            auto& ch = ch_[active_ch_];
            bool decrement = (ch.mode & 0x20) != 0;
            if (decrement) ch.current_address--;
            else           ch.current_address++;

            bool tc = false;
            if (ch.current_count == 0) {
                tc = true;
                ch.tc_reached = true;
                p.eop.drive(Level::Low);
                eop_pending_ = true;
                if (ch.mode & 0x10) {
                    ch.current_address = ch.base_address;
                    ch.current_count = ch.base_count;
                } else {
                    ch.masked = true;
                }
            } else {
                ch.current_count--;
            }

            // Single transfer: always release after each byte
            // (mode_type is always checked, but verify is typically single)
            uint8_t mode_type = (ch.mode >> 6) & 0x03;
            bool release = (mode_type == 0x01) || tc;
            if (release) {
                state_ = State::SI;
                active_ch_ = -1;
                p.hrq.drive(Level::Low); hrq_driven_ = false;
            } else {
                state_ = State::V_S1;
            }
            break;
        }

        } // switch
    }

    void end_dma_service(const Pins& p) {
        int ch_idx = active_ch_;

        // Deassert ~DACK
        if (ch_idx >= 0)
            p.dack[ch_idx].drive(Level::High);

        // Release bus: HRQ and AEN drop. HOLDA clears async (U67 ~CLR).
        // AEN_BRD drops on next cycle (U98 latches HOLDA=Low).
        p.hrq.drive(Level::Low); hrq_driven_ = false;
        p.aen.drive(Level::Low);

        // Release address and data pins
        release_address(p);
        release_data(p);

        // Clear software request for the channel that just completed.
        if (ch_idx >= 0)
            ch_[ch_idx].request = false;
        if (command_ & 0x01)
            ch_[0].request = false;

        state_ = State::SI;
        active_ch_ = -1;
        mem2mem_write_ = false;


        // Bus released. HLDA will clear via U52/U67 handshake.
        // evaluate_dreq() won't re-request until HLDA is Low.
    }

    // Kept out of line so the formatting machinery stays out of the
    // force-inlined chip logic.
    __declspec(noinline) void log_ch2_count(int ch) {
        spdlog::info("[8237A] CH2 count programmed: {} ({} bytes)",
                     ch_[ch].current_count, ch_[ch].current_count + 1);
    }

    __forceinline void drive_data(const Pins& p, uint8_t value) {
        for (int i = 0; i < 8; ++i) {
            p.db[i].drive((value >> i) & 1 ? Level::High : Level::Low);
        }
        db_driving_ = true;
    }

    void release_data(const Pins& p) {
        if (!db_driving_) return;
        for (Pin db : p.db) db.release();   // copy: release() is non-const
        db_driving_ = false;
    }

    void release_address(const Pins& p) {
        if (!a_driving_) return;
        for (Pin a : p.a) a.release();   // copy: release() is non-const
        a_driving_ = false;
    }

    __forceinline uint8_t read_data(const Pins& p) const {
        uint8_t val = 0;
        for (int i = 0; i < 8; ++i) {
            if (p.db[i].level() == Level::High)
                val |= (1 << i);
        }
        return val;
    }

    bool is_dma_active() const {
        return state_ == State::S1 || state_ == State::S2 ||
               state_ == State::S3 || state_ == State::S4 ||
               state_ == State::M2M_S1 || state_ == State::M2M_S2 ||
               state_ == State::M2M_S3 || state_ == State::M2M_S4;
    }

    Pins pins_{};

    // Channel state
    struct Channel {
        uint16_t base_address = 0;
        uint16_t base_count = 0;
        uint16_t current_address = 0;
        uint16_t current_count = 0;
        uint8_t mode = 0;           // mode register value
        bool masked = true;         // masked = DMA requests blocked
        bool request = false;       // software request pending
        bool tc_reached = false;    // terminal count flag (for status)
    };
    Channel ch_[4];

    // Internal registers
    uint8_t command_ = 0;       // command register
    uint8_t status_ = 0;        // status register (TC flags + DREQ status)
    uint8_t temp_ = 0;          // temporary register
    bool flip_flop_ = false;    // byte flip-flop (false=low byte, true=high byte)

    // DMA state machine -- matches datasheet Figure 11:
    //   SI: idle, polling DREQ
    //   BusRequested: HRQ asserted, waiting for HLDA
    //   S1-S4: active DMA transfer states
    State state_ = State::SI;
    int active_ch_ = -1;        // which channel is currently active
    bool disabled_ = false;     // controller disabled (command bit 2)

    bool db_driving_ = false;   // true when we're actively driving data bus
    bool hrq_driven_ = false;   // true when HRQ is High (avoid reading own output)
    bool a_driving_ = false;    // true when we're driving address pins A0-A7
    bool write_pending_ = false; // deferred bus write (data not yet on bus)
    bool read_pending_ = false;  // deferred bus read
    bool eop_pending_ = false;   // EOP asserted this cycle, deassert next cycle
    IC_74S245* xcvr_ = nullptr;      // U8:  AD<->D transceiver
    IC_74S245* xcvr_m_ = nullptr;    // U12: D<->MD transceiver (DRAM)
    IC_74S245* xcvr_x_ = nullptr;    // U13: D<->XD transceiver (ISA)
    IC_74S245* xcvr_c_ = nullptr;    // U14: cmd strobe transceiver
    IC_74S373* u18_ = nullptr;       // DMA upper address latch
    IC_74LS670* u19_ = nullptr;      // DMA page register
    IC_8288* bus_ctrl_ = nullptr;    // 8288: check bus_hold() before asserting HRQ
    bool mem2mem_write_ = false; // true during write phase of mem-to-mem transfer
    uint8_t prev_upper_addr_ = 0; // last A8-A15 latched, for S1 skip optimization

    // Edge tracking
    Level reset_prev_ = Level::HiZ;
    Level iow_prev_ = Level::HiZ;
    Level cs_prev_ = Level::HiZ;
    Level ior_prev_ = Level::HiZ;
    Level clk_prev_ = Level::HiZ;
    Level hlda_prev_ = Level::HiZ;

    BENCH_CG_PINS(false)
};

} // namespace bench
