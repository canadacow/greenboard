#include "ic/ic_rom_8k.h"
#include <spdlog/spdlog.h>
#include <fstream>

namespace bench {

IC_ROM_8K::IC_ROM_8K(const std::string& label, const std::string& file_path)
    : CallbackComponent(label)
{
    set_description("8K ROM");
    if (!file_path.empty()) {
        std::ifstream f(file_path, std::ios::binary);
        if (!f) {
            spdlog::error("[{}] failed to open ROM file: {}", name(), file_path);
            return;
        }
        f.read(reinterpret_cast<char*>(rom_.data()), rom_.size());
        spdlog::info("[{}] loaded {} bytes from {}", name(), f.gcount(), file_path);
    }
}

void IC_ROM_8K::install(Socket& socket) {
    auto pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        return s ? s->pin() : Pin{};
    };
    auto connect_pin = [&](int p) -> Pin {
        Signal* s = socket.pin_signal(p);
        if (s) s->connect(this);
        return s ? s->pin() : Pin{};
    };

    pins_.a[0]  = pin(8);  pins_.a[1]  = pin(7);  pins_.a[2]  = pin(6);
    pins_.a[3]  = pin(5);  pins_.a[4]  = pin(4);  pins_.a[5]  = pin(3);
    pins_.a[6]  = pin(2);  pins_.a[7]  = pin(1);  pins_.a[8]  = pin(23);
    pins_.a[9]  = pin(22); pins_.a[10] = pin(19); pins_.a[11] = pin(18);
    pins_.a[12] = pin(21);

    pins_.d[0] = pin(9);  pins_.d[1] = pin(10); pins_.d[2] = pin(11);
    pins_.d[3] = pin(13); pins_.d[4] = pin(14); pins_.d[5] = pin(15);
    pins_.d[6] = pin(16); pins_.d[7] = pin(17);

    pins_.cs = connect_pin(20);
    pin_vcc_ = connect_pin(24);

    // Pin directions for wiring visualization.
    for (int i = 0; i < 13; ++i) declare_input(pins_.a[i]);
    // ~CS feeds bidir lambda (sampled at permutation time), async.
    declare_async_input(pins_.cs);
    for (int i = 0; i < 8; ++i) { declare_input(pins_.d[i]); declare_output(pins_.d[i]); }

    // Data outputs are tri-stated when ~CS is High -- no DAG dependency.
    declare_bidir_block({pins_.d[0], pins_.d[1], pins_.d[2], pins_.d[3],
                         pins_.d[4], pins_.d[5], pins_.d[6], pins_.d[7]},
                        BidirDir::HiZ | BidirDir::Output,
                        [this]() { return pins_.cs.level() == Level::Low ? BidirDir::Output : BidirDir::HiZ; });
}

void IC_ROM_8K::on_power_on() {
    driving_ = false;
    update_outputs(pins_);
}

void IC_ROM_8K::on_power_off() {
    if (driving_) {
        for (int i = 0; i < 8; ++i) {
            pins_.d[i].release();
        }
        driving_ = false;
    }
}

// on_cycle logic (eval), read_address and update_outputs live in the header
// so compiled DAG code can inline them.

} // namespace bench
