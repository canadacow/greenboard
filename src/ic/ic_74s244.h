#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <cstring>
#include <spdlog/spdlog.h>

namespace bench {

// 74S244 Octal Tri-State Buffer (Schottky, non-inverting).
//
// 20-pin DIP. U15, U16, U17, U23 on the 5150.
//
// Two independent groups of 4 buffers, each with its own ~G (enable).
// Interleaved pinout: group 1 inputs on top-left, outputs on bottom-right,
// group 2 inputs on bottom-left, outputs on top-right.
//
// Pinout:
//   Pin  1: ~1G     (group 1 enable, active low)
//   Pin  2: 1A1     (group 1 input)
//   Pin  3: 2Y4     (group 2 output)
//   Pin  4: 1A2     (group 1 input)
//   Pin  5: 2Y3     (group 2 output)
//   Pin  6: 1A3     (group 1 input)
//   Pin  7: 2Y2     (group 2 output)
//   Pin  8: 1A4     (group 1 input)
//   Pin  9: 2Y1     (group 2 output)
//   Pin 10: GND
//   Pin 11: 2A1     (group 2 input)
//   Pin 12: 1Y4     (group 1 output)
//   Pin 13: 2A2     (group 2 input)
//   Pin 14: 1Y3     (group 1 output)
//   Pin 15: 2A3     (group 2 input)
//   Pin 16: 1Y2     (group 1 output)
//   Pin 17: 2A4     (group 2 input)
//   Pin 18: 1Y1     (group 1 output)
//   Pin 19: ~2G     (group 2 enable, active low)
//   Pin 20: VCC
//
// Behavior:  Y = A when ~G Low,  Y = HiZ when ~G High.
//   TTL: floating/HiZ input treated as High -> output High.
//   Buffer formula: level | (level - 1)
//
// Threading: CallbackComponent -- combinational, no fiber.
class IC_74S244 : public CallbackComponent {
public:
    IC_74S244() : CallbackComponent("74S244") { set_description("Octal Buffer"); }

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

        // Enable pins
        pins_.g1 = connect_pin(1);   // ~1G (group 1 enable, active low)
        pins_.g2 = connect_pin(19);  // ~2G (group 2 enable, active low)

        // Group 1: inputs (2,4,6,8) -> outputs (18,16,14,12)
        pins_.grp1[0].a = connect_pin(2);  pins_.grp1[0].y = pin(18);  // 1A1 -> 1Y1
        pins_.grp1[1].a = connect_pin(4);  pins_.grp1[1].y = pin(16);  // 1A2 -> 1Y2
        pins_.grp1[2].a = connect_pin(6);  pins_.grp1[2].y = pin(14);  // 1A3 -> 1Y3
        pins_.grp1[3].a = connect_pin(8);  pins_.grp1[3].y = pin(12);  // 1A4 -> 1Y4

        // Group 2: inputs (11,13,15,17) -> outputs (9,7,5,3)
        pins_.grp2[0].a = connect_pin(11); pins_.grp2[0].y = pin(9);   // 2A1 -> 2Y1
        pins_.grp2[1].a = connect_pin(13); pins_.grp2[1].y = pin(7);   // 2A2 -> 2Y2
        pins_.grp2[2].a = connect_pin(15); pins_.grp2[2].y = pin(5);   // 2A3 -> 2Y3
        pins_.grp2[3].a = connect_pin(17); pins_.grp2[3].y = pin(3);   // 2A4 -> 2Y4

        // VCC
        Signal* vcc = socket.pin_signal(20);
        if (vcc) vcc->connect(this);

        // ~G1 and ~G2 feed bidir lambdas (sampled at permutation time), async.
        declare_input(pins_.g1);
        declare_input(pins_.g2);
        for (auto& b : pins_.grp1) { declare_input(b.a); declare_input(b.y); declare_output(b.y); }
        for (auto& b : pins_.grp2) { declare_input(b.a); declare_input(b.y); declare_output(b.y); }

        // Where a group's four inputs and four outputs each sit in
        // consecutive pool slots, move the group as one 32-bit word.
        pins_.blk1 = contiguous(pins_.grp1) ? 1 : 0;
        pins_.blk2 = contiguous(pins_.grp2) ? 1 : 0;
        spdlog::info("[{}] block access: group 1 {}, group 2 {}", socket.ref(),
                     pins_.blk1 ? "yes" : "no", pins_.blk2 ? "yes" : "no");
    }

protected:
    void on_power_on() override { }
    void on_power_off() override { }

    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Buffer {
        Pin a, y;    // input, output
    };

    struct Pins {
        int blk1, blk2;   // nonzero: group moves as one 32-bit word (set at install)
        Buffer grp1[4];   // group 1: pins 2->18, 4->16, 6->14, 8->12
        Buffer grp2[4];   // group 2: pins 11->9, 13->7, 15->5, 17->3
        Pin g1;           // ~1G (pin 1)
        Pin g2;           // ~2G (pin 19)
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        if (p.g1.level() == Level::Low) {
            if (p.blk1) buffer4(p.grp1[0].a.idx, p.grp1[0].y.idx);
            else {
            int8_t v;
            v = (int8_t)p.grp1[0].a.level(); p.grp1[0].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp1[1].a.level(); p.grp1[1].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp1[2].a.level(); p.grp1[2].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp1[3].a.level(); p.grp1[3].y.drive((Level)(v | (v - 1)));
            }
        }
        if (p.g2.level() == Level::Low) {
            if (p.blk2) buffer4(p.grp2[0].a.idx, p.grp2[0].y.idx);
            else {
            int8_t v;
            v = (int8_t)p.grp2[0].a.level(); p.grp2[0].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp2[1].a.level(); p.grp2[1].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp2[2].a.level(); p.grp2[2].y.drive((Level)(v | (v - 1)));
            v = (int8_t)p.grp2[3].a.level(); p.grp2[3].y.drive((Level)(v | (v - 1)));
            }
        }
    }

private:

    // True when a[0..3] and y[0..3] are each four consecutive real slots.
    static bool contiguous(const Buffer (&g)[4]) {
        if (g[0].a.idx == 0 || g[0].y.idx == 0) return false;
        for (int i = 1; i < 4; ++i)
            if (g[i].a.idx != g[0].a.idx + i || g[i].y.idx != g[0].y.idx + i)
                return false;
        return true;
    }

    // Four buffers at once. Per byte this is the same level | (level - 1):
    // High (0x01) stays High, Low (0xFF) and HiZ (0x00) become Low (0xFF).
    static void buffer4(int a_base, int y_base) {
#ifdef BENCH_PIN_VALIDATION
        for (int i = 0; i < 4; ++i) SignalPool::check_read(a_base + i);
#endif
        uint32_t v;
        std::memcpy(&v, &SignalPool::levels[a_base], 4);
        const uint32_t high = v & ~(v >> 1) & 0x01010101u;   // 1 where byte == 0x01
        const uint32_t out = high | ((high ^ 0x01010101u) * 0xFFu);
#ifdef BENCH_PIN_VALIDATION
        for (int i = 0; i < 4; ++i)
            SignalPool::check_write(y_base + i, Level(int8_t(out >> (8 * i))));
#endif
        std::memcpy(&SignalPool::levels[y_base], &out, 4);
    }

    Pins pins_{};

    BENCH_CG_PINS(false)
};

} // namespace bench
