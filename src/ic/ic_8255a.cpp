#include "ic/ic_8255a.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_8255A::IC_8255A() : CallbackComponent("8255A") { set_description("PPI"); }

void IC_8255A::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    // Data bus: D0=pin34, D1=pin33, ..., D7=pin27
    for (int i = 0; i < 8; ++i)
        pins_.d[i] = pin(34 - i);

    // Port A: PA0=pin4, PA1=pin3, PA2=pin2, PA3=pin1, PA4=pin40, PA5=pin39, PA6=pin38, PA7=pin37
    pins_.pa[0] = pin(4);
    pins_.pa[1] = pin(3);
    pins_.pa[2] = pin(2);
    pins_.pa[3] = pin(1);
    pins_.pa[4] = pin(40);
    pins_.pa[5] = pin(39);
    pins_.pa[6] = pin(38);
    pins_.pa[7] = pin(37);

    // Port B: PB0=pin18 .. PB7=pin25
    for (int i = 0; i < 8; ++i)
        pins_.pb[i] = pin(18 + i);

    // Port C: PC0=pin14, PC1=pin15, PC2=pin16, PC3=pin17
    //         PC4=pin13, PC5=pin12, PC6=pin11, PC7=pin10
    pins_.pc[0] = pin(14);
    pins_.pc[1] = pin(15);
    pins_.pc[2] = pin(16);
    pins_.pc[3] = pin(17);
    pins_.pc[4] = pin(13);
    pins_.pc[5] = pin(12);
    pins_.pc[6] = pin(11);
    pins_.pc[7] = pin(10);

    // Control pins
    pins_.cs    = connect_pin(6);
    pins_.rd    = connect_pin(5);
    pins_.wr    = connect_pin(36);
    pins_.a0    = pin(9);
    pins_.a1    = pin(8);
    pins_.reset = connect_pin(35);
    pin_vcc_    = connect_pin(26);

    // Pin directions for wiring visualization.
    for (int i = 0; i < 8; ++i) { declare_input(pins_.d[i]); declare_output(pins_.d[i]); }
    for (int i = 0; i < 8; ++i) { declare_input(pins_.pa[i]); declare_output(pins_.pa[i]); }
    for (int i = 0; i < 8; ++i) { declare_input(pins_.pb[i]); declare_output(pins_.pb[i]); }
    for (int i = 0; i < 8; ++i) { declare_input(pins_.pc[i]); declare_output(pins_.pc[i]); }
    declare_input(pins_.cs); declare_input(pins_.rd); declare_input(pins_.wr);
    declare_input(pins_.a0); declare_input(pins_.a1); declare_input(pins_.reset);
}

// on_cycle logic and every helper it reaches (reset, bus read/write, port
// read/write, data bus drive/release) live in the header (IC_8255A::eval)
// so compiled DAG code can inline them.

} // namespace bench
