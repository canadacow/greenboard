#pragma once
#include <cereal/archives/binary.hpp>
#include <string>
#include <cstdint>

namespace bench {

class ISA_Bus;

// ISA_Card -- pure virtual interface for 8-bit ISA expansion cards.
//
// Cards implement device-specific logic (port claims, I/O handlers, DMA,
// MMIO). The ISA_Bus handles all bus protocol, signal tracking, and DAG
// registration. Cards are NOT Components -- the bus is the single
// CallbackComponent for the entire ISA subsystem.
//
// Cards access bus helpers (raise_irq, assert_drq, etc.) through the
// bus_ pointer, set automatically by ISA_Bus::insert_card().
class ISA_Card {
public:
    virtual ~ISA_Card() = default;

    // Card identity.
    virtual const std::string& card_name() const = 0;

    // Port/address claiming.
    virtual bool claims_port(uint16_t port) = 0;
    virtual bool claims_mmio(uint32_t addr) = 0;

    // I/O port handlers.
    virtual uint8_t on_io_read(uint16_t port) = 0;
    virtual void    on_io_write(uint16_t port, uint8_t val) = 0;

    // MMIO handlers.
    virtual uint8_t on_mmio_read(uint32_t addr) = 0;
    virtual void    on_mmio_write(uint32_t addr, uint8_t val) = 0;

    // Wait states: CLK cycles to hold I/O CH RDY low when a CPU memory
    // cycle to this card begins. Cards that synchronize CPU access to an
    // internal clock (CGA character clock) override this. Default: none.
    virtual uint32_t mmio_wait_clks(uint32_t /*addr*/) { return 0; }

    // DMA: provide next byte for device->memory transfer.
    virtual uint8_t on_dma_read() { return 0xFF; }

    // DMA: receive next byte for memory->device transfer.
    virtual void on_dma_write(uint8_t /*val*/) {}

    // DMA: terminal count fired for this channel.
    virtual void on_dma_complete(int /*channel*/) {}

    // Save/load card state for save-states. Default no-op.
    virtual void card_save(cereal::BinaryOutputArchive&) {}
    virtual void card_load(cereal::BinaryInputArchive&) {}

    // ---- Catch-up clocking (optional) ----
    // A card that returns true from lazy_clocked() is not ticked every
    // CLK. The bus calls advance(n) with the number of CLKs since the
    // last call:
    //   - before every port read or write addressed to the card,
    //   - when the deadline the card returned last time arrives,
    //   - and at least every ISA_Bus::LAZY_MAX_CLKS.
    // advance(n) must leave the card exactly as n single-CLK ticks would
    // have. It returns how many CLKs may pass before the card next does
    // something the machine can see by itself (changes an IRQ line):
    // 1 if unsure, UINT64_MAX if never. Port handlers therefore always
    // see the card caught up to the current CLK. MMIO and DMA handlers
    // do NOT trigger a catch-up, so they must not depend on the card's
    // own clock.
    virtual bool lazy_clocked() const { return false; }
    virtual uint64_t advance(uint64_t /*clks*/) { return UINT64_MAX; }

    // Lifecycle.
    virtual void on_power_on() {}

    // Bus access (set by ISA_Bus::insert_card).
    ISA_Bus* bus() const { return bus_; }

protected:
    ISA_Bus* bus_ = nullptr;
    friend class ISA_Bus;
};

} // namespace bench
