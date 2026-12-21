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
// While a new ordering is at the compiler (a few seconds) the scheduler
// keeps walking the plan as before. Each compile holds only the orderings
// that were new, in its own DLL. They are kept on disk next to the build,
// keyed by the board and by the contents of every source file they were
// compiled from, so later runs -- and rebuilds that leave those files
// alone -- start with them already loaded.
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

    // One bidir block's direction, in scheduler order. The permutation is
    // the sum over blocks of (direction >> 1) * weight.
    struct Dir {
        int comp = 0;           // index of the owning component
        std::string member;     // inline `BidirDir member(const Pins&)`, or empty
        uint64_t weight = 0;
        void* fn = nullptr;     // BidirDir (*)(void*): used when member is empty
        void* ctx = nullptr;
    };

    CgRuntime();
    ~CgRuntime();

    // Load what is already compiled for these sources + board, then start
    // the compile worker. Call once, before the clock runs.
    void start(std::vector<Comp> comps, std::vector<Dir> dirs);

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
        auto it = table_->perms.find(perm);
        if (it == table_->perms.end() || it->second.order_hash != order_hash) return nullptr;
        return it->second.fn;
    }

    // Compiled permutation selection (every block's direction, inlined
    // where the chip allows), or nullptr until the first compile lands.
    cg::SelectFn select() const { return table_ ? table_->select : nullptr; }

    static uint64_t order_hash(const int* order, size_t n) {
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < n; ++i) { h ^= uint64_t(order[i]); h *= 1099511628211ull; }
        return h;
    }

private:
    struct Table {
        std::unordered_map<uint64_t, cg::Entry> perms;
        cg::SelectFn select = nullptr;
    };
    using Known = std::map<uint64_t, std::vector<int>>;

    void worker();
    std::string generate(const Known& perms) const;
    const Table* compile(const Known& perms);
    void load_into(Table& t, const std::filesystem::path& dll);

    std::vector<Comp> comps_;
    std::vector<Component*> objs_;
    std::vector<cg::Thunk> thunks_;
    std::vector<Dir> dirs_;
    std::vector<void*> dir_fns_, dir_ctxs_;
    std::filesystem::path dir_;    // cache directory for this board
    int next_ordinal_ = 0;
    int load_seq_ = 0;

    const Table* table_ = nullptr;                  // clock thread's current table
    std::atomic<const Table*> pending_{nullptr};    // worker -> clock thread
    std::vector<std::unique_ptr<Table>> tables_;    // keeps every table alive

    const Table* latest_ = nullptr;                 // worker's newest table (all DLLs so far)
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<std::pair<uint64_t, std::vector<int>>> queue_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace bench
