// Interface between the host (core/cg_runtime) and a compiled-DAG DLL
// that it generated, compiled and loaded at runtime.
#pragma once
#include <cstdint>

namespace bench { class Component; }

namespace cg {

// One compiled permutation: the whole plan, in order, as straight-line code.
using PermFn = void (*)(void* caller);

// How the DLL calls a component whose logic is not inlined into it.
using Thunk = void (*)(bench::Component*, void* caller);

struct Entry {
    uint64_t perm;        // bidir direction permutation this function is for
    uint64_t order_hash;  // hash of the plan order it was generated from
    PermFn fn;
};

// The DLL exports these two functions (C linkage).
//   cg_table: its compiled permutations.
//   cg_init:  give it the component objects (in scheduler order), the call
//             thunks for the same indices, and the signal level array.
using TableFn = const Entry* (*)(int* count);
using InitFn = void (*)(bench::Component* const* comps, const Thunk* thunks, void* levels);

}  // namespace cg
