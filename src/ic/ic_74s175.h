#pragma once
#include "core/callback_component.h"
#include "board/socket.h"

namespace bench {

// 74S175 Quad D Flip-Flop (Schottky).
//
// 16-pin DIP. Four positive-edge-triggered D flip-flops with
// complementary outputs and asynchronous master clear.
//
// Pin functions:
//   Pin  1: ~CLR  (input, master clear -- active low, async)
//   Pin  2: 1Q    (output)
//   Pin  3: ~1Q   (output, complement)
//   Pin  4: 1D    (input)
//   Pin  5: 2D    (input)
//   Pin  6: ~2Q   (output, complement)
//   Pin  7: 2Q    (output)
//   Pin  8: GND
//   Pin  9: CLK   (input, clock -- rising edge triggered)
//   Pin 10: Q2    (output)
//   Pin 11: ~Q2   (output, complement)
//   Pin 12: D2    (input)
//   Pin 13: D3    (input)
//   Pin 14: ~Q3   (output, complement)
//   Pin 15: Q3    (output)
//   Pin 16: VCC
//
// U26 on the 5150:
//   FF0+FF1: 2-stage keyboard data synchronizer (KBD_DATA -> 1D -> 1Q=2D -> ~2Q)
//   FF2: PCLK / 2 divider (~3Q fed back to 3D, 3Q = 1.193 MHz PIT clock)
//   FF3: unused
//
// Threading: Inline IC. Executes synchronously in the driving thread.
// CLK rising edge latches D inputs, ~CLR async clears all outputs.
class IC_74S175 : public CallbackComponent {
public:
    IC_74S175() : CallbackComponent("74S175") { set_description("Quad D Flip-Flop"); }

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

        pins_.clr = connect_pin(1);
        pins_.clk = connect_pin(9);
        pins_.vcc = connect_pin(16);

        pins_.d[0] = connect_pin(4);
        pins_.d[1] = connect_pin(5);
        pins_.d[2] = connect_pin(12);
        pins_.d[3] = connect_pin(13);

        pins_.q[0] = pin(2);
        pins_.q[1] = pin(7);
        pins_.q[2] = pin(10);
        pins_.q[3] = pin(15);

        pins_.nq[0] = pin(3);
        pins_.nq[1] = pin(6);
        pins_.nq[2] = pin(11);
        pins_.nq[3] = pin(14);

        declare_input(pins_.clr); declare_input(pins_.clk);
        for (int i = 0; i < 4; ++i) declare_async_input(pins_.d[i]);
        for (int i = 0; i < 4; ++i) { declare_output(pins_.q[i]); declare_output(pins_.nq[i]); }
    }

    // Override a specific D pin from async to sync (adds DAG edge).
    void set_d_sync(int index) { declare_input(pins_.d[index]); }

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(clr_prev_);
    }

protected:
    void on_power_on() override {
        clr_prev_ = Level::HiZ;
        drive_clear(pins_);
    }

    void on_power_off() override {
        pins_.q[0].release(); pins_.nq[0].release();
        pins_.q[1].release(); pins_.nq[1].release();
        pins_.q[2].release(); pins_.nq[2].release();
        pins_.q[3].release(); pins_.nq[3].release();
    }

    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        Pin clr;
        Pin clk;
        Pin vcc;
        Pin d[4];
        Pin q[4];
        Pin nq[4];
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        Level clr = p.clr.level();

        // ~CLR falling edge: async clear
        if (clr == Level::Low && clr_prev_ != Level::Low)
            drive_clear(p);
        clr_prev_ = clr;

        // Latch D -> Q, ~Q every cycle (when not cleared)
        if (clr != Level::Low) {
            int8_t v;
            v = (int8_t)p.d[0].level(); p.q[0].drive((Level)(v | (v - 1))); p.nq[0].drive((Level)((-v) | 1));
            v = (int8_t)p.d[1].level(); p.q[1].drive((Level)(v | (v - 1))); p.nq[1].drive((Level)((-v) | 1));
            v = (int8_t)p.d[2].level(); p.q[2].drive((Level)(v | (v - 1))); p.nq[2].drive((Level)((-v) | 1));
            v = (int8_t)p.d[3].level(); p.q[3].drive((Level)(v | (v - 1))); p.nq[3].drive((Level)((-v) | 1));
        }
    }

private:
    static __forceinline void drive_clear(const Pins& p) {
        p.q[0].drive(Level::Low); p.nq[0].drive(Level::High);
        p.q[1].drive(Level::Low); p.nq[1].drive(Level::High);
        p.q[2].drive(Level::Low); p.nq[2].drive(Level::High);
        p.q[3].drive(Level::Low); p.nq[3].drive(Level::High);
    }

    Pins pins_{};
    Level clr_prev_ = Level::HiZ;

    BENCH_CG_PINS(false)
};

} // namespace bench
