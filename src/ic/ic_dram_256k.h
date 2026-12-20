#pragma once
#include "core/callback_component.h"
#include "core/signal.h"
#include "board/socket.h"
#include <cereal/types/array.hpp>
#include <spdlog/spdlog.h>
#include <intrin.h>
#include <array>
#include <vector>

#include "debug/traced_writer.h"

namespace bench {

// All four banks of 4164 64Kx1 DRAM on the IBM PC 5150 motherboard,
// represented as a single behavioral component.
//
// 4 banks x 9 chips (8 data + 1 parity) = 36 physical chips.
// Total capacity: 256KB + parity.
//
// Shared across all banks: MA0-MA7 (multiplexed address), ~WE.
// Per-bank: ~RAS, ~CAS, 9 data lines (DIN/DOUT per chip).
//
// 4164 pinout (16-pin DIP):
//   1=NC  2=DIN  3=~WE  4=~RAS  5=A0  6=A2  7=A1  8=VCC
//   9=A7  10=A5  11=A4  12=A3  13=A6  14=DOUT  15=~CAS  16=GND
class IC_DRAM_256K : public CallbackComponent
#if BENCH_CFG_TRACE
                   , public TracedWriter
#endif
{
public:
    IC_DRAM_256K();

    // Install across all 4 banks of 9 sockets each.
    // Each bank: socket[0]=parity, socket[1..8]=MD0..MD7.
    void install(std::vector<Socket>& bank0, std::vector<Socket>& bank1,
                 std::vector<Socket>& bank2, std::vector<Socket>& bank3);

    // Raw access for test harness pre-load / readback (power-off only).
    // All runtime memory access goes through the pin-level RAS/CAS protocol.
    uint8_t* data() { return ram_.data(); }
    const uint8_t* data() const { return ram_.data(); }
    static constexpr size_t size() { return 256 * 1024; }

    void save(cereal::BinaryOutputArchive& ar) override { serialize(ar); }
    void load(cereal::BinaryInputArchive& ar) override { serialize(ar); }
    template <class Archive> void serialize(Archive& ar) {
        ar(ram_, parity_);
        for (int i = 0; i < 4; ++i)
            ar(banks_[i].row_addr, banks_[i].row_latched, banks_[i].driving,
               banks_[i].ras_prev, banks_[i].cas_prev);
        ar(active_bank_);
    }

protected:
    void on_power_on() override;
    void on_power_off() override;
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

public:
    // Per-bank pins
    struct BankPins {
        Pin ras;          // ~RAS
        Pin cas;          // ~CAS
        Pin din[9];       // DIN per chip (0..7=data, 8=parity)
        Pin dout[9];      // DOUT per chip
    };
    struct Pins {
        // Address pins (shared -- same net for all 36 chips, contiguous in pool)
        PinBlock<8> a;    // MA0..MA7

        // Shared control
        Pin we;           // ~WE

        BankPins bank[4];
    };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {

        // Find the active bank: the one with ~RAS Low (only one at a time).
        // On ~RAS rising edge, the previously active bank needs processing too,
        // so also check the bank we were tracking.
        int b = active_bank_;

        if (b < 0) {
            // No active bank -- scan for a ~RAS falling edge
            for (int i = 0; i < 4; ++i) {
                if (p.bank[i].ras.level() == Level::Low && banks_[i].ras_prev != Level::Low) {
                    b = i;
                    break;
                }
            }
            if (b < 0) {
                return;
            }
        }

        auto& bank = banks_[b];
        const BankPins& bp = p.bank[b];
        Level ras_cur = bp.ras.level();
        Level cas_cur = bp.cas.level();

        // ~RAS falling edge: latch row address
        if (ras_cur == Level::Low && bank.ras_prev != Level::Low) {
            bank.row_addr = read_address(p);
            bank.row_latched = true;
            active_bank_ = b;
        }

        // ~RAS rising edge: end of cycle, release outputs
        if (ras_cur == Level::High && bank.ras_prev != Level::High) {
            bank.row_latched = false;
            if (bank.driving) {
                for (int i = 0; i < 9; ++i) {
                    Pin d = bp.dout[i];   // release() is non-const
                    d.release();
                }
                bank.driving = false;
            }
            active_bank_ = -1;
        }

        // ~CAS falling edge or RAS-fell-while-CAS-already-low:
        // latch column address, perform read or write.
        // Both edges may occur in the same eval (DMA first byte); check
        // row_latched AFTER the RAS handler above has had a chance to set it.
        bool cas_edge = (cas_cur == Level::Low && bank.cas_prev != Level::Low);
        bool ras_edge_with_cas = (ras_cur == Level::Low && bank.ras_prev != Level::Low
                                  && cas_cur == Level::Low);
        if (cas_edge && !bank.row_latched && !ras_edge_with_cas && active_bank_ >= 0) {
            spdlog::warn("[DRAM] ~CAS{} fall WITHOUT row latched! col=0x{:02X} ~WE={}",
                         b, read_address(p), int(p.we.level()));
        }
        if ((cas_edge || ras_edge_with_cas) && bank.row_latched) {
            uint8_t col_addr = read_address(p);
            uint32_t addr = (static_cast<uint32_t>(b) << 16)
                          | (static_cast<uint32_t>(bank.row_addr) << 8)
                          | col_addr;
            // Reconstruct linear address: 74S158 inverts, so row=~A0-A7, col=~A8-A15
            uint32_t linear = (static_cast<uint32_t>(uint8_t(~col_addr)) << 8) | uint8_t(~bank.row_addr);
            if (p.we.level() == Level::Low) {
                // Write: sample DIN pins, store to RAM
                uint8_t data = 0;
                for (int i = 0; i < 8; ++i) {
                    if (bp.din[i].level() == Level::High)
                        data |= (1 << i);
                }
                ram_[addr] = data;
                parity_[addr] = bp.din[8].level() == Level::High ? 1 : 0;
#if BENCH_CFG_TRACE
                // Every byte that becomes DRAM passes through here, whether the
                // 8088 or the 8237A drove the bus. Physical address is the linear
                // form (74S158 presents row/col inverted) plus the bank bits,
                // which U65/U47 decode straight from A16/A17.
                trace_write(linear | (static_cast<uint32_t>(b) << 16), data);
#endif
            } else {
                // Read: drive DOUT pins from RAM
                uint8_t data = ram_[addr];
                for (int i = 0; i < 8; ++i) {
                    bp.dout[i].drive((data >> i) & 1 ? Level::High : Level::Low);
                }
                bp.dout[8].drive(parity_[addr] ? Level::High : Level::Low);
                bank.driving = true;
            }
        }

        // Level-based: keep driving data as long as CAS is Low and we're reading.
        // The edge handler above sets driving=true on CAS fall; here we re-drive
        // on subsequent cycles so the data stays on the bus until CAS releases.
        if (bank.driving && cas_cur == Level::Low && p.we.level() != Level::Low) {
            uint8_t col_addr = read_address(p);
            uint32_t addr = (static_cast<uint32_t>(b) << 16)
                          | (static_cast<uint32_t>(bank.row_addr) << 8)
                          | col_addr;
            uint8_t data = ram_[addr];
            for (int i = 0; i < 8; ++i)
                bp.dout[i].drive((data >> i) & 1 ? Level::High : Level::Low);
            bp.dout[8].drive(parity_[addr] ? Level::High : Level::Low);
        }

        // ~CAS rising edge: release data outputs
        if (cas_cur == Level::High && bank.cas_prev != Level::High) {
            if (bank.driving) {
                for (int i = 0; i < 9; ++i) {
                    Pin d = bp.dout[i];   // release() is non-const
                    d.release();
                }
                bank.driving = false;
            }
        }

        bank.ras_prev = ras_cur;
        bank.cas_prev = cas_cur;
    }

    // Direction of the MD (DIN) block (see install()). Inlined by compiled
    // DAG code; the direction lambda calls it with pins_.
    __forceinline BidirDir dir_md(const Pins& p) const {
        return p.we.level() == Level::Low ? BidirDir::Input : BidirDir::Output;
    }

private:
    __forceinline uint8_t read_address(const Pins& p) const {
        // 8 contiguous Level bytes -> 8-bit address mask.
        // Load as uint64, compare bytes > 0 via movemask.
        const auto* q = reinterpret_cast<const __m128i*>(&SignalPool::levels[p.a.base]);
        return static_cast<uint8_t>(
            _mm_movemask_epi8(_mm_cmpgt_epi8(_mm_loadu_si128(q), _mm_setzero_si128())));
    }

    // 256KB data + parity
    std::array<uint8_t, 256 * 1024> ram_{};
    std::array<uint8_t, 256 * 1024> parity_{};  // 1 bit per byte

    Pins pins_{};

    Pin pin_vcc_;     // VCC

    // Per-bank state
    struct Bank {
        uint8_t row_addr = 0;
        bool row_latched = false;
        bool driving = false;
        Level ras_prev = Level::HiZ;
        Level cas_prev = Level::HiZ;
    };
    Bank banks_[4];
    int active_bank_ = -1;  // which bank has ~RAS Low (-1 = none)

    BENCH_CG_PINS(false)
};

} // namespace bench
