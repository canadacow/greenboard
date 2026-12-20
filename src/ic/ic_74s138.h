#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <spdlog/spdlog.h>
#include <bit>
#include <array>

namespace bench {

// 74S138 3-to-8 Line Decoder/Demultiplexer.
//
// 16-pin DIP. U46, U47, U48, U65, U66 on the 5150 (address decode).
//
// Template parameter MASK: bitmask of active outputs (bit 0 = ~Y0, bit 7 = ~Y7).
// Only active outputs are driven; the compiler unrolls to exactly popcount(MASK)
// drive() calls per evaluation.
//
// Standard pinout:
//   Pin  1: A        (select input)
//   Pin  2: B        (select input)
//   Pin  3: C        (select input)
//   Pin  4: ~G2A     (enable, active low)
//   Pin  5: ~G2B     (enable, active low)
//   Pin  6: G1       (enable, active high)
//   Pin  7: ~Y7      (output, active low)
//   Pin  8: GND
//   Pin  9: ~Y6
//   Pin 10: ~Y5
//   Pin 11: ~Y4
//   Pin 12: ~Y3
//   Pin 13: ~Y2
//   Pin 14: ~Y1
//   Pin 15: ~Y0
//   Pin 16: VCC
//
// Behavior:
//   When G1=High AND ~G2A=Low AND ~G2B=Low:
//     The output selected by CBA (0-7) goes Low, all others High.
//   Otherwise:
//     All outputs High (inactive).
template<uint8_t MASK = 0xFF>
class IC_74S138 : public CallbackComponent {
public:
    IC_74S138() : CallbackComponent("74S138") { set_description("3-to-8 Decoder"); }

    // Make ~G2B async (for U66 where ~G2B = ~AEN from registered U98).
    void set_g2b_async() { declare_async_input(pins_.g2b); }

    void install(Socket& socket) {
        auto pin = [&](int p) -> Pin {
            Signal* s = socket.pin_signal(p);
            return s ? s->pin() : Pin{};
        };
        auto connect_pin = [&](int p) -> Pin {
            Signal* s = socket.pin_signal(p);
            if (s) s->connect(this);
            return s ? s->pin() : Pin{};
        };

        pins_.a   = connect_pin(1);
        pins_.b   = connect_pin(2);
        pins_.c   = connect_pin(3);
        pins_.g2a = connect_pin(4);
        pins_.g2b = connect_pin(5);
        pins_.g1  = connect_pin(6);

        // Outputs: ~Y0=pin15, ~Y1=pin14, ..., ~Y7=pin7
        static constexpr int y_pins[] = {15, 14, 13, 12, 11, 10, 9, 7};
        for (int i = 0; i < 8; ++i)
            pins_.y[i] = pin(y_pins[i]);

        // VCC
        Signal* vcc = socket.pin_signal(16);
        if (vcc) vcc->connect(this);

        // Pin directions
        declare_input(pins_.a); declare_input(pins_.b); declare_input(pins_.c);
        declare_input(pins_.g2a); declare_input(pins_.g2b); declare_input(pins_.g1);
        for (int i : active_)
            declare_output(pins_.y[i]);
    }

protected:
    void on_power_on() override {
        for (int i : active_)
            pins_.y[i].drive(Level::High);
    }

    void on_power_off() override {
        for (int i : active_)
            pins_.y[i].release();
    }

    void on_cycle(Fiber /*caller*/) override {
        eval(pins_);
    }

private:
    static constexpr auto active_ = []() {
        std::array<int, std::popcount(MASK)> a{};
        int n = 0;
        for (int i = 0; i < 8; ++i)
            if (MASK & (1 << i)) a[n++] = i;
        return a;
    }();

public:
    struct Pins {
        // Select inputs
        Pin a;     // Pin 1: A (LSB)
        Pin b;     // Pin 2: B
        Pin c;     // Pin 3: C (MSB)

        // Enable inputs
        Pin g2a;   // Pin 4: ~G2A (active low)
        Pin g2b;   // Pin 5: ~G2B (active low)
        Pin g1;    // Pin 6: G1 (active high)

        // Outputs (~Y0 through ~Y7, active low)
        Pin y[8];
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        bool enabled =
            p.g1.level()  == Level::High &&
            p.g2a.level() == Level::Low &&
            p.g2b.level() == Level::Low;

        if (enabled) {
            int sel = 0;
            if (p.a.level() == Level::High) sel |= 1;
            if (p.b.level() == Level::High) sel |= 2;
            if (p.c.level() == Level::High) sel |= 4;

            for (int i : active_)
                p.y[i].drive(i == sel ? Level::Low : Level::High);
        } else {
            for (int i : active_)
                p.y[i].drive(Level::High);
        }
    }

private:
    Pins pins_{};

    BENCH_CG_PINS(false)
};

} // namespace bench
