#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <algorithm>
#include <spdlog/spdlog.h>

namespace bench {

// 74S08 Quad 2-Input AND Gate (Schottky).
//
// 14-pin DIP. U49/U97 on the 5150.
//
// Pinout:
//   Pin  1: A1       Pin  8: Y3
//   Pin  2: B1       Pin  9: A3
//   Pin  3: Y1       Pin 10: B3
//   Pin  4: A2       Pin 11: Y4
//   Pin  5: B2       Pin 12: A4
//   Pin  6: Y2       Pin 13: B4
//   Pin  7: GND      Pin 14: VCC
//
// Template parameters:
//   MODES: 2 bits per gate (LSB = gate 0), encoding per-gate behavior:
//     00 = dead      -- output Low, no input reads
//     01 = pass A    -- output = A, one read
//     10 = pass B    -- output = B, one read
//     11 = full AND  -- output = min(A, B), two reads
//   SHARED_B: when true, all B inputs are the same signal.
//     Read b_[0] once and reuse for all gates.
//
// All 4 output pins must be contiguous in SignalPool (asserted at install).
//
// Threading: CallbackComponent -- combinational, no fiber.
template<uint8_t MODES = 0xFF, bool SHARED_B = false>
class IC_74S08 : public CallbackComponent {
    static constexpr uint8_t M0 = MODES & 3;
    static constexpr uint8_t M1 = (MODES >> 2) & 3;
    static constexpr uint8_t M2 = (MODES >> 4) & 3;
    static constexpr uint8_t M3 = (MODES >> 6) & 3;

public:
    IC_74S08() : CallbackComponent("74S08") { set_description("Quad 2-In AND"); }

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

        // Gate 1: pins 1,2 -> 3
        pins_.a[0] = connect_pin(1);
        pins_.b[0] = connect_pin(2);
        pins_.y[0] = pin(3);

        // Gate 2: pins 4,5 -> 6
        pins_.a[1] = connect_pin(4);
        pins_.b[1] = connect_pin(5);
        pins_.y[1] = pin(6);

        // Gate 3: pins 9,10 -> 8
        pins_.a[2] = connect_pin(9);
        pins_.b[2] = connect_pin(10);
        pins_.y[2] = pin(8);

        // Gate 4: pins 12,13 -> 11
        pins_.a[3] = connect_pin(12);
        pins_.b[3] = connect_pin(13);
        pins_.y[3] = pin(11);

        for (int i = 0; i < 4; ++i) {
            declare_input(pins_.a[i]);
            declare_input(pins_.b[i]);
            declare_output(pins_.y[i]);
        }

        // Require all 4 output slots contiguous.
        {
            int y0 = pins_.y[0].idx;
            for (int i = 1; i < 4; ++i) {
                if (pins_.y[i].idx != y0 + i) {
                    spdlog::critical("[{}] output pins not contiguous: gate {} idx {} != {} + {}",
                                     name(), i, pins_.y[i].idx, y0, i);
                    std::_Exit(1);
                }
            }
            pins_.out.base = y0;
        }

        Signal* vcc = socket.pin_signal(14);
        if (vcc) vcc->connect(this);
    }

protected:
    void on_power_on() override { eval(pins_); }

    void on_power_off() override { pins_.out.release(); }

    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    // y[] is install-time only (direction declarations and the contiguity
    // check); eval drives the outputs through the out block.
    struct Pins {
        Pin a[4], b[4], y[4];
        PinBlock<4> out;
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level r[4];
        if constexpr (SHARED_B) {
            Level b = p.b[0].level();
            r[0] = gate_eval<M0>(p.a[0].level(), b);
            r[1] = gate_eval<M1>(p.a[1].level(), b);
            r[2] = gate_eval<M2>(p.a[2].level(), b);
            r[3] = gate_eval<M3>(p.a[3].level(), b);
        } else {
            r[0] = gate_eval<M0>(p.a[0].level(), p.b[0].level());
            r[1] = gate_eval<M1>(p.a[1].level(), p.b[1].level());
            r[2] = gate_eval<M2>(p.a[2].level(), p.b[2].level());
            r[3] = gate_eval<M3>(p.a[3].level(), p.b[3].level());
        }
        p.out.drive(r);
    }

private:
    template<uint8_t MODE>
    static Level gate_eval(Level a, Level b) {
        if constexpr (MODE == 0) return Level::Low;
        else if constexpr (MODE == 1) return a;
        else if constexpr (MODE == 2) return b;
        else return std::min(a, b);
    }

    Pins pins_{};

    BENCH_CG_PINS(false)
};

} // namespace bench
