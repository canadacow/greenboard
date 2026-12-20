#include "ic/ic_8253.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_8253::IC_8253() : CallbackComponent("8253") { set_description("PIT"); }

void IC_8253::on_power_on() {
    for (int i = 0; i < 3; ++i)
        channels_[i] = Channel{};
    data_bus_driven_ = false;
    write_pending_ = false;
    read_pending_ = false;
    pit_timer_ = 0;

    // Drive output pins to match reset state.
    for (int i = 0; i < 3; ++i)
        update_out(pins_, i);
}

void IC_8253::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    // Data bus D0-D7 (active during ~CS + ~RD or ~WR).
    // Pin 8=D0, Pin 7=D1, ... Pin 1=D7.
    for (int i = 0; i < 8; ++i)
        pins_.data[i] = pin(8 - i);

    // Counter clock inputs.
    pins_.clk[0] = connect_pin(9);    // CLK0
    pins_.clk[1] = connect_pin(15);   // CLK1
    pins_.clk[2] = connect_pin(18);   // CLK2

    // Counter outputs.
    pins_.out[0] = pin(10);   // OUT0 -> IRQ0
    pins_.out[1] = pin(13);   // OUT1 -> DMA refresh
    pins_.out[2] = pin(17);   // OUT2 -> speaker

    // Counter gate inputs.
    pins_.gate[0] = connect_pin(11);  // GATE0 (tied to +5V)
    pins_.gate[1] = connect_pin(14);  // GATE1 (tied to +5V)
    pins_.gate[2] = connect_pin(16);  // GATE2 (PPI PB0)

    // Address and control.
    pins_.a0 = pin(19);      // A0
    pins_.a1 = pin(20);      // A1
    pins_.cs = pin(21);      // ~CS
    pins_.rd = connect_pin(22);      // ~RD
    pins_.wr = connect_pin(23);      // ~WR
    pin_vcc_ = connect_pin(24);      // VCC

    // Pin directions for DAG.
    for (int i = 0; i < 3; ++i) { declare_input(pins_.clk[i]); declare_input(pins_.gate[i]); }
    for (int i = 0; i < 3; ++i) declare_output(pins_.out[i]);
    declare_input(pins_.a0); declare_input(pins_.a1); declare_input(pins_.cs);
    declare_input(pins_.rd); declare_input(pins_.wr);

    // Data bus is bidirectional: input during CPU writes, output during CPU reads.
    // The direction lambda is sampled BEFORE evaluate() runs -- it reflects
    // the bus state established by the PREVIOUS cycle (8288 asserts ~IOR/~IOW
    // one cycle before the data is sampled).
    declare_bidir_block(
        {pins_.data[0], pins_.data[1], pins_.data[2], pins_.data[3],
         pins_.data[4], pins_.data[5], pins_.data[6], pins_.data[7]},
        BidirDir::HiZ | BidirDir::Input | BidirDir::Output,
        [this]() -> BidirDir {
            if (pins_.cs.level() != Level::Low) return BidirDir::HiZ;
            if (pins_.rd.level() == Level::Low) return BidirDir::Output;
            if (pins_.wr.level() == Level::Low) return BidirDir::Input;
            return BidirDir::HiZ;
        });
}

// on_cycle logic and every helper it reaches (bus read/write, control word,
// counter load/read, tick, decrement, update_out, data bus drive/release)
// live in the header (IC_8253::eval) so compiled DAG code can inline them.

} // namespace bench
