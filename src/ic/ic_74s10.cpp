#include "ic/ic_74s10.h"

namespace bench {

IC_74S10::IC_74S10() : CallbackComponent("74S10") { set_description("Triple 3-In NAND"); }

void IC_74S10::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    // Gate 1: pins 1,2,13 -> 12
    pins_.g[0].a = connect_pin(1);
    pins_.g[0].b = connect_pin(2);
    pins_.g[0].c = connect_pin(13);
    pins_.g[0].y = pin(12);

    // Gate 2: pins 3,4,5 -> 6
    pins_.g[1].a = connect_pin(3);
    pins_.g[1].b = connect_pin(4);
    pins_.g[1].c = connect_pin(5);
    pins_.g[1].y = pin(6);

    // Gate 3: pins 9,10,11 -> 8
    pins_.g[2].a = connect_pin(9);
    pins_.g[2].b = connect_pin(10);
    pins_.g[2].c = connect_pin(11);
    pins_.g[2].y = pin(8);

    // VCC
    Signal* vcc = socket.pin_signal(14);
    if (vcc) vcc->connect(this);

    // Pin directions
    for (auto& g : pins_.g) {
        declare_input(g.a);
        declare_input(g.b);
        declare_input(g.c);
        declare_output(g.y);
    }
}

void IC_74S10::on_power_on() {
    eval(pins_);
}

void IC_74S10::on_power_off() {
    for (auto& g : pins_.g)
        g.y.release();
}

} // namespace bench
