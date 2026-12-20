#include "ic/ic_rom_40k.h"
#include <spdlog/spdlog.h>
#include <fstream>

namespace bench {

IC_ROM_40K::IC_ROM_40K() : CallbackComponent("ROM_40K") { set_description("ROM"); }

void IC_ROM_40K::load(int bank, const std::string& file_path) {
    if (bank < 0 || bank >= 5) {
        spdlog::error("[ROM] invalid bank {}", bank);
        return;
    }
    if (file_path.empty()) return;
    std::ifstream f(file_path, std::ios::binary);
    if (!f) {
        spdlog::error("[ROM] failed to open ROM file for bank {}: {}", bank, file_path);
        return;
    }
    f.read(reinterpret_cast<char*>(rom_.data() + bank * 8192), 8192);
    spdlog::info("[ROM] bank {} loaded {} bytes from {}", bank, f.gcount(), file_path);
}

void IC_ROM_40K::install(Socket& u29, Socket& u30, Socket& u31, Socket& u32, Socket& u33) {
    Socket* sockets[5] = {&u29, &u30, &u31, &u32, &u33};

    auto pin = [](Socket& s, int p) -> Pin {
        Signal* sig = s.pin_signal(p);
        return sig ? sig->pin() : Pin{};
    };
    auto connect_pin = [this](Socket& s, int p) -> Pin {
        Signal* sig = s.pin_signal(p);
        if (sig) sig->connect(this);
        return sig ? sig->pin() : Pin{};
    };

    // Shared address/data from first socket (all on same nets)
    Socket& s0 = *sockets[0];
    pins_.a[0]  = pin(s0, 8);  pins_.a[1]  = pin(s0, 7);  pins_.a[2]  = pin(s0, 6);
    pins_.a[3]  = pin(s0, 5);  pins_.a[4]  = pin(s0, 4);  pins_.a[5]  = pin(s0, 3);
    pins_.a[6]  = pin(s0, 2);  pins_.a[7]  = pin(s0, 1);  pins_.a[8]  = pin(s0, 23);
    pins_.a[9]  = pin(s0, 22); pins_.a[10] = pin(s0, 19); pins_.a[11] = pin(s0, 18);
    pins_.a[12] = pin(s0, 21);

    pins_.d[0] = pin(s0, 9);  pins_.d[1] = pin(s0, 10); pins_.d[2] = pin(s0, 11);
    pins_.d[3] = pin(s0, 13); pins_.d[4] = pin(s0, 14); pins_.d[5] = pin(s0, 15);
    pins_.d[6] = pin(s0, 16); pins_.d[7] = pin(s0, 17);

    pin_vcc_ = connect_pin(s0, 24);

    // Per-bank ~CS
    for (int b = 0; b < 5; ++b)
        pins_.bank[b].cs = connect_pin(*sockets[b], 20);

    // Pin directions
    for (int i = 0; i < 13; ++i) declare_input(pins_.a[i]);
    for (int b = 0; b < 5; ++b) declare_async_input(pins_.bank[b].cs);
    for (int i = 0; i < 8; ++i) { declare_input(pins_.d[i]); declare_output(pins_.d[i]); }

    // Data outputs tri-stated when no ~CS is Low
    declare_bidir_block({pins_.d[0], pins_.d[1], pins_.d[2], pins_.d[3],
                         pins_.d[4], pins_.d[5], pins_.d[6], pins_.d[7]},
                        BidirDir::HiZ | BidirDir::Output,
                        [this]() {
                            for (int b = 0; b < 5; ++b)
                                if (pins_.bank[b].cs.level() == Level::Low)
                                    return BidirDir::Output;
                            return BidirDir::HiZ;
                        });
}

void IC_ROM_40K::on_power_on() {
    active_bank_ = -1;
    spdlog::debug("[ROM] power on");
}

void IC_ROM_40K::on_power_off() {
    if (active_bank_ >= 0) {
        for (int i = 0; i < 8; ++i)
            pins_.d[i].release();
        active_bank_ = -1;
    }
    spdlog::debug("[ROM] power off");
}

// on_cycle logic (eval) and read_address live in the header so compiled DAG
// code can inline them.

} // namespace bench
