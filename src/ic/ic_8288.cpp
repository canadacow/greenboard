#include "ic/ic_8288.h"
#include "ic/ic_74s245.h"
#include "ic/ic_74s373.h"
#include "ic/ic_74ls670.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_8288::IC_8288() : CallbackComponent("8288") { set_description("Bus Controller"); }

void IC_8288::on_power_on() {
    cycle_ = BusCycle::Passive;
    prev_active_ = false;
    commanding_ = false;
    inhibited_ = false;
    bus_hold_ = 0;
    release_command(pins_);
    // Reclaim all transceivers -- DMA may have left them configured.
    // U8/U12/U13 start disabled (no bus cycle yet).
    // U14 always copies CPU -> X-bus in CPU mode (A->B).
    disable_xcvr();
    xcvr_c_->set_driving(IC_74S245::Driving::B);
}

void IC_8288::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    // Output pins (we drive these).
    pins_.ale  = pin(5);    // ALE
    pins_.den  = pin(4);    // ~DEN (active low)
    pins_.dtr  = pin(16);   // DT/~R
    pins_.memr = pin(7);    // ~MEMR (active low)
    pins_.memw = pin(8);    // ~MEMW (active low)
    pins_.ior  = pin(13);   // ~IOR (active low)
    pins_.iow  = pin(12);   // ~IOW (active low)
    pins_.inta = pin(14);   // ~INTA (active low)

    // Input pins (we subscribe to these).
    pins_.clk  = connect_pin(2);    // CLK
    pins_.s0   = connect_pin(19);   // ~S0
    pins_.s1   = connect_pin(3);    // ~S1
    pins_.s2   = connect_pin(18);   // ~S2
    pins_.cen  = connect_pin(6);    // CEN (command enable)
    pins_.aen  = connect_pin(15);   // ~AEN (active low)

    Signal* vcc = socket.pin_signal(20);
    if (vcc) vcc->connect(this);

    // Command strobe lookup by bus cycle (Passive/Halt -> dummy pin).
    pins_.cmd[(int)BusCycle::Passive] = Pin{};
    pins_.cmd[(int)BusCycle::INTA]    = pins_.inta;
    pins_.cmd[(int)BusCycle::IOR]     = pins_.ior;
    pins_.cmd[(int)BusCycle::IOW]     = pins_.iow;
    pins_.cmd[(int)BusCycle::Halt]    = Pin{};
    pins_.cmd[(int)BusCycle::Fetch]   = pins_.memr;
    pins_.cmd[(int)BusCycle::MemR]    = pins_.memr;
    pins_.cmd[(int)BusCycle::MemW]    = pins_.memw;

    // Pin directions for wiring visualization.
    declare_input(pins_.clk);
    declare_input(pins_.s0); declare_input(pins_.s1);
    declare_input(pins_.s2);
    // CEN/AEN come from U98 (clocked FF). Sync input so 8288 evaluates
    // after U98 and sees the current cycle's AEN_BRD/~AEN state.
    // No DAG cycle: U98's inputs (HOLDA, AEN_BRD, etc.) don't come from 8288.
    declare_async_input(pins_.cen); declare_input(pins_.aen);
    declare_output(pins_.ale); declare_output(pins_.den); declare_output(pins_.dtr);
    declare_output(pins_.memr); declare_output(pins_.memw);
    declare_output(pins_.ior); declare_output(pins_.iow); declare_output(pins_.inta);
}

// on_cycle / eval and everything the per-cycle path reaches (decode_status,
// release_command, on_clk_rising, nudge_xcvr, disable_xcvr) are defined
// inline in the header.

void IC_8288::set_xcvr(IC_74S245* u8, IC_74S245* u13, IC_74S245* u12, IC_74S245* u14) {
    xcvr_ = u8;
    xcvr_x_ = u13;
    xcvr_m_ = u12;
    xcvr_c_ = u14;
}

void IC_8288::set_addr_latches(IC_74S373* u18, IC_74LS670* u19) {
    u18_ = u18;
    u19_ = u19;
}

} // namespace bench
