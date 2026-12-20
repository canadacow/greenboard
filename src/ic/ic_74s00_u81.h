#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <initializer_list>

namespace bench {

// U81: 74S00 Quad NAND on the 5150 motherboard.
//
// Special case: RAS appears on both pin 2 (gate 1 input) and pin 6
// (gate 2 output). Gate 2 drives RAS from ~MEMR/~MEMW. Gate 1 reads
// RAS to produce ~REFRSH_GATE.
//
// Gate 3 on real hardware reads TD1 (delay line) outputs -- delayed
// copies of RAS. TD1 is a ~100ns analog delay, sub-clock-cycle. The
// emulator can't model sub-eval delays with a separate component, so
// gate 3 uses an internal one-eval delay of RAS instead of reading
// its physical pin inputs.
class IC_74S00_U81 : public CallbackComponent {
public:
    IC_74S00_U81();

    void install(Socket& socket);

    // U81 internally produces delayed-RAS for gate 3 (~CAS).
    // ADDR_SEL is the same delayed-RAS signal routed to the 74S158 muxes.
    void connect_addr_sel(Signal& addr_sel);

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Gate {
        Pin a, b, y;
    };
    struct Pins {
        Gate gates[4];
        Pin ras;
        Pin addr_sel;
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // Gate 2 first (drives RAS)
        {
            auto& g = p.gates[1];
            Level a = g.a.level(), b = g.b.level();
            // Bitwise &, not &&: no branch on live signal values.
            bool both = (a == Level::High) & (b == Level::High);
            Level y = both ? Level::Low : Level::High;
            g.y.drive(y);
        }

        // Gate 3: virtual TD1 -- use delayed RAS, not pin inputs.
        // Skip the update when gate 2 inputs are HiZ -- that indicates a
        // spurious re-evaluation from a bidir release-and-re-drive glitch,
        // not a real memory command.  Advancing td1_pending_ in that case
        // would collapse the row/column split into a single eval.
        {
            Level ras_now = p.gates[1].y.level();
            Level g2a = p.gates[1].a.level();
            Level g2b = p.gates[1].b.level();
            if (g2a != Level::HiZ && g2b != Level::HiZ) {
                if (p.addr_sel.idx != 0)
                    p.addr_sel.drive(td1_pending_);
                Level out = (td1_pending_ == Level::High) ? Level::Low : Level::High;
                p.gates[2].y.drive(out);
                td1_pending_ = ras_now;
            }
        }

        // Gates 1 and 4
        for (int i : {0, 3}) {
            auto& g = p.gates[i];
            bool both = (g.a.level() == Level::High) & (g.b.level() == Level::High);
            g.y.drive(both ? Level::Low : Level::High);
        }
    }

private:
    Pins pins_{};

    // Virtual TD1: previous RAS value used for gate 3 and ADDR_SEL
    Level td1_pending_ = Level::HiZ;

    BENCH_CG_PINS(false)
};

} // namespace bench
