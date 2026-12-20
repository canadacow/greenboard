#include "ic/ic_74ls30.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_74LS30::IC_74LS30() : CallbackComponent("74LS30") { set_description("8-In NAND"); }

void IC_74LS30::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    // Inputs: pins 1-6 (A-F), 11 (G), 12 (H)
    pins_.in[0] = connect_pin(1);   // A
    pins_.in[1] = connect_pin(2);   // B
    pins_.in[2] = connect_pin(3);   // C
    pins_.in[3] = connect_pin(4);   // D
    pins_.in[4] = connect_pin(5);   // E
    pins_.in[5] = connect_pin(6);   // F
    pins_.in[6] = connect_pin(11);  // G
    pins_.in[7] = connect_pin(12);  // H

    // Output: pin 8 (Y)
    pins_.y = pin(8);

    // VCC
    Signal* vcc = socket.pin_signal(14);
    if (vcc) vcc->connect(this);

    // Pin directions
    for (auto& p : pins_.in) declare_input(p);
    declare_output(pins_.y);
}

void IC_74LS30::on_power_on() { eval(pins_); }

void IC_74LS30::on_power_off() { pins_.y.release(); }

} // namespace bench
