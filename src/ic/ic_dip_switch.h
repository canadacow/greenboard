#pragma once
#include "core/callback_component.h"
#include "core/signal.h"
#include <cstdint>
#include <string>

namespace bench {

// DIP switch block (e.g. SW1: 8 positions on the 5150).
// Each switch position drives a signal Low (closed/ON) or High (open/OFF, pull-up).
// Participates in the DAG as a CallbackComponent -- drives every cycle.
class IC_DipSwitch : public CallbackComponent {
public:
    IC_DipSwitch(const char* name, int positions);

    // Wire switch position (0-based) to a signal. Declares output.
    void connect_position(int pos, Signal& signal);

    // Set a switch: true = ON (closed, Low), false = OFF (open, pulled High).
    void set(int pos, bool on);
    bool get(int pos) const;

    // Configure from SW1Config-style value byte (bit=1 means OFF/High).
    void set_value(uint8_t val);
    uint8_t value() const;

protected:
    void on_cycle(Fiber /*caller*/) override { eval(pins_); }
    void on_power_on() override;
    void on_power_off() override;

public:
    struct Pins { Pin pos[8]; };

    // The chip's logic. The interpreter passes pins_; compiled DAG code
    // passes a constexpr copy so the pin indices fold to literals.
    __forceinline void eval(const Pins& /*p*/) {
        //drive_all();
    }

private:
    void drive_all();

    Pins pins_{};
    bool on_[8] = {};   // per position: true = closed = Low
    int count_;

    BENCH_CG_PINS(false)
};

} // namespace bench
