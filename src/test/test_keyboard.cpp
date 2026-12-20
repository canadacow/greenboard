#include "test_keyboard.h"
#include <spdlog/spdlog.h>

namespace bench {

const uint8_t TestKeyboard::ascii_to_make_[128] = {
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,
    0x39,0x02,0x28,0x04,0x05,0x06,0x08,0x28,0x0A,0x0B,0x09,0x0D,0x33,0x0C,0x34,0x35,
    0x0B,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x27,0x27,0x33,0x0D,0x34,0x35,
    0x03,0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,0x31,0x18,
    0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C,0x1A,0x2B,0x1B,0x07,0x0C,
    0x29,0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,0x31,0x18,
    0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C,0x1A,0x2B,0x1B,0x29,0x00,
};

const bool TestKeyboard::ascii_needs_shift_[128] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,1,1,1,1,1,1,0,1,1,1,1,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,1,0,1,0,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,0,0,0,1,1,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,
};

TestKeyboard::TestKeyboard()
    : CallbackComponent("TestKBD") {
    set_description("Keyboard");
}

void TestKeyboard::connect(Signal* pa[8], Signal& irq1, Signal& pb6,
                           Signal& pb7, Signal& ready, Signal& ack) {
    for (int i = 0; i < 8; ++i) {
        pins_.pa[i] = pa[i]->pin();
        declare_output(pins_.pa[i]);
    }
    pins_.irq1 = irq1.pin();
    declare_output(pins_.irq1);

    pb6.connect(this);
    pins_.pb6 = pb6.pin();
    declare_input(pins_.pb6);

    pb7.connect(this);
    pins_.pb7 = pb7.pin();
    declare_input(pins_.pb7);

    ready.connect(this);
    pins_.ready = ready.pin();
    declare_input(pins_.ready);

    ack.connect(this);
    pins_.ack = ack.pin();
    declare_input(pins_.ack);
}

void TestKeyboard::on_power_on() {
    queue_.clear();
    queue_pos_ = 0;
    armed_ = false;
    // Don't drive PA pins on power-on -- leave them for DIP switches.
    // We only start driving PA (Low = idle) after being armed.
    waiting_ack_ = false;
    deliver_pending_ = false;
    pb6_low_cycles_ = 0;
    reset_delay_ = 0;
    ready_prev_ = Level::HiZ;
    ack_prev_ = Level::HiZ;
    // 8255 reset tri-states all ports (input mode); the line floats
    // High at its TTL loads until the BIOS programs Port B.
    pb6_prev_ = Level::HiZ;
    pb7_prev_ = Level::HiZ;
    pa_driven_ = 0;
    pins_.irq1.drive(Level::Low);
}

void TestKeyboard::enqueue(uint8_t scancode) {
    queue_.push_back(scancode);
}

void TestKeyboard::enqueue_string(const char* text) {
    for (const char* p = text; *p; ++p) {
        uint8_t ch = static_cast<uint8_t>(*p);
        if (ch >= 128) continue;
        uint8_t make = ascii_to_make_[ch];
        if (!make) continue;
        bool shift = ascii_needs_shift_[ch];
        if (shift) enqueue(0x2A);
        enqueue(make);
        enqueue(make | 0x80);
        if (shift) enqueue(0xAA);
    }
}

// on_cycle / eval are defined inline in the header (compiled DAG code
// inlines eval). The helpers below are the virtual, out-of-line paths it
// reaches.

void TestKeyboard::queue_reset_response() {
    queue_.insert(queue_.begin() + static_cast<ptrdiff_t>(queue_pos_), 0xAA);
}

void TestKeyboard::handle_ack(const char* source) {
    release_scancode();
    pins_.irq1.drive(Level::Low);
    waiting_ack_ = false;
    deliver_pending_ = true;  // deliver next cycle so PIC sees Low->High edge
}

void TestKeyboard::deliver_next() {
    if (queue_pos_ >= queue_.size()) {
        return;
    }
    uint8_t sc = queue_[queue_pos_++];
    drive_scancode(sc);
    pins_.irq1.drive(Level::High);
    waiting_ack_ = true;
}

void TestKeyboard::drive_scancode(uint8_t sc) {
    pa_driven_ = sc;
}

void TestKeyboard::release_scancode() {
    pa_driven_ = 0x00;
}

void TestKeyboard::inject_key(uint8_t scancode) {
    int h = inject_head_.load(std::memory_order_relaxed);
    int next = (h + 1) % INJECT_RING;
    if (next == inject_tail_.load(std::memory_order_acquire)) return; // full
    inject_ring_[h] = scancode;
    inject_head_.store(next, std::memory_order_release);
}

// VK_ (Windows virtual key) -> XT make code. 0 = unmapped.
uint8_t TestKeyboard::vk_to_xt(int vk) {
    static uint8_t map[256] = {};
    static bool init = false;
    if (!init) {
        init = true;
        // 0x08=BS, 0x09=TAB, 0x0D=ENTER
        map[0x08]=0x0E; map[0x09]=0x0F; map[0x0D]=0x1C;
        // 0x10=SHIFT, 0x11=CTRL, 0x12=ALT, 0x14=CAPS, 0x1B=ESC
        map[0x10]=0x2A; map[0x11]=0x1D; map[0x12]=0x38; map[0x14]=0x3A; map[0x1B]=0x01;
        // 0x20=SPACE, 0x21-0x28=PGUP..DOWN arrows
        map[0x20]=0x39; map[0x21]=0x49; map[0x22]=0x51; map[0x23]=0x4F;
        map[0x24]=0x47; map[0x25]=0x4B; map[0x26]=0x48; map[0x27]=0x4D; map[0x28]=0x50;
        map[0x2D]=0x52; map[0x2E]=0x53; // INS, DEL
        // 0-9
        map[0x30]=0x0B; map[0x31]=0x02; map[0x32]=0x03; map[0x33]=0x04; map[0x34]=0x05;
        map[0x35]=0x06; map[0x36]=0x07; map[0x37]=0x08; map[0x38]=0x09; map[0x39]=0x0A;
        // A-Z
        map[0x41]=0x1E; map[0x42]=0x30; map[0x43]=0x2E; map[0x44]=0x20; map[0x45]=0x12;
        map[0x46]=0x21; map[0x47]=0x22; map[0x48]=0x23; map[0x49]=0x17; map[0x4A]=0x24;
        map[0x4B]=0x25; map[0x4C]=0x26; map[0x4D]=0x32; map[0x4E]=0x31; map[0x4F]=0x18;
        map[0x50]=0x19; map[0x51]=0x10; map[0x52]=0x13; map[0x53]=0x1F; map[0x54]=0x14;
        map[0x55]=0x16; map[0x56]=0x2F; map[0x57]=0x11; map[0x58]=0x2D; map[0x59]=0x15;
        map[0x5A]=0x2C;
        // Numpad
        map[0x60]=0x52; map[0x61]=0x4F; map[0x62]=0x50; map[0x63]=0x51; map[0x64]=0x4B;
        map[0x65]=0x4C; map[0x66]=0x4D; map[0x67]=0x47; map[0x68]=0x48; map[0x69]=0x49;
        map[0x6A]=0x37; map[0x6B]=0x4E; map[0x6D]=0x4A; map[0x6E]=0x53;
        // F1-F10
        map[0x70]=0x3B; map[0x71]=0x3C; map[0x72]=0x3D; map[0x73]=0x3E; map[0x74]=0x3F;
        map[0x75]=0x40; map[0x76]=0x41; map[0x77]=0x42; map[0x78]=0x43; map[0x79]=0x44;
        // F11/F12: absent from the 83-key XT keyboard, but the extended
        // set assigns these codes and software that wants them accepts them.
        map[0x7A]=0x57; map[0x7B]=0x58;
        // NUMLOCK, SCROLLLOCK
        map[0x90]=0x45; map[0x91]=0x46;
        // OEM keys
        map[0xBA]=0x27; // ;
        map[0xBB]=0x0D; // =
        map[0xBC]=0x33; // ,
        map[0xBD]=0x0C; // -
        map[0xBE]=0x34; // .
        map[0xBF]=0x35; // /
        map[0xC0]=0x29; // `
        map[0xDB]=0x1A; // [
        map[0xDC]=0x2B; // backslash
        map[0xDD]=0x1B; // ]
        map[0xDE]=0x28; // '
    }
    return (vk >= 0 && vk < 256) ? map[vk] : 0;
}

} // namespace bench
