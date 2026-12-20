// Compiled DAG runtime.
//
// The scheduler evaluates one "permutation" (a full ordering of every
// component) per CLK cycle. The first time a permutation is used, the
// scheduler hands its ordering to this class. A worker thread writes that
// ordering out as one straight-line C++ function -- one call per component,
// in order, with each chip's pin indices as constexpr literals -- runs the
// C++ compiler on it, loads the resulting DLL, and publishes the function.
// The scheduler picks it up at the top of the next cycle and from then on
// calls it in place of walking the plan.
//
// While a new ordering is at the compiler (about a second or two) the
// scheduler keeps walking the plan as before. Compiled orderings are kept
// on disk next to the build, keyed by this exact executable and board, so
// later runs start with them already loaded.
#pragma once
#include "gen/cg_iface.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bench {

class CgRuntime {
public:
    // What the generator needs to know about one component.
    struct Comp {
        Component* obj = nullptr;
        std::string name;       // for comments in the generated source
        std::string type;       // C++ type, e.g. "bench::IC_74S04<43>"
        bool is_pins = false;   // true: obj->eval(constexpr Pins); false: thunk(obj, f)
        std::string pins;       // flat initializer for the Pins struct
        bool noinline = false;
        cg::Thunk thunk = nullptr;
    };

    CgRuntime();
    ~CgRuntime();

    // Load what is already compiled for this executable + board, then start
    // the compile worker. Call once, before the clock runs.
    void start(std::vector<Comp> comps);

    // ---- Clock thread only ----

    // Ask for a permutation to be compiled. `order` is the plan as indices
    // into the component list given to start().
    void request(uint64_t perm, std::vector<int> order);

    // True when newly compiled functions were just adopted; the caller
    // should then re-run lookup() for anything it has cached.
    bool poll() {
        if (!pending_.load(std::memory_order_relaxed)) [[likely]] return false;
        table_ = pending_.exchange(nullptr, std::memory_order_acq_rel);
        return true;
    }

    cg::PermFn lookup(uint64_t perm, uint64_t order_hash) const {
        if (!table_) return nullptr;
        auto it = table_->find(perm);
        if (it == table_->end() || it->second.order_hash != order_hash) return nullptr;
        return it->second.fn;
    }

    static uint64_t order_hash(const int* order, size_t n) {
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < n; ++i) { h ^= uint64_t(order[i]); h *= 1099511628211ull; }
        return h;
    }

private:
    using Table = std::unordered_map<uint64_t, cg::Entry>;
    using Known = std::map<uint64_t, std::vector<int>>;

    void worker();
    std::string generate(const Known& perms) const;
    const Table* compile(const Known& perms);
    const Table* load(const std::filesystem::path& dll);

    std::vector<Comp> comps_;
    std::vector<Component*> objs_;
    std::vector<cg::Thunk> thunks_;
    std::filesystem::path dir_;     // cache directory for this exe + board
    int next_ordinal_ = 0;
    int load_seq_ = 0;

    const Table* table_ = nullptr;                  // clock thread's current table
    std::atomic<const Table*> pending_{nullptr};    // worker -> clock thread
    std::vector<std::unique_ptr<Table>> tables_;    // keeps every table alive

    Known known_;                                   // every ordering seen so far
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<std::pair<uint64_t, std::vector<int>>> queue_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace bench
