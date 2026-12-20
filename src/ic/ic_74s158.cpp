#include "ic/ic_74s158.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_74S158::IC_74S158() : CallbackComponent("74S158") { set_description("Quad 2:1 MUX Inv"); }

void IC_74S158::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    pins_.select = connect_pin(1);
    pins_.strobe = connect_pin(15);

    // Mux A: pins 2(I0), 3(I1) -> 4(Y)
    pins_.m[0].i0 = connect_pin(2);
    pins_.m[0].i1 = connect_pin(3);
    pins_.m[0].y  = pin(4);

    // Mux B: pins 5(I0), 6(I1) -> 7(Y)
    pins_.m[1].i0 = connect_pin(5);
    pins_.m[1].i1 = connect_pin(6);
    pins_.m[1].y  = pin(7);

    // Mux C: pins 11(I0), 10(I1) -> 9(Y)
    pins_.m[2].i0 = connect_pin(11);
    pins_.m[2].i1 = connect_pin(10);
    pins_.m[2].y  = pin(9);

    // Mux D: pins 14(I0), 13(I1) -> 12(Y)
    pins_.m[3].i0 = connect_pin(14);
    pins_.m[3].i1 = connect_pin(13);
    pins_.m[3].y  = pin(12);

    // VCC
    Signal* vcc = socket.pin_signal(16);
    if (vcc) vcc->connect(this);

    // Pin directions
    declare_input(pins_.select);
    declare_input(pins_.strobe);
    for (auto& m : pins_.m) {
        declare_input(m.i0);
        declare_input(m.i1);
        declare_output(m.y);
    }
}

void IC_74S158::on_power_on() {
    eval(pins_);
}

void IC_74S158::on_power_off() {
    for (auto& m : pins_.m)
        m.y.release();
}

} // namespace bench
