#include "audio/speaker_driver.h"
#include "audio/pc_speaker.h"

namespace bench {

SpeakerDriver::SpeakerDriver() : CallbackComponent("SpeakerDriver") {
    set_description("Speaker digital tap");
}

void SpeakerDriver::connect(Signal& spkr_mix_signal, PCSpeaker* speaker) {
    pins_.spkr_mix = spkr_mix_signal.pin();
    spkr_mix_signal.connect(this);
    declare_input(pins_.spkr_mix);
    speaker_ = speaker;
}

// on_cycle logic (eval) lives in the header so compiled DAG code can inline it.

} // namespace bench
