#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74S158 Quad 2-to-1 Multiplexer with Inverted Outputs (Schottky).
//
// 16-pin DIP. U62 and U79 on the 5150 (DRAM address multiplexer).
//
// Pinout:
//   Pin  1: SELECT   (common select for all 4 muxes)
//   Pin  2: I0a      (mux A, input 0)
//   Pin  3: I1a      (mux A, input 1)
//   Pin  4: Ya       (mux A, inverted output)
//   Pin  5: I0b      (mux B, input 0)
//   Pin  6: I1b      (mux B, input 1)
//   Pin  7: Yb       (mux B, inverted output)
//   Pin  8: GND
//   Pin  9: Yc       (mux C, inverted output)
//   Pin 10: I1c      (mux C, input 1)
//   Pin 11: I0c      (mux C, input 0)
//   Pin 12: Yd       (mux D, inverted output)
//   Pin 13: I1d      (mux D, input 1)
//   Pin 14: I0d      (mux D, input 0)
//   Pin 15: ~STROBE  (active-low enable; active = outputs follow mux)
//   Pin 16: VCC
//
// Behavior (per channel, active when ~STROBE is Low):
//   Y = ~(SELECT ? I1 : I0)
//   When ~STROBE is High, all Y outputs are High.
//
// On the 5150: SELECT = ADDR_SEL, ~STROBE = GND (always enabled).
//   Low: MA = ~(row address A0-A7)
//   High: MA = ~(col address A8-A15)
//
// Threading: CallbackComponent -- combinational, no fiber.
class IC_74S158 : public CallbackComponent {
public:
    IC_74S158();

    void install(Socket& socket);

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Mux {
        Pin i0, i1, y;
    };
    struct Pins {
        Pin select;   // Pin 1
        Pin strobe;   // Pin 15
        Mux m[4];
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // ~STROBE High -> all outputs High (disabled)
        if (p.strobe.level() == Level::High) {
            for (auto& m : p.m)
                m.y.drive(Level::High);
            return;
        }

        bool sel = p.select.level() == Level::High;
        for (int i = 0; i < 4; ++i) {
            auto& m = p.m[i];
            Level chosen = sel ? m.i1.level() : m.i0.level();
            m.y.drive(chosen == Level::High ? Level::Low : Level::High);
        }

#if 0  // reads partner's pins without declaration -- triggers pin validation
        if (partner_) {
            auto to_byte = [](const Mux* lo, const Mux* hi, bool use_i1) -> uint8_t {
                uint8_t v = 0;
                for (int i = 0; i < 4; ++i) {
                    Level l = use_i1 ? lo[i].i1.level() : lo[i].i0.level();
                    if (l == Level::High) v |= (1 << i);
                }
                for (int i = 0; i < 4; ++i) {
                    Level l = use_i1 ? hi[i].i1.level() : hi[i].i0.level();
                    if (l == Level::High) v |= (1 << (i + 4));
                }
                return v;
            };
            uint8_t row_src = to_byte(p.m, partner_->muxes(), false);
            uint8_t col_src = to_byte(p.m, partner_->muxes(), true);
            spdlog::debug("[MUX] ADDR_SEL={} row_src(A0-A7)=0x{:02X} col_src(A8-A15)=0x{:02X}",
                          sel ? "COL" : "ROW", row_src, col_src);
        }
#endif
    }

private:
    Pins pins_{};
    IC_74S158* partner_ = nullptr;

public:
    // Link the high-nibble mux so this (low) mux can log full bytes.
    void set_partner(IC_74S158* hi) { partner_ = hi; }
    const Mux* muxes() const { return pins_.m; }

    BENCH_CG_PINS(false)
};

} // namespace bench
