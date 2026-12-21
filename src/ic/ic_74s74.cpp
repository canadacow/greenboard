#include "ic/ic_74s74.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_74S74::IC_74S74(bool async_clk, unsigned edge_mask) : CallbackComponent("74S74"), async_clk_(async_clk) {
    set_description("Dual D Flip-Flop");
    for (int i = 0; i < 2; ++i)
        ff_[i].edge = (edge_mask >> i) & 1;
}

void IC_74S74::install(Socket& socket) {
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };

    // FF1
    pins_.ff[0].clr = connect_pin(1);
    pins_.ff[0].d   = connect_pin(2);
    pins_.ff[0].clk = connect_pin(3);
    pins_.ff[0].pre = connect_pin(4);
    pins_.ff[0].q   = pin(5);
    pins_.ff[0].nq  = pin(6);

    // FF2
    pins_.ff[1].clr = connect_pin(13);
    pins_.ff[1].d   = connect_pin(12);
    pins_.ff[1].clk = connect_pin(11);
    pins_.ff[1].pre = connect_pin(10);
    pins_.ff[1].q   = pin(9);
    pins_.ff[1].nq  = pin(8);

    // VCC
    Signal* vcc = socket.pin_signal(14);
    if (vcc) vcc->connect(this);

    // D pins are async: sampled on CLK edge only, not combinational.
    // CLK is sync by default but can be made async to break registered
    // feedback cycles (e.g. U82 where CLK comes from downstream of Q).
    for (auto& f : pins_.ff) {
        declare_input(f.clr);
        declare_async_input(f.d);
        if (async_clk_)
            declare_async_input(f.clk);
        else
            declare_input(f.clk);
        declare_input(f.pre);
        declare_output(f.q);
        declare_output(f.nq);
    }
}

void IC_74S74::on_power_on() {
    eval(pins_);
}

void IC_74S74::on_power_off() {
    for (auto& f : pins_.ff) {
        f.q.release();
        f.nq.release();
    }
}

} // namespace bench
