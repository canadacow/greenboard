#include "ic/ic_dip_switch.h"

namespace bench {

IC_DipSwitch::IC_DipSwitch(const char* name, int positions)
    : CallbackComponent(name)
    , count_(positions > 8 ? 8 : positions)
{
    set_description("DIP Switch");
}

void IC_DipSwitch::connect_position(int pos, Signal& signal) {
    signal.connect(this);
    pins_.pos[pos] = signal.pin();
    declare_output(pins_.pos[pos]);
}

void IC_DipSwitch::set(int pos, bool on) {
    on_[pos] = on;
}

bool IC_DipSwitch::get(int pos) const {
    return on_[pos];
}

void IC_DipSwitch::set_value(uint8_t val) {
    for (int i = 0; i < count_; ++i)
        on_[i] = !((val >> i) & 1);   // bit=1 means OFF (High), ON=Low
}

uint8_t IC_DipSwitch::value() const {
    uint8_t v = 0;
    for (int i = 0; i < count_; ++i)
        if (!on_[i]) v |= (1 << i);   // OFF = High = bit set
    return v;
}

void IC_DipSwitch::on_power_on() {
    drive_all();
}

void IC_DipSwitch::on_power_off() {
    for (int i = 0; i < count_; ++i)
        pins_.pos[i].drive(Level::HiZ);
}

void IC_DipSwitch::drive_all() {
    for (int i = 0; i < count_; ++i)
        pins_.pos[i].drive(on_[i] ? Level::Low : Level::High);
}

} // namespace bench
