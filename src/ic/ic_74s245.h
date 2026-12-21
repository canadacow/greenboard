#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74S245 Octal Bus Transceiver.
//
// 20-pin DIP. U8 on the 5150 (data bus transceiver).
//
// Standard pinout:
//   Pin  1: ~G (gate/enable, active low)
//   Pin  2: A1    Pin 18: B1
//   Pin  3: A2    Pin 17: B2
//   Pin  4: A3    Pin 16: B3
//   Pin  5: A4    Pin 15: B4
//   Pin  6: A5    Pin 14: B5
//   Pin  7: A6    Pin 13: B6
//   Pin  8: A7    Pin 12: B7
//   Pin  9: A8    Pin 11: B8
//   Pin 10: GND
//   Pin 19: DIR (direction: High=A->B, Low=B->A)
//   Pin 20: VCC
//
// 5150 wiring (U8):
//   A side = CPU local bus (AD0-AD7)
//   B side = system data bus (D0-D7)
//   ~G = ~DEN from 8288
//   DIR = DT/~R from 8288 (via gating logic)
//
// Threading: InlineComponent -- combinational, no thread.
class IC_74S245 : public CallbackComponent {
public:
    explicit IC_74S245();

    void install(Socket& socket);

    // Track which side we're currently driving (only release what we drove)
    // AIfDir: a CPU read is in progress, so the direction is B->A only if
    // this chip's own DIR pin says so; otherwise it drives neither side.
    // Resolved to A or None when the direction is committed. For U13,
    // whose DIR (U27 gate 1) is Low only for ROM and on-board port reads:
    // on every other read the data comes from the D side (RAM, ISA card),
    // and driving XD onto D would put whatever XD last held onto the bus
    // beside the real data. (The real chip then drives D->XD. Nothing on
    // the XD side is selected in that case, and modelling it would make
    // DRAM -> D -> XD -> 8237A -> ~DACK0 -> RAM select a dependency loop.)
    enum class Driving { None, A, B, AIfDir };

    // Force re-evaluation (used when a driving component folds this
    // transceiver's timing into its own wave, e.g. 8288 folding U8).
    void evaluate_now() { on_cycle(nullptr); }

    struct Pins {
        PinBlock<8> a;   // A side (contiguous, pair-ordered)
        PinBlock<8> b;   // B side (contiguous, pair-ordered)
        Pin g;           // Pin  1: ~G (enable)
        Pin dir;         // Pin 19: DIR
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // driving_ is settled in dir_ab() before this runs, so the DAG is
        // ordered for it: from the DIR pin on a pin-driven chip (U14), else
        // from what the bus controller (8288/8237A) staged with set_driving().

        Level buf[8];
        if (driving_ == Driving::A) {
            p.b.read(buf);
            p.a.drive(buf);
        }

        if (driving_ == Driving::B) {
            p.a.read(buf);
            p.b.drive(buf);
        }
    }

    // Set direction from bus controller (8288/8237A).
    // Ignored on a pin-driven chip (set_follow_dir_pin); otherwise this is
    // the authority on direction and the DIR pin is not read.
    // Defined inline: reached from the 8288 / 8237A per-cycle logic, which
    // compiled DAG code inlines from headers only.
    void set_driving(Driving driving) {
        pending_driving_ = driving;
    }

    // Force a transfer in a specific direction, bypassing the DIR pin.
    // Used when the DIR pin hasn't propagated yet (e.g. U13's DIR comes
    // from U27 in wave 7, but the 8288 nudges U13 from wave 2).
    //   a_to_b=true  -> drive B from A (write direction)
    //   a_to_b=false -> drive A from B (read direction)
    void transfer(bool a_to_b);

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

private:
    void release_outputs();

    Pins pins_{};

    enum class Driving driving_ = Driving::None;       // active (read by on_cycle)
    enum class Driving pending_driving_ = Driving::None; // staged (committed by bidir lambda)
    bool follow_dir_pin_ = false;  // board configuration, set at wiring
public:
    // Direction comes from this chip's DIR pin; nothing steers it. For a
    // transceiver whose ~G is tied Low and whose DIR is a plain board
    // signal (U14: DIR = ~DMA_AEN).
    void set_follow_dir_pin(bool on) { follow_dir_pin_ = on; }

    // Direction of the paired A/B block (see install()). Inlined by
    // compiled DAG code; the direction lambda calls it with pins_.
    // Has a side effect: commits the staged direction.
    __forceinline BidirDir dir_ab(const Pins& p) {
        // A pin-driven chip takes its direction from its own DIR pin, as
        // the real part does: High = A->B, Low = B->A.
        if (follow_dir_pin_) {
            Level d = p.dir.level();
            driving_ = d == Level::High ? Driving::B
                     : d == Level::Low  ? Driving::A : Driving::None;
            pending_driving_ = driving_;
            return driving_ == Driving::A ? BidirDir::Output
                 : driving_ == Driving::B ? BidirDir::Input : BidirDir::HiZ;
        }
        // Commit pending direction from bus controller.
        driving_ = pending_driving_;
        if (driving_ == Driving::AIfDir)
            driving_ = (p.dir.level() == Level::High) ? Driving::None : Driving::A;
        switch (driving_) {
            case Driving::A: return BidirDir::Output;  // B->A: A is output
            case Driving::B: return BidirDir::Input;   // A->B: B is output
            default:         return BidirDir::HiZ;
        }
    }

    Driving driving() const { return driving_; }
    Driving pending() const { return pending_driving_; }

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(driving_, pending_driving_);
    }

    BENCH_CG_PINS(false)
};

} // namespace bench
