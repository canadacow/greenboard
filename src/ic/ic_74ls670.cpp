#include "ic/ic_74ls670.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_74LS670::IC_74LS670() : CallbackComponent("74LS670") { set_description("4x4 Reg File"); }

void IC_74LS670::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    // Data inputs: D0=pin15, D1=pin1, D2=pin2, D3=pin3
    pins_.d[0] = connect_pin(15);
    pins_.d[1] = connect_pin(1);
    pins_.d[2] = connect_pin(2);
    pins_.d[3] = connect_pin(3);

    // Data outputs: Q0=pin10, Q1=pin9, Q2=pin7, Q3=pin6
    pins_.q[0] = pin(10);
    pins_.q[1] = pin(9);
    pins_.q[2] = pin(7);
    pins_.q[3] = pin(6);

    // Read address: RA=pin4, RB=pin5
    pins_.ra = connect_pin(4);
    pins_.rb = connect_pin(5);

    // Write address: WA=pin14, WB=pin13
    pins_.wa = connect_pin(14);
    pins_.wb = connect_pin(13);

    // Enables: ~RE=pin11, ~WE=pin12
    pins_.re = connect_pin(11);
    pins_.we = connect_pin(12);

    // VCC
    Signal* vcc = socket.pin_signal(16);
    if (vcc) vcc->connect(this);

    // Pin directions
    if (async_d_)
        for (auto& p : pins_.d) declare_async_input(p);
    else
        for (auto& p : pins_.d) declare_input(p);
    for (auto& p : pins_.q) { declare_input(p); declare_output(p); }
    declare_input(pins_.ra); declare_input(pins_.rb);
    declare_input(pins_.wa); declare_input(pins_.wb);
    declare_input(pins_.re); declare_input(pins_.we);

    // Q outputs are only driven when ~RE=Low.
    // When ~RE=High, outputs are tri-stated (HiZ) -- no DAG dependency.
    declare_bidir_block({pins_.q[0], pins_.q[1], pins_.q[2], pins_.q[3]},
                        BidirDir::HiZ | BidirDir::Output,
                        [this]() { return (dma_output_ || pins_.re.level() == Level::Low) ? BidirDir::Output : BidirDir::HiZ; });
}

void IC_74LS670::on_power_on() {
    driving_ = false;
    dma_output_ = false;
    for (auto& r : regs_) r = 0;
}

void IC_74LS670::on_power_off() {
    if (driving_) {
        for (auto& p : pins_.q) p.release();
        driving_ = false;
    }
}

} // namespace bench
