#pragma once
#include "core/callback_component.h"
#include "board/socket.h"
#include <array>
#include <string>

namespace bench {

// 8K x 8 Mask ROM (2364 / 2764-compatible).
//
// 24-pin DIP. U28-U33 on the 5150 motherboard.
//
// Pin functions (from BRD, 2364 pinout):
//   Pin  1: A7          Pin 24: VCC (+5V)
//   Pin  2: A6          Pin 23: A8
//   Pin  3: A5          Pin 22: A9
//   Pin  4: A4          Pin 21: A12
//   Pin  5: A3          Pin 20: ~CS (chip select, active low)
//   Pin  6: A2          Pin 19: A10
//   Pin  7: A1          Pin 18: A11
//   Pin  8: A0          Pin 17: D7
//   Pin  9: D0          Pin 16: D6
//   Pin 10: D1          Pin 15: D5
//   Pin 11: D2          Pin 14: D4
//   Pin 12: GND         Pin 13: D3
//
// Behavior: When ~CS is Low, drives rom[address] onto D0-D7.
//           When ~CS is High, D0-D7 are tri-stated.
//
// Threading: InlineComponent -- combinational, no thread.
class IC_ROM_8K : public CallbackComponent {
public:
    explicit IC_ROM_8K(const std::string& label = "ROM",
                       const std::string& file_path = "");

    void install(Socket& socket);

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    struct Pins {
        Pin a[13];   // A0(pin8)..A12(pin21)
        Pin d[8];    // D0(pin9)..D7(pin17)
        Pin cs;      // Pin 20: ~CS
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        update_outputs(p);
    }

    // Direction of the D0-D7 block (see install()). Inlined by compiled
    // DAG code; the direction lambda calls it with pins_.
    __forceinline BidirDir dir_data(const Pins& p) const {
        return p.cs.level() == Level::Low ? BidirDir::Output : BidirDir::HiZ;
    }

private:
    __forceinline void update_outputs(const Pins& p) {
        bool selected = p.cs.level() == Level::Low;

        if (selected) {
            // Drive data every cycle while ~CS is Low.
            uint16_t addr = read_address(p);
            uint8_t data = rom_[addr & 0x1FFF];
            for (int i = 0; i < 8; ++i) {
                p.d[i].drive((data >> i) & 1 ? Level::High : Level::Low);
            }
            driving_ = true;
        } else if (driving_) {
            for (int i = 0; i < 8; ++i) {
                Pin d = p.d[i];   // release() is non-const
                d.release();
            }
            driving_ = false;
        }
    }

    __forceinline uint16_t read_address(const Pins& p) const {
        uint16_t addr = 0;
        for (int i = 0; i < 13; ++i) {
            if (p.a[i].level() == Level::High)
                addr |= (1 << i);
        }
        return addr;
    }

    std::array<uint8_t, 8192> rom_{};

    Pins pins_{};

    Pin pin_vcc_;    // Pin 24: VCC
    bool    driving_   = false;    // true when outputs are being driven

    BENCH_CG_PINS(false)
};

} // namespace bench
