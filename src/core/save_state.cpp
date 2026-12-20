#include "core/save_state.h"
#include "core/scheduler.h"
#include "core/signal.h"
#include "ic/ic_8088.h"
#include "ic/ic_8284a.h"

#include <cereal/archives/binary.hpp>
#include <cereal/types/vector.hpp>

#include <spdlog/spdlog.h>
#include <fstream>
#include <cstring>

namespace bench {

bool save_system(Scheduler& sched, IC_8088* cpu, IC_8284A* clk_gen,
                 const std::filesystem::path& path) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) {
        spdlog::error("[SaveState] cannot write {}", path.string());
        return false;
    }

    try {
        cereal::BinaryOutputArchive ar(ofs);

        // Header
        SaveFileHeader hdr;
        hdr.clk_cycles = clk_gen ? clk_gen->clk_cycles() : 0;
        ar(hdr);

        // Signal pool
        SignalPoolState sp;
        sp.count = SignalPool::count;
        sp.levels.resize(sp.count);
        for (int i = 0; i < sp.count; ++i)
            sp.levels[i] = static_cast<int8_t>(SignalPool::levels[i]);
        ar(sp);

        // 8088 state (saved separately -- archive constructor consumes it on load)
        if (cpu) cpu->save(ar);

        // All other components via scheduler walk.
        // 8088's save() was already called above; the scheduler walk will call
        // it again (it's registered as a coro). We need to skip it.
        sched.for_each_component([&](Component* c) {
            if (c != static_cast<Component*>(cpu))
                c->save(ar);
        });

        spdlog::info("[SaveState] saved to {} ({} CLK)", path.string(), hdr.clk_cycles);
        return true;
    } catch (const std::exception& e) {
        spdlog::error("[SaveState] save failed: {}", e.what());
        return false;
    }
}

bool load_header(const std::filesystem::path& path, SaveFileHeader& hdr) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    try {
        cereal::BinaryInputArchive ar(ifs);
        ar(hdr);
        return std::memcmp(hdr.magic, "BN51", 4) == 0
            && hdr.version == SAVE_STATE_VERSION;
    } catch (...) {
        return false;
    }
}

void load_remaining(cereal::BinaryInputArchive& ar, Scheduler& sched, IC_8088* cpu) {
    // After wire() has consumed: header, signal pool, 8088 state from the archive,
    // load all other registered components (same order as save, skipping 8088).
    sched.for_each_component([&](Component* c) {
        if (c != static_cast<Component*>(cpu))
            c->load(ar);
    });

    spdlog::info("[SaveState] load complete");
}

} // namespace bench
