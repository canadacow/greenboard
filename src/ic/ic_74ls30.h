#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74LS30 8-Input NAND Gate (Low-Power Schottky).
//
// 14-pin DIP. U5 on the 5150 (bus grant logic).
//
// Pinout:
//   Pin  1: A       (input)
//   Pin  2: B       (input)
//   Pin  3: C       (input)
//   Pin  4: D       (input)
//   Pin  5: E       (input)
//   Pin  6: F       (input)
//   Pin  7: GND
//   Pin  8: Y       (output = ~(A & B & C & D & E & F & G & H))
//   Pin  9: NC
//   Pin 10: NC
//   Pin 11: G       (input)
//   Pin 12: H       (input)
//   Pin 13: NC
//   Pin 14: VCC
//
// Threading: CallbackComponent -- combinational, no fiber.
class IC_74LS30 : public CallbackComponent {
public:
    IC_74LS30();

    void install(Socket& socket);

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        Pin in[8];   // A-H: pins 1-6, 11, 12
        Pin y;       // Y: pin 8
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // Y = ~(A & B & C & D & E & F & G & H)
        bool all_high = true;
        for (int i = 0; i < 8; ++i) {
            if (p.in[i].level() != Level::High) {
                all_high = false;
                break;
            }
        }
        p.y.drive(all_high ? Level::Low : Level::High);
    }

private:
    Pins pins_{};

    BENCH_CG_PINS(false)
};

} // namespace bench
