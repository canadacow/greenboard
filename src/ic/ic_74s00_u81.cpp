#include "ic/ic_74s00_u81.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_74S00_U81::IC_74S00_U81() : CallbackComponent("74S00") { set_description("Quad 2-In NAND"); }

void IC_74S00_U81::install(Socket& socket) {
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
    pins_.gates[0].a = connect_pin(1);
    pins_.gates[0].b = connect_pin(2);   // RAS (input)
    pins_.gates[0].y = pin(3);

    // Gate 2: pins 4,5 -> 6
    pins_.gates[1].a = connect_pin(4);
    pins_.gates[1].b = connect_pin(5);
    pins_.gates[1].y = pin(6);           // RAS (output)

    // Gate 3: pins 9,10 -> 8   (~CAS output)
    // Physical pin inputs ignored -- gate 3 uses virtual TD1 (delayed RAS).
    pins_.gates[2].a = connect_pin(9);
    pins_.gates[2].b = connect_pin(10);
    pins_.gates[2].y = pin(8);

    // Gate 4: pins 12,13 -> 11
    pins_.gates[3].a = connect_pin(12);
    pins_.gates[3].b = connect_pin(13);
    pins_.gates[3].y = pin(11);

    // VCC
    Signal* vcc = socket.pin_signal(14);
    if (vcc) vcc->connect(this);

    // Pin directions
    for (auto& g : pins_.gates) {
        declare_input(g.a);
        declare_input(g.b);
        declare_output(g.y);
    }
}

void IC_74S00_U81::connect_addr_sel(Signal& addr_sel) {
    pins_.addr_sel = addr_sel.pin();
    declare_output(pins_.addr_sel);
}

void IC_74S00_U81::on_power_on() {
    td1_pending_ = Level::HiZ;
    if (pins_.addr_sel.idx != 0) pins_.addr_sel.drive(Level::HiZ);
    for (auto& g : pins_.gates) {
        bool both = g.a.level() == Level::High && g.b.level() == Level::High;
        g.y.drive(both ? Level::Low : Level::High);
    }
}

void IC_74S00_U81::on_power_off() {
    td1_pending_ = Level::HiZ;
    if (pins_.addr_sel.idx != 0) pins_.addr_sel.release();
    for (auto& g : pins_.gates)
        g.y.release();
}

} // namespace bench
