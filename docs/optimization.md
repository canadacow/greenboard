# Clock-thread optimization notes

Profile and generated-code review of the clock thread, 2026-12-20, at commit
27f8be9. All four candidates below were then implemented; see "Results" for
what was and was not measured.

## Results

All four changes together, `bench_8088` (CPU benchmark, unthrottled), HEAD
build against the new build, alternating, 8 runs each:

| Build | MHz |
|---|---|
| HEAD (27f8be9) | 5.97 - 6.00 |
| With the four changes | 6.16 - 6.19 |

That is about +3%. Not measured: the full emulator at the DOS prompt, and
each change on its own. `bench_8088` does no HostFS I/O, so the logging
change contributes nothing to this number.

`test_8088`: 43 of 43 pass with the four changes. Five of those tests
(test_memw_no_io, test_post_dipsw, test_post_fdc_detect, test_post_pkey,
test_post_pki) have .asm sources that are untracked in git, so a fresh clone
cannot run them.

What changed:

1. Permutation loop: `Component::BidirBlock` now also holds the direction
   callable as a plain function pointer plus context (`dir_fn`, `dir_ctx`),
   and the scheduler walks a flat `dir_entries_` array with precomputed
   3^i weights. The loop went from 21 instructions with a stack-bound
   counter to 10 with the pointer in a register.
2. Gates: `&`/`|` in the 74S00, 74S00_U81, 74LS32 and 74S10. The compiled
   74S00 loop now has no data-dependent branches.
3. Logging: all 18 per-command `spdlog::info` calls in isa_testcard.cpp are
   now `debug`.
4. 74S244: each group is checked at install; where its inputs and outputs
   are consecutive slots it moves as one 32-bit word, otherwise the per-pin
   path runs as before. On this board: U15 group 1 and U17 both groups
   qualify (3 of 8 groups); U16 and U23 do not. Laying out U16/U23's nets
   contiguously in board_wiring.h would extend it.

## Compiled DAG (2026-12-20)

The scheduler now compiles each plan ordering to native code at runtime.
Code: `src/core/cg_runtime.{h,cpp}`, `src/gen/cg_chips.h`, the
`BENCH_CG_PINS` / `BENCH_CG_DIRECT` macros in `src/core/component.h`.

How it works:

- The first time `Scheduler::evaluate()` meets a permutation it hands the
  plan's ordering to `CgRuntime`. A worker thread writes one C++ file with
  every known ordering as a straight-line function, runs `cl` on it, loads
  the DLL and publishes it. `evaluate()` then calls that function.
- Each chip's per-cycle logic is one inline `eval(const Pins&)` in its
  header. `on_cycle` calls it with the chip's `pins_`; generated code calls
  it with a `constexpr Pins`, so every pin index is a literal.
- While an ordering is at the compiler (about 4 s, once per new ordering
  per build) the plan is walked as before.
- Compiled orderings are kept in `build/cg_cache/<target>_<config>/<key>/`,
  keyed by the executable's link timestamp plus every component's type and
  pins. A rebuild or a board change starts a fresh cache.
- A compile or load failure is fatal: the errors are logged and the
  process exits with code 3.
- `Scheduler::kUseCompiledDag = false` turns it off for A/B runs.

Inlined: every 74xx chip, TD1, DIP switches, SW1/SW2 muxes, 8288, 8237A,
8259A, 8253, 8255A, DRAM, both ROM types, speaker driver (48 of the 51
components on the test bench). Still plain calls: 8088, ISA bus, test
keyboard.

Results, `bench_8088`, unthrottled:

| Build                                             | MHz         |
|---------------------------------------------------|-------------|
| Plan walked (no compiled orderings)               | 6.20 - 6.28 |
| Compiled, glue and latch chips inlined (20 types) | 8.04 - 8.07 |
| Compiled, big chips inlined too, one copy per chip | 8.25 - 8.26 |
| Same, big chips inlined into every ordering        | 8.27 - 8.39 |
| + rdtsc debugger check every 256 cycles            | 8.54 - 8.65 |
| + permutation selection compiled                   | 10.39 - 10.43 |

Compiled permutation selection: 15 direction lambdas across 9 chips now
call an inline `dir_x(const Pins&)` member in the chip's header, tagged
with `cg_dir("dir_x")`. The generated code's `cg_select()` computes the
permutation with those inlined (19 of the test bench's 24 blocks); the 5
that stay pointer calls belong to the 8088, the ISA bus and the board.
`Scheduler::kCgVerifySelect = true` computes the permutation both ways
every cycle and exits on a mismatch; it ran clean over `test_8088`.

Profile of the "big chips inlined into every ordering" row, before the
last two changes (1,393 samples of the clock thread): compiled
orderings about 54% (estimated: the DLL has no symbols, so this is the
unsymbolized remainder), permutation selection about 25%
(`Scheduler::evaluate` 15.4% plus the direction lambdas 9.4%), 8088 about
10%, ISA bus, cards and test keyboard about 8%.

`test_8088`: 43 of 43 on a first run (orderings compiling as it runs) and
on a second run (all 63 orderings loaded from cache). `bench.exe` ran 40 s
and compiled 58 orderings with no errors; its speed was not measured.

Not done yet: the permutation's known bus directions are not passed to the
chips as constants, so direction-dependent logic is not pruned per
ordering; permutation selection itself is still interpreted; the big
chips' rare-path helpers (bus read/write handlers and the like) are plain
inline functions, so the compiler keeps one shared copy of each and pin
indices do not fold inside them.

## Compiled-DAG experiment (2026-12-20)

Question: would generating straight-line code for a DAG pass, with pin
indices as constants, beat the interpreter enough to be worth building?

Method, in a scratch copy of the tree (nothing of it is in the repo):

- Each stateless chip type got an `emit()` that writes its `on_cycle` logic
  as C++ with literal pool indices: 74S00, 74S04, 74S08, 74S10, 74S20,
  74LS02, 74LS30, 74LS32, 74S138, 74S158, 74S244. That covers 24 of the 51
  components in the `bench_8088` plan.
- The scheduler recorded 100,000 consecutive cycles of the benchmark: the
  permutation and the full `levels[]` pool at the start of each pass.
- One function per permutation seen (5) was generated in plan order,
  compiled with the normal flags and linked in.
- Replay: copy a recorded snapshot into `levels[]`, run the 24 glue chips
  either through `on_cycle` as the scheduler does, or through the generated
  function. 2,048 snapshots per set so the data stays in cache.

Results:

- Correctness: after every one of the 100,000 recorded cycles the pool was
  byte-identical between the two paths.
- Time per pass for the 24 glue chips, net of the snapshot copy, two runs:

| Replay set | Interpreted | Compiled | Ratio |
|---|---|---|---|
| One permutation at a time (5 sets) | 44 - 50 ns | 18.6 - 19.1 ns | 2.3x - 2.7x |
| Consecutive cycles in real order | 47 - 53 ns | 24.5 - 25.0 ns | 1.9x - 2.1x |

- The generated function is 685 instructions with 7 conditional branches.

Reading it: real order is the honest row, because the five functions are
reached through an indirect call that changes target as the bus cycle
advances. That saves about 22-28 ns per emulated cycle. A cycle is about
163 ns in this benchmark (6.15 MHz), so the projection is roughly 14-17%,
or about 7.1-7.4 MHz. At the DOS prompt a cycle is about 192 ns, so the
same saving is roughly 11-15% there.

Limits:

- This is the glue in isolation, not the emulator. In the real loop the
  stateful chips run between the gates and compete for the same core
  resources, so the saving may not transfer one for one.
- Only fully stateless chips were converted. Latches and flip-flops (74S373,
  74S175, 74S74, 74S245, U81) and direct calls to the big chips were not,
  so a full implementation has more to gain than this measures.
- `bench_8088` has 51 components; the full board has more.

## How it was measured

- Build: RelWithDebInfo, MSVC 14.44, /arch:AVX2 /GL /Ob3 /LTCG, with the
  4.77 MHz throttle default flipped off in a scratch copy of the tree.
- Profile: 24,621 samples of the clock thread's instruction pointer over
  25 s (suspend thread, read RIP, resume), symbolized from the PDB including
  inlined frames. No admin rights needed, so no ETW.
- Assembly: `dumpbin /disasm` of the same binary.

Limits of this data:

- Sample share is not removable share. The rdtsc debugger check shows 2.6%
  of samples, and removing it was measured earlier as worth 0% (that no
  longer holds with the compiled DAG; see "Looked at and ruled out"). Only
  serialized work pays: dependent load chains, loop-carried dependencies,
  mispredicted branches.
- The window started 30 s after launch and included AUTOEXEC HostFS
  activity, so it is not a pure idle DOS prompt.
- The MHz figure was not read during the run.
- Self time only, no call stacks.

## Where the time goes

| Area | Share of samples |
|---|---|
| Pin reads (signal.h:79) | 13% |
| Pin drives (signal.h:85, :102) | 11% |
| Permutation selection (scheduler.h:308-327 plus direction lambdas) | about 12-15% |
| Dispatch loop (scheduler.h:344-348) | about 4.5% |
| Peripherals: TestKeyboard 1.8, ISA_CMS 1.4, INS8250 1.3, SpeakerDriver 0.6 | about 5% |
| NtWriteFile (logging from the clock thread) | 1.2% |
| About 50 ICs at 0.5-4% each | the rest |

Top ICs by self time: 74S244 4.2%, 74S175 3.7%, 74S00 3.2%, ISA_Bus 3.0%,
74LS02 3.0%, 74S08 (two variants) 2.8% and 2.4%, 8088 BIU 2.6%, CGA 2.2%,
74S158 2.1%, 74S245 2.1%, 8088 EU 2.1%, 8259A 2.0%.

The profile is flat. There is no single hotspot.

## Candidates, best first

### 1. Permutation selection loop (scheduler.h:315-319)

The generated loop body, once per bidir block per cycle:

```asm
mov   rax,[rcx+rbx+8]        ; block
mov   rcx,[rax+0B8h]         ; std::function impl
test  rcx,rcx / je ...       ; empty check
mov   rax,[rcx]              ; vtable
call  qword [rax+10h]        ; direction()
movzx ecx,al
imul  rax,[rdx+rcx*8+...]    ; dir_to_digit[d] * mul
add   r12,rax
mov   [rsp+50h],r12          ; perm stored to the stack
lea   r14,[r14+r14*2]        ; mul *= 3
mov   r8d,[rsp+328h]         ; i reloaded from the stack
inc   r8d
mov   [rsp+328h],r8d         ; i stored back
mov   rcx,[rsi+1A8h]         ; vector begin reloaded
mov   rax,[rsi+1B0h]         ; vector end reloaded
sub / sar / cmp / jl         ; size recomputed
```

Problems:

- The loop counter lives on the stack. Its loop-carried dependency goes
  through store-to-load forwarding (about 5 cycles per iteration, not 1).
- `bidir_refs_.size()` is recomputed every iteration because the compiler
  cannot prove the call leaves the vector alone.
- Three dependent loads (block, std::function impl, vtable) before each call.
- A table load and a multiply per digit. The BidirDir values 1, 2, 4 map to
  digits 0, 1, 2 with `d >> 1`.

Fix: in `resolve()`, build a flat array of
`{ BidirDir (*fn)(void*), void* ctx, uint64_t weight }` with weight = 3^i.
Walk it with a local pointer and a local count, and sum
`(d >> 1) * weight`. The terms are then independent of each other.

Ceiling: the loop lines are about 8% of samples, so a few percent at most.
The lambdas' own work stays.

### 2. Branchy gate logic (74S00, 74S00_U81, 74LS32, 74S10)

`a == High && b == High` compiles to a data-dependent branch per input:

```asm
movsxd rcx,[rax]
cmp    byte [rcx+r9],1
jne    ...                   ; depends on signal a
movsxd rcx,[rax+4]
cmp    byte [rcx+r9],1
jne    ...                   ; depends on signal b
```

These branch on live signal values, so they mispredict when the signals
toggle. This is the same shape as the 8259A edge loop that paid off when
made branchless. 74S00 is 26 instructions yet 3.2% of samples.

Fix: non-short-circuit logic, e.g.
`bool both = (a == Level::High) & (b == Level::High);`, in
ic_74s00.cpp:65, ic_74s00_u81.cpp:61/78/104, ic_74ls32.cpp:65 and
ic_74s10.cpp:64. The 74LS02 and 74S08 are already branchless.

The 74S138 has the same pattern on its three enables (ic_74s138.h:108-110).
Decoder enables are likely more predictable, so it is a weaker candidate.

### 3. Info-level logging on the clock thread

HostFS and the ISA test card log every command at info level from inside the
cycle (about 6,900 lines in this run). NtWriteFile was 1.2% of samples when
writing to a file; a console is slower. Drop those to debug level. This only
helps while HostFS is active.

### 4. Block access for the 74S244

`IC_74S244::on_cycle` does 8 separate read/drive pairs, each
index load + level load + index load + store. If each group's four inputs
and four outputs sat in contiguous pool slots, a group would be one 4-byte
load, one SWAR op and one 4-byte store, as `PinBlock` already does for the
74S08 and 74S245. Not yet checked: whether the nets can be allocated
contiguously, since a net has one slot and may be shared with other chips.
The same question applies to the 74S373 and 74S175.

## Looked at and ruled out

- **Pin::level / Pin::drive.** A read is `mov eax,[this+off]` then
  `movsx reg,byte [rax+levels]`. A drive is the index load plus one byte
  store. No calls, checks or branches. With wiring resolved at runtime the
  index load cannot go away, so the per-access cost is already minimal. The
  24% is volume: a few hundred accesses per cycle. Only fewer accesses help
  (candidate 4).
- **Dispatch loop.** Load component, load vtable, indirect call, increment,
  compare. Nothing to remove.
- **SpeakerDriver ring.** 0.6% of samples. The push is plain loads and
  stores; the only locked instruction is on the ring-full path. The idea of
  batching the write index is not worth doing.
- **ISA_CMS.** About 17 instructions on the common path. The divide by
  OSC_HZ is compiled to a multiply. `tick_sample` runs only when a sample is
  due.
- **INS8250 / ISA_RAM / TestKeyboard.** Each already has an idle early-out
  near the top of its per-cycle function.
- **74LS02, 74S08, 74S04, 74S175.** Straight-line code. The 74S175's only
  branches are on its clock edge.
- **rdtsc debugger check.** Measured earlier as free, on the interpreted
  scheduler. Re-measured 2026-12-20 on the compiled DAG: checking every 256
  cycles instead of every cycle took `bench_8088` from 8.27 - 8.35 MHz (5
  runs) to 8.54 - 8.65 MHz (5 runs), about +3.3%. The two sets were run
  back to back, not interleaved. The every-256 check is now in
  `Scheduler::evaluate`.
