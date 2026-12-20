#pragma once
#include "core/types.h"
#include "core/signal.h"
#include "host_platform/fiber.h"
#include <cereal/archives/binary.hpp>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace bench {

// Base class for anything that sits in a socket on the motherboard.
//
// Two concrete subclasses model the two kinds of IC:
//
//   ThreadedComponent -- sequential/clocked ICs (8088, 8284A, 8288, 8259A, ...).
//     Has its own thread and mailbox. Woken asynchronously by signal changes.
//
//   InlineComponent -- combinational logic (74S373, 74S138, 74S245).
//     No thread. Evaluated synchronously by the Scheduler at each CLK edge.
//
class Component {
public:
    explicit Component(std::string name);
    virtual ~Component();

    const std::string& name() const { return name_; }
    void set_name(std::string name) { name_ = std::move(name); }

    const std::string& description() const { return description_; }
    void set_description(std::string desc) { description_ = std::move(desc); }

    // Power control. Subclass semantics differ:
    //   ThreadedComponent: starts/stops the worker thread.
    //   InlineComponent: resets internal state (no thread).
    virtual void power_on() = 0;
    virtual void power_off() = 0;
    virtual bool is_powered() const = 0;

    // Save/load state for save-states. Default no-op (combinational ICs).
    virtual void save(cereal::BinaryOutputArchive&) {}
    virtual void load(cereal::BinaryInputArchive&) {}

    // ---- Compiled DAG support (see core/scheduler.h, docs/optimization.md) ----
    // Each permutation's plan is compiled at runtime into one straight-line
    // function (core/cg_runtime.h). How a component appears in that code:
    //   Virtual -- called through its virtual on_cycle, as the plan walk does.
    //   Direct  -- called through a pointer straight to Class::on_cycle (no
    //              vtable lookup). Opt in with BENCH_CG_DIRECT(Class).
    //   Pins    -- its logic is inlined: `chip->eval(PINS)` with PINS a
    //              constexpr copy of the chip's `pins_`, so every pin index
    //              is a literal. Opt in with BENCH_CG_PINS(). The chip keeps
    //              one definition of its logic, eval(const Pins&), defined
    //              in its header, which on_cycle also calls.
    enum class CgKind { Virtual, Direct, Pins };
    struct CgInfo {
        CgKind kind = CgKind::Virtual;
        void (*direct)(Component*, Fiber) = nullptr;   // Direct: the call target
        std::string pins;       // flat brace-initializer body for the Pins struct
        bool noinline = false;  // keep one copy per chip, not one per permutation
    };
    virtual void cg_describe(CgInfo&) const {}
    void cg_cycle(Fiber f) { on_cycle(f); }

    // A Pins struct must be an aggregate made only of Pin / PinBlock / int
    // members (all int-sized), so a flat list of ints brace-initializes it.
    template<class P>
    static std::string cg_flat(const P& p) {
        static_assert(std::is_aggregate_v<P> && std::is_trivially_copyable_v<P> &&
                      sizeof(P) % sizeof(int) == 0, "Pins must be a flat aggregate of ints");
        const int* v = reinterpret_cast<const int*>(&p);
        std::string s;
        for (size_t i = 0; i < sizeof(P) / sizeof(int); ++i) {
            if (i) s += ",";
            s += std::to_string(v[i]);
        }
        return s;
    }

    // Pin direction declarations for wiring visualization and dependency graph.
    static constexpr int SLOT_WORDS = (SignalPool::MAX_SIGNALS + 63) / 64;
    void declare_input(Pin p)  { if (p.idx == 0) return; inputs_[p.idx / 64]  |= uint64_t(1) << (p.idx % 64); }
    void declare_output(Pin p) { if (p.idx == 0) return; outputs_[p.idx / 64] |= uint64_t(1) << (p.idx % 64); }

    // Async inputs are sampled by the IC at a future point (e.g. INTR, NMI,
    // READY, TEST on the 8088). They appear in the wiring graph as inputs
    // but create no ordering edges in the dependency DAG -- the value read
    // this cycle was driven in a previous cycle.
    void declare_async_input(Pin p) {
        if (p.idx == 0) return;
        inputs_[p.idx / 64]       |= uint64_t(1) << (p.idx % 64);
        async_inputs_[p.idx / 64] |= uint64_t(1) << (p.idx % 64);
    }

    const uint64_t* inputs()  const { return inputs_; }
    const uint64_t* outputs() const { return outputs_; }
    const uint64_t* async_inputs() const { return async_inputs_; }

    // Tri-state direction for bidir blocks (bit-flag values for composing masks).
    enum class BidirDir : uint8_t {
        HiZ    = 1,  // pins disconnected (no dependency either way)
        Input  = 2,  // component reads these pins
        Output = 4,  // component drives these pins
    };
    friend constexpr BidirDir operator|(BidirDir a, BidirDir b) {
        return BidirDir(uint8_t(a) | uint8_t(b));
    }
    friend constexpr bool operator&(BidirDir mask, BidirDir d) {
        return (uint8_t(mask) & uint8_t(d)) != 0;
    }

    // Bidirectional pin blocks whose direction changes at runtime.
    // The scheduler builds a DAG per direction permutation and selects at runtime.
    //
    // Three states: Output (drives out_mask, reads in_mask),
    //               Input  (reads out_mask, drives in_mask),
    //               HiZ    (pins removed from both eff_out and eff_in).
    //
    // `possible` is a bitmask of BidirDir values this block can be in.
    // The scheduler enumerates the Cartesian product of each block's
    // possible states, so the permutation count is the product of
    // per-block popcount(possible), not 3^N.
    //
    // For unpaired blocks (e.g. 8088 AD0-AD7), in_mask is all zeros.
    // For paired blocks (e.g. 74S245 A+B), out_mask and in_mask are anti-correlated.
    struct BidirBlock {
        uint64_t out_mask[SLOT_WORDS] = {};
        uint64_t in_mask[SLOT_WORDS]  = {};
        std::function<BidirDir()> direction;
        BidirDir possible = {};

        // The same callable as `direction`, as a plain function pointer plus
        // context. The scheduler calls this every cycle: one load to reach
        // the target, not std::function's impl-then-vtable chase.
        BidirDir (*dir_fn)(void*) = nullptr;
        void* dir_ctx = nullptr;
        std::shared_ptr<void> dir_owner;  // keeps dir_ctx alive

        // Compiled DAG: name of a public member of the owning chip,
        // `BidirDir NAME(const Pins&)`, defined inline in its header, that
        // computes this same direction. Set with cg_dir() right after
        // declaring the block; the direction lambda should just call it
        // with pins_ so there is one definition. Null: the compiled code
        // calls dir_fn through a pointer.
        const char* cg_dir = nullptr;

        template<class F>
        void set_direction(F&& f) {
            using Fn = std::decay_t<F>;
            auto owned = std::make_shared<Fn>(std::forward<F>(f));
            Fn* raw = owned.get();
            dir_ctx = raw;
            dir_fn = [](void* c) -> BidirDir { return (*static_cast<Fn*>(c))(); };
            direction = [raw]() -> BidirDir { return (*raw)(); };
            dir_owner = std::move(owned);
        }
    };

    // Single-sided bidir block. Default possible: Input | Output.
    template<class F>
    void declare_bidir_block(std::initializer_list<Pin> pins,
                             BidirDir possible_states,
                             F&& dir_fn) {
        bidir_blocks_.emplace_back();
        auto& b = bidir_blocks_.back();
        for (auto p : pins)
            if (p.idx != 0)
                b.out_mask[p.idx / 64] |= uint64_t(1) << (p.idx % 64);
        b.set_direction(std::forward<F>(dir_fn));
        b.possible = possible_states;
    }
    template<class F>
    void declare_bidir_block(std::initializer_list<Pin> pins, F&& dir_fn) {
        declare_bidir_block(pins, BidirDir::Input | BidirDir::Output, std::forward<F>(dir_fn));
    }

    // Name the inline direction member for the block just declared (see
    // BidirBlock::cg_dir). Only for chips that use BENCH_CG_PINS.
    void cg_dir(const char* member_name) { bidir_blocks_.back().cg_dir = member_name; }

    // Paired bidir block with explicit possible states.
    // out_pins driven when direction()=Output, in_pins driven when Input.
    // HiZ: both sides disconnected.
    template<class F>
    void declare_bidir_pair(std::initializer_list<Pin> out_pins,
                            std::initializer_list<Pin> in_pins,
                            BidirDir possible_states,
                            F&& dir_fn) {
        bidir_blocks_.emplace_back();
        auto& b = bidir_blocks_.back();
        for (auto p : out_pins)
            if (p.idx != 0)
                b.out_mask[p.idx / 64] |= uint64_t(1) << (p.idx % 64);
        for (auto p : in_pins)
            if (p.idx != 0)
                b.in_mask[p.idx / 64] |= uint64_t(1) << (p.idx % 64);
        b.set_direction(std::forward<F>(dir_fn));
        b.possible = possible_states;
    }

    const std::vector<BidirBlock>& bidir_blocks() const { return bidir_blocks_; }

protected:
    // Called when a connected signal changes.
    virtual void on_cycle(Fiber caller) {}
    virtual void on_power_on() {}
    virtual void on_power_off() {}

    // Each subclass routes itself into the correct Signal subscriber list.
    virtual void subscribe_to(Signal& sig) = 0;

    std::vector<Signal*> connected_signals_;

    friend class Signal;
    friend class Scheduler;
    friend class ISA_Bus;

private:
    std::string name_;
    std::string description_;
    uint64_t inputs_[SLOT_WORDS]       = {};
    uint64_t outputs_[SLOT_WORDS]      = {};
    uint64_t async_inputs_[SLOT_WORDS] = {};
    std::vector<BidirBlock> bidir_blocks_;
    friend class Scheduler;
};

// Put one of these at the end of a chip class body.
#define BENCH_CG_DIRECT(Class)                                              \
public:                                                                     \
    void cg_describe(::bench::Component::CgInfo& i) const override {        \
        i.kind = ::bench::Component::CgKind::Direct;                        \
        i.direct = &Class::cg_direct;                                       \
    }                                                                       \
    static void cg_direct(::bench::Component* c, ::bench::Fiber f) {        \
        static_cast<Class*>(c)->Class::on_cycle(f);                         \
    }

// NOINLINE: true for big chips, so the compiler specializes the logic once
// per chip instance and not once per permutation.
#define BENCH_CG_PINS(NOINLINE)                                             \
public:                                                                     \
    void cg_describe(::bench::Component::CgInfo& i) const override {        \
        i.kind = ::bench::Component::CgKind::Pins;                          \
        i.pins = ::bench::Component::cg_flat(pins_);                        \
        i.noinline = NOINLINE;                                              \
    }

} // namespace bench
