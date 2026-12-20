#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <cstring>

namespace bench {

// 74S373 Octal Transparent Latch.
//
// 20-pin DIP. U7, U9, U10 on the 5150 (address latches).
//
// Standard pinout:
//   Pin  1: ~OE (output enable, active low)
//   Pin  2: Q0    Pin  3: D0
//   Pin  4: D1    Pin  5: Q1
//   Pin  6: Q2    Pin  7: D2
//   Pin  8: D3    Pin  9: Q3
//   Pin 10: GND
//   Pin 11: LE (latch enable: High=transparent, Low=latched)
//   Pin 12: Q4    Pin 13: D4
//   Pin 14: D5    Pin 15: Q5
//   Pin 16: Q6    Pin 17: D6
//   Pin 18: D7    Pin 19: Q7
//   Pin 20: VCC
//
// Behavior:
//   LE High + ~OE Low  -> transparent: Q tracks D, outputs driven
//   LE Low  + ~OE Low  -> latched: Q holds last value, outputs driven
//   ~OE High           -> outputs tri-stated regardless of LE
//
// Threading: InlineComponent -- combinational, no thread.
class IC_74S373 : public CallbackComponent {
public:
    IC_74S373();

    /// Mark D inputs as async (cross-cycle) for DAG ordering.
    /// Use for instances where LE is pulsed briefly (e.g. ADSTB on U18)
    /// so the D->Q path is effectively cross-cycle, not combinational.
    void set_async_inputs() { async_d_ = true; }
    Level oe_level() const { return pins_.oe.level(); }

    // DMA output override: when true, bidir lambda returns Output
    // regardless of ~OE pin level. Set by 8237A one cycle ahead.
    void set_dma_output(bool en) { dma_output_ = en; }
    bool dma_output() const { return dma_output_; }

    void install(Socket& socket);

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(latch_, le_prev_, oe_active_, dma_output_);
    }

protected:
    void on_power_on() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        PinBlock<8> d;   // D inputs (contiguous)
        PinBlock<8> q;   // Q outputs (contiguous)
        Pin le;          // LE (read)
        Pin oe;          // ~OE (read)
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level le = p.le.level();

        // LE falling edge: stop tracking. latch_[] already holds the last
        // transparent-mode value -- no re-read of D pins (they may have
        // changed, e.g. AD0-AD7 released by 8088 after T1).
        le_prev_ = le;

        // Transparent mode: Q tracks D continuously.
        if (le == Level::High)
            p.d.read(latch_);

        update_outputs(p);
    }

    // Direction of the D0-D7 block (see install()). Inlined by compiled
    // DAG code; the direction lambda calls it with pins_.
    __forceinline BidirDir dir_d(const Pins& p) const {
        return p.le.level() == Level::High ? BidirDir::Input : BidirDir::HiZ;
    }

private:
    __forceinline void update_outputs(const Pins& p) {
        bool oe_low = p.oe.level() == Level::Low;
        if (oe_low) {
            p.q.drive(latch_);
            oe_active_ = true;
        } else if (oe_active_) {
            PinBlock<8> q = p.q;   // release() is non-const
            q.release();
            oe_active_ = false;
        }
    }

    Pins pins_{};

    Level latch_[8] = {};  // Latched values
    Level le_prev_ = Level::HiZ;
    bool oe_active_ = false;   // true when ~OE is Low (outputs driven)
    bool async_d_ = false;
    bool dma_output_ = false;

    BENCH_CG_PINS(false)
};

} // namespace bench
