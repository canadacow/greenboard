#include "ic/ic_dram_256k.h"
#include <spdlog/spdlog.h>
#include <intrin.h>
#include <cstdlib>

namespace bench {

IC_DRAM_256K::IC_DRAM_256K() : CallbackComponent("DRAM_256K") { set_description("DRAM"); }

void IC_DRAM_256K::install(std::vector<Socket>& bank0, std::vector<Socket>& bank1,
                           std::vector<Socket>& bank2, std::vector<Socket>& bank3) {
    std::vector<Socket>* bank_sockets[4] = {&bank0, &bank1, &bank2, &bank3};

    auto pin = [](Socket& s, int p) -> Pin {
        Signal* sig = s.pin_signal(p);
        return sig ? sig->pin() : Pin{};
    };
    auto connect_pin = [this](Socket& s, int p) -> Pin {
        Signal* sig = s.pin_signal(p);
        if (sig) sig->connect(this);
        return sig ? sig->pin() : Pin{};
    };

    // Shared signals -- grab from first chip of bank 0
    Socket& chip0 = bank0[0];

    // 4164 address pins -> MA bus (scrambled pin numbering, contiguous pool).
    // Build PinBlock from MA0-MA7 pool order: find base from any address pin.
    // Pins 5,7,6,12,11,10,13,9 = MA0..MA7, but pool is ma_block_+0..+7.
    Signal* ma0 = chip0.pin_signal(5);  // MA0
    if (!ma0) {
        spdlog::critical("[DRAM] MA0 (pin 5) not wired");
        std::exit(1);
    }
    pins_.a.base = ma0->pin().idx;

    pins_.we = connect_pin(chip0, 3);   // ~WE (set at T1, read at ~CAS time)
    pin_vcc_ = connect_pin(chip0, 8);   // VCC

    for (int b = 0; b < 4; ++b) {
        auto& sockets = *bank_sockets[b];
        auto& bank = pins_.bank[b];

        // ~RAS from pin 4, ~CAS from pin 15 (same net for all chips in bank)
        bank.ras = connect_pin(sockets[0], 4);
        bank.cas = connect_pin(sockets[0], 15);

        // Data pins: socket[0]=parity chip, socket[1..8]=MD0..MD7
        for (int i = 0; i < 8; ++i) {
            bank.din[i]  = pin(sockets[i + 1], 2);    // MD[i] DIN
            bank.dout[i] = pin(sockets[i + 1], 14);   // MD[i] DOUT
        }
        bank.din[8]  = pin(sockets[0], 2);             // Parity DIN
        bank.dout[8] = pin(sockets[0], 14);            // Parity DOUT
    }

    // Pin directions for wiring visualization.
    for (int i = 0; i < 8; ++i) declare_input(Pin{pins_.a.base + i});   // MA0-MA7
    declare_async_input(pins_.we);                             // ~WE (driven at T1, sampled at ~CAS)
    for (int b = 0; b < 4; ++b) {
        declare_input(pins_.bank[b].ras);                     // ~RAS
        declare_input(pins_.bank[b].cas);                     // ~CAS
        for (int i = 0; i < 9; ++i) { declare_input(pins_.bank[b].din[i]); declare_output(pins_.bank[b].din[i]); }
    }

    // MD is bidirectional: Output during read (~WE High), Input during write (~WE Low).
    // Collect all DOUT pins across all banks for the bidir block.
    std::vector<Pin> md_pins;
    for (int b = 0; b < 4; ++b)
        for (int i = 0; i < 9; ++i)
            if (pins_.bank[b].din[i].idx != 0)
                md_pins.push_back(pins_.bank[b].din[i]);
    declare_bidir_block(
        std::initializer_list<Pin>(md_pins.data(), md_pins.data() + md_pins.size()),
        BidirDir::Input | BidirDir::Output,
        [this]() {
            return pins_.we.level() == Level::Low ? BidirDir::Input : BidirDir::Output;
        });
}

void IC_DRAM_256K::on_power_on() {
    // DRAM contents are undefined at power-on (leave as zero-initialized)
    spdlog::debug("[DRAM] power on");
}

void IC_DRAM_256K::on_power_off() {
    // Release any driven data pins
    for (int b = 0; b < 4; ++b) {
        auto& bank = banks_[b];
        if (bank.driving) {
            for (int i = 0; i < 9; ++i)
                pins_.bank[b].dout[i].release();
            bank.driving = false;
        }
        bank.row_latched = false;
        bank.ras_prev = Level::HiZ;
        bank.cas_prev = Level::HiZ;
    }
    active_bank_ = -1;
    spdlog::debug("[DRAM] power off");
}

// on_cycle logic (eval) and read_address live in the header so compiled DAG
// code can inline them.

} // namespace bench
