#include "ic/ic_8237a.h"
#include "ic/ic_74s245.h"
#include "ic/ic_74s373.h"
#include "ic/ic_74ls670.h"
#include "ic/ic_8288.h"
#include <spdlog/spdlog.h>

namespace bench {

IC_8237A::IC_8237A() : CallbackComponent("8237A") { set_description("DMA"); }

void IC_8237A::on_power_on() {
    // Full reset of all internal state (real chip powers up undefined,
    // but the simulation reuses the object across power cycles).
    command_ = 0;
    status_ = 0;
    temp_ = 0;
    flip_flop_ = false;
    disabled_ = false;
    state_ = State::SI;
    active_ch_ = -1;
    prev_upper_addr_ = 0;
    eop_pending_ = false;
    write_pending_ = false;
    read_pending_ = false;
    db_driving_ = false;
    hrq_driven_ = false;
    a_driving_ = false;
    mem2mem_write_ = false;

    for (int i = 0; i < 4; ++i) {
        ch_[i].base_address = 0;
        ch_[i].base_count = 0;
        ch_[i].current_address = 0;
        ch_[i].current_count = 0;
        ch_[i].mode = 0;
        ch_[i].masked = true;
        ch_[i].request = false;
        ch_[i].tc_reached = false;
    }

    // Reset edge trackers
    reset_prev_ = Level::HiZ;
    iow_prev_ = Level::HiZ;
    cs_prev_ = Level::HiZ;
    ior_prev_ = Level::HiZ;
    clk_prev_ = Level::HiZ;
    hlda_prev_ = Level::HiZ;

    // Reset transceiver driving state -- previous test may have left them
    // configured for DMA (e.g. mem-to-mem sets U13 to Driving::B).
    if (xcvr_)   xcvr_->set_driving(IC_74S245::Driving::None);
    if (xcvr_m_) xcvr_m_->set_driving(IC_74S245::Driving::None);
    if (xcvr_x_) xcvr_x_->set_driving(IC_74S245::Driving::None);
    if (xcvr_c_) xcvr_c_->set_driving(IC_74S245::Driving::None);
}

void IC_8237A::set_xcvr(IC_74S245* u8, IC_74S245* u12, IC_74S245* u13, IC_74S245* u14) {
    xcvr_ = u8;
    xcvr_m_ = u12;
    xcvr_x_ = u13;
    xcvr_c_ = u14;
}

void IC_8237A::set_addr_latches(IC_74S373* u18, IC_74LS670* u19) {
    u18_ = u18;
    u19_ = u19;
}

void IC_8237A::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    // Data bus
    pins_.db[0] = pin(30); pins_.db[1] = pin(29); pins_.db[2] = pin(28); pins_.db[3] = pin(27);
    pins_.db[4] = pin(26); pins_.db[5] = pin(23); pins_.db[6] = pin(22); pins_.db[7] = pin(21);

    // Address
    pins_.a[0] = pin(32); pins_.a[1] = pin(33); pins_.a[2] = pin(34); pins_.a[3] = pin(35);
    pins_.a[4] = pin(37); pins_.a[5] = pin(38); pins_.a[6] = pin(39); pins_.a[7] = pin(40);

    // Control
    pins_.ior   = connect_pin(1);
    pins_.iow   = connect_pin(2);
    pins_.cs    = connect_pin(11);
    pins_.clk   = connect_pin(12);
    pins_.reset = connect_pin(13);
    pins_.ready = pin(6);
    pins_.hlda  = connect_pin(7);
    pins_.eop   = pin(36);
    pins_.vcc   = connect_pin(5);

    // DREQ inputs
    for (int i = 0; i < 4; ++i)
        pins_.dreq[i] = connect_pin(19 - i);

    // Outputs
    pins_.hrq   = pin(10);
    pins_.dack[0] = pin(25); pins_.dack[1] = pin(24); pins_.dack[2] = pin(14); pins_.dack[3] = pin(15);
    pins_.memr  = pin(3);
    pins_.memw  = pin(4);
    pins_.adstb = pin(8);
    pins_.aen   = pin(9);

    // Pin directions for wiring visualization / DAG construction.
    // ~IOR/~IOW: Input during CPU mode, Output during DMA (IO transfers).
    declare_bidir_block({pins_.ior, pins_.iow},
        BidirDir::Input | BidirDir::Output,
        [this]() { return is_dma_active() ? BidirDir::Output : BidirDir::Input; });
    // ~CS: Input during CPU mode (for register programming), HiZ during DMA
    // to break DAG cycle (U35 -> DACK/addr -> decode chain -> U66 -> ~DMA_CS -> U35).
    declare_bidir_block({pins_.cs},
        BidirDir::Input | BidirDir::HiZ,
        [this]() { return (state_ != State::SI) ? BidirDir::HiZ : BidirDir::Input; });
    declare_async_input(pins_.clk);   // DCLK: clock input, no combinational dependency
    declare_async_input(pins_.ready); // READY: sampled during S3, no combinational path
    declare_input(pins_.reset);
    declare_async_input(pins_.hlda);  // HLDA: clocked by U67, no same-cycle feedback from HRQ
    for (int i = 0; i < 4; ++i) declare_async_input(pins_.dreq[i]);  // async DMA requests
    declare_output(pins_.hrq); declare_output(pins_.eop);
    for (int i = 0; i < 4; ++i) declare_output(pins_.dack[i]);
    declare_output(pins_.adstb); declare_output(pins_.aen);

    // DMA-only outputs: HiZ in CPU mode, Output during DMA.
    // Removes false DAG edges in CPU-mode perms (HRQ->...->HOLDA->8237A cycle).
    // ~EOP excluded: its pulse must persist across the SI transition
    // (eop_pending_ deasserts it next cycle).
    // DACKs included: bidir HiZ removes DAG edges in CPU mode, but
    // on_cycle re-drives them High so downstream enables (U48 G1)
    // see a stable High rather than floating HiZ.
    // HRQ: Output only during BusRequested (asserting HRQ), HiZ during
    // active DMA (S1-S4) since HRQ stays stable -- avoids DAG cycle
    // (U35 HRQ -> U99 -> U52 -> CEN -> U5 -> ... -> U6-8288 -> U35).
    declare_bidir_block({pins_.hrq, pins_.eop},
        BidirDir::HiZ | BidirDir::Output,
        [this]() { return state_ == State::BusRequested ? BidirDir::Output : BidirDir::HiZ; });
    // DACKs, ADSTB, AEN: Output during active DMA transfers.
    // DACKs are always driven (High=inactive, Low=active). ADSTB and AEN
    // are only driven during DMA transfers.
    for (int i = 0; i < 4; ++i)
        declare_output(pins_.dack[i]);
    declare_bidir_block({pins_.adstb, pins_.aen},
        BidirDir::HiZ | BidirDir::Output,
        [this]() { return is_dma_active() ? BidirDir::Output : BidirDir::HiZ; });

    // Address pins: input during CPU I/O (register select), output only during
    // DMA transfer.  No declare_input -- the bidir block handles Input direction.
    // A separate declare_input would create persistent DAG edges that cause
    // cycles when the bidir switches to Output during DMA.
    declare_bidir_block({pins_.a[0], pins_.a[1], pins_.a[2], pins_.a[3],
                         pins_.a[4], pins_.a[5], pins_.a[6], pins_.a[7]},
        BidirDir::Input | BidirDir::Output,
        [this]() {
            // BusRequested falls through to S1 (drives addr) in the same cycle.
            return (is_dma_active() || state_ == State::BusRequested)
                ? BidirDir::Output : BidirDir::Input;
        });

    // Data bus: output during CPU reads of DMA registers (~CS+~IOR active),
    // or S1 (upper addr on DB).  During DMA S2-S4 the 8237A reads device data
    // from DB but this is not combinational (data set up in prior phase), so
    // use HiZ to avoid DAG cycle (U35 -> ~DACK -> device -> XD -> U35).
    declare_bidir_block({pins_.db[0], pins_.db[1], pins_.db[2], pins_.db[3],
                         pins_.db[4], pins_.db[5], pins_.db[6], pins_.db[7]},
        BidirDir::Input | BidirDir::Output | BidirDir::HiZ,
        [this]() {
            // BusRequested falls through to S1 (drives upper addr on DB).
            if (state_ == State::S1 || state_ == State::BusRequested) return BidirDir::Output;
            if (is_dma_active()) return BidirDir::HiZ;  // async read during DMA
            return (pins_.cs.level() == Level::Low && pins_.ior.level() == Level::Low)
                ? BidirDir::Output : BidirDir::Input;
        });

    // ~MEMR/~MEMW: output during DMA transfers, HiZ otherwise.
    // No declare_input -- 8237A never reads these, only drives during DMA.
    declare_bidir_block({pins_.memr, pins_.memw},
        BidirDir::HiZ | BidirDir::Output,
        [this]() { return is_dma_active() ? BidirDir::Output : BidirDir::HiZ; });
}

// on_cycle / eval and everything the per-cycle path reaches (on_reset,
// on_bus_write, on_bus_read, evaluate_dreq, on_clk_falling, end_dma_service,
// drive_data, release_data, release_address, read_data) are defined inline
// in the header.

} // namespace bench
