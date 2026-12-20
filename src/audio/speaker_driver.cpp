#include "audio/speaker_driver.h"
#include "audio/pc_speaker.h"

namespace bench {

SpeakerDriver::SpeakerDriver() : CallbackComponent("SpeakerDriver") {
    set_description("Speaker digital tap");
}

void SpeakerDriver::connect(Signal& spkr_mix_signal, PCSpeaker* speaker) {
    pin_spkr_mix_ = spkr_mix_signal.pin();
    spkr_mix_signal.connect(this);
    declare_input(pin_spkr_mix_);
    speaker_ = speaker;
}

void SpeakerDriver::on_cycle(Fiber /*caller*/) {
    // U63 OC NAND output: Low when both SPKR_DATA and T/C_2_OUT are High.
    // After U99 inverter + U95 NAND (S=+5V): speaker driven when U63 is Low.
    uint8_t driven = (pin_spkr_mix_.level() == Level::Low) ? 1 : 0;
    speaker_->push(driven);
}

} // namespace bench
