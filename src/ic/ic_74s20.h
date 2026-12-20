#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74S20 Dual 4-Input NAND Gate.
//
// 14-pin DIP. U64 on the 5150 (ROM address decode).
//
// Pinout:
//   Pin  1: A1       (gate 1 input)
//   Pin  2: B1       (gate 1 input)
//   Pin  3: NC
//   Pin  4: C1       (gate 1 input)
//   Pin  5: D1       (gate 1 input)
//   Pin  6: Y1       (gate 1 output)
//   Pin  7: GND
//   Pin  8: Y2       (gate 2 output)
//   Pin  9: A2       (gate 2 input)
//   Pin 10: B2       (gate 2 input)
//   Pin 11: NC
//   Pin 12: C2       (gate 2 input)
//   Pin 13: D2       (gate 2 input)
//   Pin 14: VCC
//
// Behavior (per gate):
//   Y = ~(A & B & C & D)
//   Output is Low only when all four inputs are High.
//
// Template parameter MASK: bit 0 = gate 1, bit 1 = gate 2.
// Only gates with their bit set are evaluated and driven.
//
// Threading: CallbackComponent -- combinational, no fiber.
template<uint8_t MASK = 0x03>
class IC_74S20 : public CallbackComponent {
public:
    IC_74S20() : CallbackComponent("74S20") { set_description("Dual 4-In NAND"); }

    void install(Socket& socket) {
        auto connect_pin = [&](int p) -> Pin {
            Signal* s = socket.pin_signal(p);
            if (s) s->connect(this);
            return s ? s->pin() : Pin{};
        };
        auto pin = [&](int p) -> Pin {
            Signal* s = socket.pin_signal(p);
            return s ? s->pin() : Pin{};
        };

        if constexpr (MASK & 0x01) {
            pins_.a1 = connect_pin(1);
            pins_.b1 = connect_pin(2);
            pins_.c1 = connect_pin(4);
            pins_.d1 = connect_pin(5);
            pins_.y1 = pin(6);
            declare_input(pins_.a1); declare_input(pins_.b1); declare_input(pins_.c1); declare_input(pins_.d1);
            declare_output(pins_.y1);
        }

        if constexpr (MASK & 0x02) {
            pins_.a2 = connect_pin(9);
            pins_.b2 = connect_pin(10);
            pins_.c2 = connect_pin(12);
            pins_.d2 = connect_pin(13);
            pins_.y2 = pin(8);
            declare_input(pins_.a2); declare_input(pins_.b2); declare_input(pins_.c2); declare_input(pins_.d2);
            declare_output(pins_.y2);
        }

        // VCC
        Signal* vcc = socket.pin_signal(14);
        if (vcc) vcc->connect(this);
    }

protected:
    void on_power_on() override { eval(pins_); }

    void on_power_off() override {
        if constexpr (MASK & 0x01) pins_.y1.release();
        if constexpr (MASK & 0x02) pins_.y2.release();
    }

    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        Pin a1, b1, c1, d1, y1;
        Pin a2, b2, c2, d2, y2;
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // NAND: output Low only when all inputs High(1). Sum == 4 iff all High.
        if constexpr (MASK & 0x01) {
            int8_t sum = p.a1.level() + p.b1.level() + p.c1.level() + p.d1.level();
            p.y1.drive(sum == 4 ? Level::Low : Level::High);
        }
        if constexpr (MASK & 0x02) {
            int8_t sum = p.a2.level() + p.b2.level() + p.c2.level() + p.d2.level();
            p.y2.drive(sum == 4 ? Level::Low : Level::High);
        }
    }

private:
    Pins pins_{};

    BENCH_CG_PINS(false)
};

} // namespace bench
