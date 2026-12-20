#include "ic/ic_td1.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_TD1::IC_TD1() : CallbackComponent("TD1") { set_description("Delay Line"); }

void IC_TD1::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    pins_.in     = connect_pin(1);   // RAS
    pins_.out[0] = pin(8);           // N-000258
    pins_.out[1] = pin(10);          // ADDR_SEL
    pins_.out[2] = pin(12);          // N-000253

    // VCC
    Signal* vcc = socket.pin_signal(14);
    if (vcc) vcc->connect(this);

    declare_async_input(pins_.in);   // TD1 is a delay line: reads previous cycle's RAS
    for (auto& p : pins_.out) declare_output(p);
}

void IC_TD1::connect_clk(Signal& clk) {
    clk.connect(this);
    declare_input(clk.pin());
}

void IC_TD1::on_power_on() {
    pending_ = Level::HiZ;
    for (auto& p : pins_.out) p.drive(Level::HiZ);
}

void IC_TD1::on_power_off() {
    pending_ = Level::HiZ;
    for (auto& p : pins_.out) p.release();
}

} // namespace bench
