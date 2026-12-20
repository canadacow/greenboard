#include "ic/ic_74s373.h"
#include <spdlog/spdlog.h>
#include <cassert>
#include <cstring>

namespace bench {

IC_74S373::IC_74S373() : CallbackComponent("74S373") { set_description("Octal Latch"); }

void IC_74S373::install(Socket& socket) {
    static constexpr int d_pins[] = {3, 4, 7, 8, 13, 14, 17, 18};
    static constexpr int q_pins[] = {2, 5, 6, 9, 12, 15, 16, 19};

    pins_.d = PinBlock<8>::from_socket(socket, d_pins);
    pins_.q = PinBlock<8>::from_socket(socket, q_pins);

    // Subscribe to D input signals.
    for (int pin : d_pins) {
        Signal* s = socket.pin_signal(pin);
        if (s) s->connect(this);
    }

    // Control signals.
    Signal* le = socket.pin_signal(11);
    Signal* oe = socket.pin_signal(1);
    Signal* vcc = socket.pin_signal(20);

    if (le) { le->connect(this); pins_.le = le->pin(); }
    if (oe) { oe->connect(this); pins_.oe = oe->pin(); }
    if (vcc) vcc->connect(this);

    // Pin directions for wiring visualization.
    for (int i = 0; i < 8; ++i) {
        Pin p{pins_.d.base + i};
        if (async_d_) declare_async_input(p); else declare_input(p);
    }
    declare_input(pins_.le); declare_input(pins_.oe);
    for (int i = 0; i < 8; ++i) declare_output(Pin{pins_.q.base + i});

    // D inputs are only active when LE=High (transparent mode).
    // When LE=Low (latched), D inputs are disconnected -- no DAG dependency.
    if (!async_d_) {
        const PinBlock<8>& d_ = pins_.d;
        Pin d0{d_.base}, d1{d_.base+1}, d2{d_.base+2}, d3{d_.base+3};
        Pin d4{d_.base+4}, d5{d_.base+5}, d6{d_.base+6}, d7{d_.base+7};
        declare_bidir_block({d0, d1, d2, d3, d4, d5, d6, d7},
                            BidirDir::HiZ | BidirDir::Input,
                            [this]() { return pins_.le.level() == Level::High ? BidirDir::Input : BidirDir::HiZ; });
    }
}

void IC_74S373::on_power_on() {
    std::memset(latch_, static_cast<uint8_t>(Level::HiZ), 8);
    le_prev_ = Level::HiZ;
    oe_active_ = false;
    dma_output_ = false;
}

} // namespace bench
