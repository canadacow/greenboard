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

namespace bench {

class PCSpeaker;

class SpeakerDriver final : public CallbackComponent {
    friend class Scheduler;  // direct-dispatch (qualified on_cycle)
public:
    SpeakerDriver();

    void connect(Signal& spkr_mix_signal, PCSpeaker* speaker);

protected:
    void on_cycle(Fiber caller) override;

private:
    Pin        pin_spkr_mix_;
    PCSpeaker* speaker_ = nullptr;
};

} // namespace bench
