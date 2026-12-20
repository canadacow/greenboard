#include "ic/ic_8259a.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_8259A::IC_8259A() : CallbackComponent("8259A") { set_description("PIC"); }

void IC_8259A::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    // Data bus: D0=pin11, D1=pin10, ..., D7=pin4
    for (int i = 0; i < 8; ++i)
        pins_.d[i] = pin(11 - i);

    // Control inputs
    pins_.cs   = connect_pin(1);
    pins_.wr   = connect_pin(2);
    pins_.rd   = connect_pin(3);
    pins_.inta = connect_pin(26);
    pins_.a0   = pin(27);

    // Interrupt request inputs
    for (int i = 0; i < 8; ++i)
        pins_.ir[i] = connect_pin(18 + i);

    // Interrupt output
    pins_.intr = pin(17);

    // VCC
    Signal* vcc = socket.pin_signal(28);
    if (vcc) vcc->connect(this);

    // Pin directions for wiring visualization.
    declare_input(pins_.cs); declare_input(pins_.wr); declare_input(pins_.rd);
    declare_input(pins_.inta); declare_input(pins_.a0);
    for (int i = 0; i < 8; ++i) declare_input(pins_.ir[i]);
    declare_output(pins_.intr);

    // Data bus is bidirectional: Output during bus reads (~RD+~CS) and INTA,
    // Input during bus writes (~WR+~CS), HiZ otherwise.
    declare_bidir_block(
        {pins_.d[0], pins_.d[1], pins_.d[2], pins_.d[3],
         pins_.d[4], pins_.d[5], pins_.d[6], pins_.d[7]},
        BidirDir::HiZ | BidirDir::Input | BidirDir::Output,
        [this]() -> BidirDir {
            if (pins_.rd.level() == Level::Low && pins_.cs.level() == Level::Low)
                return BidirDir::Output;
            if (pins_.inta.level() == Level::Low)
                return BidirDir::Output;
            if (pins_.wr.level() == Level::Low && pins_.cs.level() == Level::Low)
                return BidirDir::Input;
            return BidirDir::HiZ;
        });
}

void IC_8259A::on_power_on() {
    irr_ = 0;
    isr_ = 0;
    imr_ = 0;
    vector_base_ = 0;
    icw1_ = 0;
    icw4_needed_ = false;
    single_mode_ = true;
    edge_triggered_ = true;
    auto_eoi_ = false;
    mode_8086_ = true;
    ir_prev_ = 0;
    read_isr_ = false;
    inta_count_ = 0;
    inta_level_ = -1;
    init_state_ = InitState::Ready;
    initialized_ = false;
    wr_prev_ = Level::HiZ;
    cs_prev_ = Level::HiZ;
    rd_prev_ = Level::HiZ;
    inta_prev_ = Level::HiZ;
}

// on_cycle logic and every helper it reaches live in the header
// (IC_8259A::eval) so compiled DAG code can inline them.

} // namespace bench
