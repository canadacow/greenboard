#pragma once
#include "core/callback_component.h"
#include "core/signal.h"
#include <vector>
#include <cstdint>
#include <atomic>

namespace bench {

// Keyboard simulator for the IBM PC 5150 test bench.
//
// Bypasses U24 (74S322 shift register) -- drives PA0-PA7 directly
// with queued scancodes and asserts IRQ1 on the PIC.
//
// ACK via two independent paths (either triggers next scancode):
//   1. PB7 (real hardware): PPI Port B bit 7 toggle from IRQ handler
//   2. kbd_ack (test failsafe): testcard port 0xFD write from IRQ handler
//
// Armed by kbd_ready signal (testcard port 0xFC write).
class TestKeyboard : public CallbackComponent {
public:
    TestKeyboard();

    void connect(Signal* pa[8], Signal& irq1, Signal& pb6, Signal& pb7,
                 Signal& ready, Signal& ack);

    // Virtual: defined in the .cpp (touches std::vector) and reached from
    // the inline eval() below, which compiled DAG code calls from a DLL
    // that does not link the .cpp.
    virtual void enqueue(uint8_t scancode);
    void enqueue_string(const char* text);

    // Live key injection from the UI thread.
    // Thread-safe: writes to an atomic ring consumed by on_cycle.
    void inject_key(uint8_t scancode);
    static uint8_t vk_to_xt(int vk);  // Windows VK_ -> XT make code (0 = unmapped)

    struct Pins {
        Pin pa[8];
        Pin irq1;
        Pin pb6;       // KBD CLK inhibit (PPI Port B bit 6)
        Pin pb7;       // real hardware ACK (PPI Port B bit 7)
        Pin ready;     // testcard port 0xFC
        Pin ack;       // testcard port 0xFD (failsafe ACK)
    };

    // The keyboard's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // Drain injected keys from UI thread into the queue.
        {
            int t = inject_tail_.load(std::memory_order_relaxed);
            int h = inject_head_.load(std::memory_order_acquire);
            bool had_keys = (t != h);
            while (t != h) {
                enqueue(inject_ring_[t]);
                t = (t + 1) % INJECT_RING;
            }
            inject_tail_.store(t, std::memory_order_release);
            // Live keys auto-arm the keyboard and trigger immediate delivery.
            // Clear waiting_ack if stuck -- the BIOS may have skipped the ack
            // (e.g. 301 error path) and we need to keep delivering.
            // Drive IRQ1 Low this cycle; deliver_pending_ fires NEXT cycle
            // so the PIC sees a clean Low->High edge.
            if (had_keys) {
                if (waiting_ack_) {
                    waiting_ack_ = false;
                }
                p.irq1.drive(Level::Low);  // Low this cycle
                armed_ = true;
                deliver_pending_ = true;      // High next cycle (deliver_next)
                // Skip deliver_pending_ processing below -- must wait one cycle
                ready_prev_ = p.ready.level();
                ack_prev_ = p.ack.level();
                pb6_prev_ = p.pb6.level();
                pb7_prev_ = p.pb7.level();
                return;
            }
        }

        Level ready_cur = p.ready.level();
        Level ack_cur = p.ack.level();
        Level pb6_cur = p.pb6.level();
        Level pb7_cur = p.pb7.level();

        // Keyboard reset protocol via PB6 (KBD CLK inhibit): the clock line
        // held Low for >= ~20ms is a reset request; on release the keyboard
        // runs its self-test and sends 0xAA. The DURATION is what a real
        // keyboard keys on -- the 8255 mode-set during BIOS init clears
        // Port B (a microseconds-long Low blip on PB6) and real keyboards
        // ignore it. After 8255 reset the ports are tri-stated (input
        // mode, per the datasheet) and the line floats High at its TTL
        // loads, so anything other than a driven Low counts as High.
        if (pb6_cur == Level::Low) {
            if (pb6_low_cycles_ < RESET_HOLD_CYCLES)
                ++pb6_low_cycles_;
        } else {
            if (pb6_low_cycles_ >= RESET_HOLD_CYCLES && pb6_prev_ == Level::Low) {
                queue_reset_response();
                armed_ = true;
                // Basic Assurance Test: the real 83-key keyboard self-tests
                // for 150-500 ms after the clock is released before it
                // transmits 0xAA. Model the fast end. POST's stuck-key
                // check reads Port A shortly after enabling the interface
                // and must see 0 -- only the keyboard-interrupt test that
                // deliberately waits sees the AA.
                reset_delay_ = 716000;   // ~150 ms at 4.77 MHz
            }
            pb6_low_cycles_ = 0;
        }

        // Countdown for delayed reset delivery.
        if (reset_delay_ > 0) {
            if (--reset_delay_ == 0) {
                deliver_pending_ = true;
                armed_ = true;
            }
        }

        // Wait for test program to arm us (non-reset path).
        if (!armed_) {
            if (ready_cur == Level::High && ready_prev_ != Level::High) {
                armed_ = true;
                deliver_next();
            }
            ready_prev_ = ready_cur;
            ack_prev_ = ack_cur;
            pb6_prev_ = pb6_cur;
            pb7_prev_ = pb7_cur;
            return;
        }

        // Deferred delivery: IRQ1 was lowered last cycle, now raise with new scancode.
        // This ensures the PIC sees a clean Low->High edge.
        // While PB7 is High (U24 CLEAR asserted) the interface is held
        // cleared -- no scancode can latch, so delivery waits until the
        // BIOS re-enables the interface. On real hardware the self-test
        // 0xAA arrives hundreds of ms after clock release, long after the
        // BIOS has dropped PB7; delivering into an asserted CLEAR would
        // raise IRQ1 with PA already zeroed.
        if (deliver_pending_ && pb7_cur != Level::High) {
            deliver_pending_ = false;
            deliver_next();
        }

        // PB7 High = U24 CLEAR: zero the shift register outputs.
        // This does NOT advance the queue -- it just clears PA like real hardware.
        if (pb7_cur == Level::High)
            pa_driven_ = 0;

        // ACK: port 0xFD write from IRQ handler.
        if (ack_cur == Level::High && ack_prev_ != Level::High && waiting_ack_) {
            handle_ack("0xFD");
            p.ack.drive(Level::Low);
        }

        // Re-drive PA every cycle (like real U24 shift register holds its outputs).
        for (int i = 0; i < 8; ++i)
            p.pa[i].drive((pa_driven_ >> i) & 1 ? Level::High : Level::Low);

        ready_prev_ = ready_cur;
        ack_prev_ = ack_cur;
        pb6_prev_ = pb6_cur;
        pb7_prev_ = pb7_cur;
    }

protected:
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }
    void on_power_on() override;

private:
    void drive_scancode(uint8_t sc);
    void release_scancode();
    // Virtual: defined in the .cpp, reached from the inline eval(). They
    // use pins_ (the same pins eval's `p` names).
    virtual void deliver_next();
    virtual void handle_ack(const char* source);
    // Self-test 0xAA inserted at the head of the pending queue (PB6 reset).
    virtual void queue_reset_response();

    Pins pins_{};

    std::vector<uint8_t> queue_;
    size_t queue_pos_ = 0;
    bool armed_ = false;
    bool waiting_ack_ = false;
    bool deliver_pending_ = false;  // deliver next scancode on next cycle
    // Cycles PB6 (KBD CLK inhibit) has been held Low. A real keyboard
    // treats the clock held low >= ~20ms as a reset request; shorter
    // inhibits (the 8255 mode-set blip during BIOS init) are ignored.
    uint32_t pb6_low_cycles_ = 0;
    // ~4ms at 4.77 MHz CLK: orders of magnitude above the BIOS init
    // blip (a few instructions), safely below any deliberate ms-scale
    // reset hold (real hardware wants ~20ms).
    static constexpr uint32_t RESET_HOLD_CYCLES = 20000;
    int  reset_delay_ = 0;          // cycles to wait before delivering 0xAA
    Level ready_prev_ = Level::HiZ;
    Level ack_prev_ = Level::HiZ;
    Level pb6_prev_ = Level::HiZ;
    Level pb7_prev_ = Level::HiZ;
    uint8_t pa_driven_ = 0;           // current PA value (re-driven every cycle like U24)

    // Live key injection ring buffer (UI thread -> sim thread)
    static constexpr int INJECT_RING = 64;
    uint8_t inject_ring_[INJECT_RING] = {};
    std::atomic<int> inject_head_{0};
    std::atomic<int> inject_tail_{0};

    static const uint8_t ascii_to_make_[128];
    static const bool    ascii_needs_shift_[128];

    BENCH_CG_PINS(false)
};

} // namespace bench
