#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74S74 Dual D Flip-Flop with Preset and Clear (Schottky).
//
// 14-pin DIP. U67, U82, U96 on the 5150.
//
// Pinout:
//   Pin  1: ~CLR1    (async clear FF1, active low)
//   Pin  2: D1       (data input FF1)
//   Pin  3: CLK1     (clock input FF1, positive-edge triggered)
//   Pin  4: ~PRE1    (async preset FF1, active low)
//   Pin  5: Q1       (output FF1)
//   Pin  6: ~Q1      (complementary output FF1)
//   Pin  7: GND
//   Pin  8: ~Q2      (complementary output FF2)
//   Pin  9: Q2       (output FF2)
//   Pin 10: ~PRE2    (async preset FF2, active low)
//   Pin 11: CLK2     (clock input FF2, positive-edge triggered)
//   Pin 12: D2       (data input FF2)
//   Pin 13: ~CLR2    (async clear FF2, active low)
//   Pin 14: VCC
//
// Behavior (per flip-flop):
//   ~CLR=L, ~PRE=H -> Q=L, ~Q=H  (clear)
//   ~CLR=H, ~PRE=L -> Q=H, ~Q=L  (preset)
//   ~CLR=L, ~PRE=L -> Q=H, ~Q=H  (both asserted, indeterminate)
//   ~CLR=H, ~PRE=H -> rising CLK edge latches D
//
// Threading: CallbackComponent -- sequential, no fiber.
class IC_74S74 : public CallbackComponent {
public:
    // async_clk: when true, CLK is declared async_input (breaks DAG cycles
    // for registered feedback paths like U82's N-000240 -> CLK -> N-000237).
    // edge_mask: bit i set makes FF i latch D only on a Low->High change
    // of CLK. Needed where CLK is an ordinary signal that sits High most
    // of the time (U67 FF2: PIT OUT1), which a level latch re-latches on
    // every clock.
    explicit IC_74S74(bool async_clk = false, unsigned edge_mask = 0);

    void install(Socket& socket);

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        for (int i = 0; i < 2; ++i)
            ar(ff_[i].q_state, ff_[i].clk_prev);
    }

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct FFPins {
        Pin clr, d, clk, pre, q, nq;
    };
    struct Pins { FFPins ff[2]; };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        for (int i = 0; i < 2; ++i)
            update_ff(p.ff[i], ff_[i]);
    }

private:
    // Flip-flop state (pins live in Pins).
    struct FF {
        bool q_state = false;
        Level clk_prev = Level::HiZ;
        bool edge = false;         // wiring, not state: see edge_mask
    };

    static __forceinline void update_ff(const FFPins& f, FF& s) {
        bool clr = f.clr.level() == Level::Low;
        bool pre = f.pre.level() == Level::Low;

        if (clr && pre) {
            // Both asserted: Q=H, ~Q=H (indeterminate)
            s.q_state = true;
            f.q.drive(Level::High);
            f.nq.drive(Level::High);
            s.clk_prev = f.clk.level();
        } else if (clr) {
            s.q_state = false;
            drive_ff(f, s);
            s.clk_prev = f.clk.level();
        } else if (pre) {
            s.q_state = true;
            drive_ff(f, s);
            s.clk_prev = f.clk.level();
        } else {
            // Latch D when CLK is High.
            // The real 74S74 is edge-triggered, but in this architecture CLK
            // is never driven by the 8284A (each evaluate() = one implicit tick).
            // Signals derived from CLK (e.g. nclk88) are held constant, so edge
            // detection never fires.  Transparent-latch on CLK High matches the
            // 74S175 approach used elsewhere.
            Level clk_now = f.clk.level();
            if (clk_now == Level::High &&
                (!s.edge || s.clk_prev == Level::Low)) {
                s.q_state = f.d.level() == Level::High;
            }
            s.clk_prev = clk_now;
            drive_ff(f, s);
        }

    }

    static __forceinline void drive_ff(const FFPins& f, const FF& s) {
        f.q.drive(s.q_state ? Level::High : Level::Low);
        f.nq.drive(s.q_state ? Level::Low : Level::High);
    }

    Pins pins_{};
    FF ff_[2];
    bool async_clk_ = false;

    BENCH_CG_PINS(false)
};

} // namespace bench
