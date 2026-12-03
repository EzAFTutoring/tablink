// TabLink host: turns tablet pen / touch / mouse events into real Windows input.
#pragma once
#include "util.h"
#include <map>

// Wire format sent by the tablet page (little endian, 32 bytes):
//   u8 kind=10, u8 pointer (0 mouse, 1 touch, 2 pen), u8 action (0 down, 1 move, 2 up, 3 leave/cancel),
//   u8 buttons (bit0 contact/left, bit1 pen barrel/right, bit2 middle, bit5 eraser),
//   u32 id, f32 x, f32 y (0..1 across the streamed screen), f32 pressure (0..1),
//   f32 tiltX, f32 tiltY (degrees, -90..90), f32 twist (degrees, 0..359)
struct InputEvent {
    uint8_t pointer, action, buttons;
    uint32_t id;
    float x, y, pressure, tilt_x, tilt_y, twist;
};
bool parse_input(const uint8_t* p, size_t n, InputEvent& e);

class Injector {
public:
    ~Injector();
    void init(RECT monitor_rect);
    void handle(const InputEvent& e);

private:
    POINT to_screen(float x, float y) const;
    void pen(const InputEvent& e);
    void touch(const InputEvent& e);
    void mouse(const InputEvent& e);
    void report(const char* what);

    RECT rect_{};
    HSYNTHETICPOINTERDEVICE pen_dev_ = nullptr;
    HSYNTHETICPOINTERDEVICE touch_dev_ = nullptr;
    enum PenState { Out, Hover, Contact } pen_state_ = Out;
    POINT pen_last_{};

    struct Finger { uint32_t slot; POINT pt; };
    std::map<uint32_t, Finger> touches_;   // keyed by tablet pointer id
    uint8_t mouse_buttons_ = 0;
    int64_t last_error_log_ = 0;
};
