#pragma once
// Board-level speaker driver -- pushes raw digital state to PCSpeaker ring.
//
// BRD-verified signal chain (5150 rev 1):
//   U63 gate 4 (74S38 OC NAND): NAND(SPKR_DATA, T/C_2_OUT) = N-000325
//     -> RN3 (4.7K pull-up) -> U99 (inverter) -> U95 (75477 Darlington) -> speaker
//
// Net effect: speaker driven when U63 output is Low
//   (i.e., both SPKR_DATA and T/C_2_OUT are High).
//
// This component reads the digital signal and pushes 0/1 to the ring buffer
// every system CLK cycle.  All analog modeling (coil lowpass, etc.) is done
// in the audio thread.

#include "core/callback_component.h"
#include "core/signal.h"
#include "audio/pc_speaker.h"

namespace bench {

class SpeakerDriver final : public CallbackComponent {
    friend class Scheduler;  // direct-dispatch (qualified on_cycle)
public:
    SpeakerDriver();

    void connect(Signal& spkr_mix_signal, PCSpeaker* speaker);

    struct Pins {
        Pin spkr_mix;
    };

    // The component's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& p) {
        // U63 OC NAND output: Low when both SPKR_DATA and T/C_2_OUT are High.
        // After U99 inverter + U95 NAND (S=+5V): speaker driven when U63 is Low.
        uint8_t driven = (p.spkr_mix.level() == Level::Low) ? 1 : 0;
        speaker_->push(driven);
    }

protected:
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }

private:
    Pins       pins_{};
    PCSpeaker* speaker_ = nullptr;

    BENCH_CG_PINS(false)
};

} // namespace bench
