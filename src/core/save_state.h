#pragma once
// Save-state file format and helpers.
//
// Save: save_system() writes header + signal pool + 8088 + all other components.
// Load: wire(bios, ..., &ar) consumes header + signal pool + 8088 from archive,
//       then load_remaining() consumes the rest after scheduler is set up.

#include <cereal/cereal.hpp>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace bench {

class Scheduler;
class Component;
class IC_8088;
class IC_8284A;

static constexpr uint32_t SAVE_STATE_VERSION = 1;

struct SaveFileHeader {
    char magic[4] = {'B','N','5','1'};
    uint32_t version = SAVE_STATE_VERSION;
    uint32_t flags = 0;
    uint64_t clk_cycles = 0;

    template <class Archive>
    void serialize(Archive& ar) {
        ar(cereal::binary_data(magic, 4), version, flags, clk_cycles);
    }
};

struct SignalPoolState {
    int count = 0;
    std::vector<int8_t> levels;

    template <class Archive>
    void serialize(Archive& ar) {
        ar(count, levels);
    }
};

// Save full system state. Scheduler must be paused.
bool save_system(Scheduler& sched, IC_8088* cpu, IC_8284A* clk_gen,
                 const std::filesystem::path& path);

// Validate a save file header without loading.
bool load_header(const std::filesystem::path& path, SaveFileHeader& hdr);

// After wire(..., &ar) has consumed header + signal pool + 8088 from the
// archive, call this to load all remaining component state. The scheduler
// and all external components (ISA_Bus, keyboard, speaker) must already
// be registered.
void load_remaining(cereal::BinaryInputArchive& ar, Scheduler& sched, IC_8088* cpu);

} // namespace bench
