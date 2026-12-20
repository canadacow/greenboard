#pragma once
// Game Blaster catch-up clocking: audio output must be sample-for-sample
// what per-CLK clocking produces.
//
// A real ISA_Bus (its own signals, no CPU) carries a Game Blaster that is
// clocked the way the bus clocks catch-up cards: advanced before each port
// access and otherwise only when due. A second Game Blaster is advanced by
// exactly one CLK on every CLK -- the pre-catch-up behaviour -- and gets
// each port write at the instant the bus delivers it. Both play the same
// register script; their captured sample streams are compared.
#include "isa/isa_bus.h"
#include "isa/isa_card.h"
#include "isa/isa_cms.h"
#include "board/isa_slot.h"
#include "core/signal.h"
#include <spdlog/spdlog.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bench {

// Sits in the slot in place of the card under test and forwards to it,
// copying every port write to the reference card.
class CmsTap final : public ISA_Card {
public:
    CmsTap(ISA_CMS& dut, ISA_CMS& ref) : dut_(dut), ref_(ref) {}
    const std::string& card_name() const override { return name_; }
    bool claims_port(uint16_t port) override { return dut_.claims_port(port); }
    bool claims_mmio(uint32_t) override { return false; }
    uint8_t on_io_read(uint16_t port) override { return dut_.on_io_read(port); }
    void on_io_write(uint16_t port, uint8_t val) override {
        ++writes;
        dut_.on_io_write(port, val);
        ref_.on_io_write(port, val);
    }
    uint8_t on_mmio_read(uint32_t) override { return 0xFF; }
    void on_mmio_write(uint32_t, uint8_t) override {}
    bool lazy_clocked() const override { return true; }
    uint64_t advance(uint64_t clks) override {
        ++advances;
        return dut_.advance(clks);
    }
    uint64_t writes = 0;
    uint64_t advances = 0;
private:
    ISA_CMS& dut_;
    ISA_CMS& ref_;
    std::string name_{"CMS tap"};
};

inline bool test_cms_catchup() {
    // --- A bare ISA bus ---
    std::vector<std::unique_ptr<Signal>> sigs;
    auto mk = [&](const char* name, Level lvl) {
        sigs.push_back(std::make_unique<Signal>(std::string("cmstest_") + name));
        sigs.back()->drive(lvl);
        return sigs.back().get();
    };
    IsaSlot slot("CMSTEST");
    for (int i = 0; i < 8; ++i)  slot.sd[i] = mk("sd", Level::Low);
    slot.ior   = mk("ior", Level::High);
    slot.iow   = mk("iow", Level::High);
    slot.memr  = mk("memr", Level::High);
    slot.memw  = mk("memw", Level::High);
    slot.aen   = mk("aen", Level::Low);
    slot.dack1 = mk("dack1", Level::High);
    slot.dack2 = mk("dack2", Level::High);
    slot.dack3 = mk("dack3", Level::High);
    slot.tc    = mk("tc", Level::Low);

    ISA_Bus bus;
    bus.install(slot);

    ISA_CMS dut(0x220), ref(0x220);
    std::vector<CMSRing::Frame> dut_out, ref_out;
    dut.capture_to(&dut_out);
    ref.capture_to(&ref_out);
    CmsTap tap(dut, ref);
    bus.insert_card(0, &tap);
    bus.on_power_on();
    dut.on_power_on();
    ref.on_power_on();

    // One CLK: the reference card first (cards used to be ticked at the
    // top of the bus cycle, before port dispatch), then the bus.
    uint64_t clk = 0;
    auto cycle = [&] {
        ref.advance(1);
        bus.on_cycle(nullptr);
        ++clk;
    };
    // A CPU-style port write: address and data valid, ~IOW Low for two
    // CLKs (the bus latches on the edge and delivers on the next CLK).
    auto out = [&](uint16_t port, uint8_t val) {
        // The bus takes the address from SignalPool::bus_address, which
        // the scheduler normally packs from the address nets each CLK.
        // There is no scheduler here (this test must run before a board
        // exists), so set it directly.
        SignalPool::bus_address = port;
        for (int i = 0; i < 8; ++i)
            slot.sd[i]->drive((val >> i) & 1 ? Level::High : Level::Low);
        slot.iow->drive(Level::Low);
        cycle();
        cycle();
        slot.iow->drive(Level::High);
        cycle();
    };
    auto reg = [&](int chip, uint8_t r, uint8_t v) {
        out((uint16_t)(0x221 + chip * 2), r);
        out((uint16_t)(0x220 + chip * 2), v);
    };

    uint32_t seed = 0xC0FFEE;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };

    // --- Script ---
    // Start both chips with every tone channel sounding.
    for (int chip = 0; chip < 2; ++chip) {
        reg(chip, 0x1C, 0x02);                      // reset
        reg(chip, 0x1C, 0x01);                      // sound enable
        for (uint8_t ch = 0; ch < 6; ++ch) {
            reg(chip, ch, (uint8_t)(0x4F + ch * 0x20));         // amplitude L/R
            reg(chip, (uint8_t)(0x08 + ch), (uint8_t)(40 * ch + 17));  // frequency
        }
        reg(chip, 0x10, 0x43);                      // octaves
        reg(chip, 0x11, 0x25);
        reg(chip, 0x12, 0x36);
        reg(chip, 0x14, 0x3F);                      // tone enable
        reg(chip, 0x15, 0x24);                      // noise enable
        reg(chip, 0x16, 0x21);                      // noise sources
        reg(chip, 0x18, 0x8A);                      // envelope 0
        reg(chip, 0x19, 0x9C);                      // envelope 1
    }
    // Then keep rewriting registers at every kind of spacing: back to
    // back, a few CLKs apart, and gaps far longer than the bus's
    // catch-up interval.
    static const uint8_t regs[] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x08, 0x09, 0x0A, 0x0B, 0x0C,
        0x0D, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x18, 0x19, 0x1C };
    const uint64_t total = 30'000'000;              // ~6.3 s of 4.77 MHz
    while (clk < total) {
        uint32_t kind = rnd() % 10;
        uint32_t gap = kind < 3 ? 0
                     : kind < 6 ? rnd() % 200
                     : kind < 9 ? rnd() % 5000
                                : rnd() % 300000;
        for (uint32_t i = 0; i < gap; ++i) cycle();
        uint8_t r = regs[rnd() % (sizeof regs)];
        uint8_t v = (uint8_t)rnd();
        if (r == 0x1C) v = (rnd() % 16) ? 0x01 : (uint8_t)(v & 0x03);  // mostly stay enabled
        reg((int)(rnd() & 1), r, v);
    }
    // Let the bus reach its next catch-up with no further writes.
    for (uint64_t i = 0; i < 2 * ISA_Bus::LAZY_MAX_CLKS; ++i) cycle();

    // --- Compare ---
    // The catch-up card may trail by what one catch-up interval produces.
    const size_t max_lag = 16;
    bool ok = true;
    if (dut_out.size() > ref_out.size() || dut_out.size() + max_lag < ref_out.size()) {
        spdlog::error("  sample counts differ: catch-up {} vs per-CLK {}",
                      dut_out.size(), ref_out.size());
        ok = false;
    }
    size_t n = dut_out.size() < ref_out.size() ? dut_out.size() : ref_out.size();
    size_t nonzero = 0, changes = 0;
    for (size_t i = 0; i < n; ++i) {
        if (dut_out[i].l != ref_out[i].l || dut_out[i].r != ref_out[i].r) {
            spdlog::error("  sample {} differs: catch-up ({}, {}) vs per-CLK ({}, {})",
                          i, dut_out[i].l, dut_out[i].r, ref_out[i].l, ref_out[i].r);
            ok = false;
            break;
        }
        if (ref_out[i].l || ref_out[i].r) ++nonzero;
        if (i && (ref_out[i].l != ref_out[i - 1].l || ref_out[i].r != ref_out[i - 1].r)) ++changes;
    }
    // Guard against a vacuous pass: the script must have made sound, the
    // writes must have gone through the bus, and the card must really
    // have been clocked in batches.
    if (nonzero < n / 4 || changes < n / 20) {
        spdlog::error("  script produced too little sound: {} nonzero, {} changes of {}",
                      nonzero, changes, n);
        ok = false;
    }
    if (tap.writes < 1000) {
        spdlog::error("  only {} port writes reached the card", tap.writes);
        ok = false;
    }
    if (tap.advances * 10 > clk) {
        spdlog::error("  card was advanced {} times in {} CLKs -- not batched",
                      tap.advances, clk);
        ok = false;
    }
    spdlog::info("  {} CLKs, {} port writes, {} catch-ups, {} samples compared ({} nonzero, {} changes)",
                 clk, tap.writes, tap.advances, n, nonzero, changes);
    return ok;
}

} // namespace bench
