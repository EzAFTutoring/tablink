#include "input.h"
#include <algorithm>
#include <cmath>
#include <cstring>

bool parse_input(const uint8_t* p, size_t n, InputEvent& e) {
    if (n < 32 || p[0] != 10) return false;
    e.pointer = p[1];
    e.action = p[2];
    e.buttons = p[3];
    memcpy(&e.id, p + 4, 4);
    float f[6];
    memcpy(f, p + 8, 24);
    for (float& v : f)
        if (!std::isfinite(v)) v = 0;
    e.x = std::clamp(f[0], 0.f, 1.f);
    e.y = std::clamp(f[1], 0.f, 1.f);
    e.pressure = std::clamp(f[2], 0.f, 1.f);
    e.tilt_x = std::clamp(f[3], -90.f, 90.f);
    e.tilt_y = std::clamp(f[4], -90.f, 90.f);
    e.twist = std::clamp(f[5], 0.f, 359.f);
    return true;
}

Injector::~Injector() {
    if (pen_dev_) DestroySyntheticPointerDevice(pen_dev_);
    if (touch_dev_) DestroySyntheticPointerDevice(touch_dev_);
}

void Injector::init(RECT r) {
    rect_ = r;
    pen_dev_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    if (!pen_dev_) logf("Pen input unavailable (error %lu)", GetLastError());
    touch_dev_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    if (!touch_dev_) logf("Touch input unavailable (error %lu)", GetLastError());
}

POINT Injector::to_screen(float x, float y) const {
    int w = rect_.right - rect_.left, h = rect_.bottom - rect_.top;
    POINT p;
    p.x = rect_.left + std::min(w - 1, (int)std::lround(x * (w - 1)));
    p.y = rect_.top + std::min(h - 1, (int)std::lround(y * (h - 1)));
    return p;
}

void Injector::report(const char* what) {
    int64_t t = now_us();
    if (t - last_error_log_ > 2000000) {
        last_error_log_ = t;
        logf("%s injection failed (error %lu)", what, GetLastError());
    }
}

void Injector::handle(const InputEvent& e) {
    if (e.pointer == 2) pen(e);
    else if (e.pointer == 1) touch(e);
    else mouse(e);
}

// ------------------------------------------------------------------ pen

void Injector::pen(const InputEvent& e) {
    if (!pen_dev_) return;
    auto send = [&](POINTER_FLAGS flags, POINT pt, bool with_pressure) -> bool {
        POINTER_TYPE_INFO info{};
        info.type = PT_PEN;
        POINTER_PEN_INFO& pi = info.penInfo;
        pi.pointerInfo.pointerType = PT_PEN;
        pi.pointerInfo.pointerId = 0;
        pi.pointerInfo.ptPixelLocation = pt;
        pi.pointerInfo.pointerFlags = flags | POINTER_FLAG_PRIMARY;
        pi.penMask = PEN_MASK_PRESSURE | PEN_MASK_ROTATION | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
        float pr = std::isfinite(e.pressure) ? e.pressure : 0.f;
        pi.pressure = with_pressure ? (UINT32)std::lround(std::min(1.f, std::max(pr, 0.01f)) * 1024.f) : 0;
        float tw = std::isfinite(e.twist) ? e.twist : 0.f;
        tw = std::fmod(tw, 360.f); if (tw < 0) tw += 360.f;
        pi.rotation = (UINT32)std::min(359.f, tw);
        auto clampt = [](float v) { return std::isfinite(v) ? (INT32)std::lround(std::max(-90.f, std::min(90.f, v))) : 0; };
        pi.tiltX = clampt(e.tilt_x);
        pi.tiltY = clampt(e.tilt_y);
        if (e.buttons & 0x02) pi.penFlags |= PEN_FLAG_BARREL;
        if (e.buttons & 0x20) pi.penFlags |= PEN_FLAG_ERASER | PEN_FLAG_INVERTED;
        if (!InjectSyntheticPointerInput(pen_dev_, &info, 1)) {
            report("Pen");
            pen_state_ = Out;  // restart the sequence with a NEW event next time
            return false;
        }
        return true;
    };

    POINT pt = to_screen(e.x, e.y);
    bool contact = (e.action == 0 || e.action == 1) && (e.buttons & 0x21);

    if (e.action == 3) {  // pen left the screen
        if (pen_state_ == Contact) send(POINTER_FLAG_UP | POINTER_FLAG_INRANGE, pen_last_, false);
        if (pen_state_ != Out) send(POINTER_FLAG_UPDATE, pen_last_, false);
        pen_state_ = Out;
        return;
    }
    if (pen_state_ == Out) {  // entering hover range
        if (!send(POINTER_FLAG_NEW | POINTER_FLAG_INRANGE, pt, false)) return;
        pen_state_ = Hover;
    }
    if (contact) {
        if (pen_state_ == Hover) {
            send(POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_FIRSTBUTTON, pt, true);
            pen_state_ = Contact;
        } else {
            send(POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_FIRSTBUTTON, pt, true);
        }
    } else {
        if (pen_state_ == Contact) {
            send(POINTER_FLAG_UP | POINTER_FLAG_INRANGE, pt, false);
            pen_state_ = Hover;
        } else {
            send(POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE, pt, false);
        }
    }
    pen_last_ = pt;
}

// ------------------------------------------------------------------ touch

void Injector::touch(const InputEvent& e) {
    if (!touch_dev_) return;
    POINT pt = to_screen(e.x, e.y);
    auto it = touches_.find(e.id);

    if (e.action == 0) {
        if (it != touches_.end()) return;
        if (touches_.size() >= 10) return;
        uint32_t slot = 0;
        for (;; ++slot) {
            bool used = false;
            for (auto& kv : touches_) used |= kv.second.slot == slot;
            if (!used) break;
        }
        it = touches_.emplace(e.id, Finger{slot, pt}).first;
    } else if (it == touches_.end()) {
        return;
    }

    // Windows wants every active finger in each injection call.
    std::vector<POINTER_TYPE_INFO> frame;
    for (auto& kv : touches_) {
        POINTER_TYPE_INFO info{};
        info.type = PT_TOUCH;
        POINTER_TOUCH_INFO& ti = info.touchInfo;
        ti.pointerInfo.pointerType = PT_TOUCH;
        ti.pointerInfo.pointerId = kv.second.slot;
        POINTER_FLAGS f = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        if (kv.first == e.id) {
            kv.second.pt = pt;
            if (e.action == 0) f = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
            else if (e.action == 2) f = POINTER_FLAG_UP;
            else if (e.action == 3) f = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
        }
        if (kv.second.slot == 0) f |= POINTER_FLAG_PRIMARY;
        ti.pointerInfo.pointerFlags = f;
        ti.pointerInfo.ptPixelLocation = kv.second.pt;
        ti.touchFlags = TOUCH_FLAG_NONE;
        ti.touchMask = TOUCH_MASK_CONTACTAREA;
        ti.rcContact = {kv.second.pt.x - 2, kv.second.pt.y - 2, kv.second.pt.x + 2, kv.second.pt.y + 2};
        frame.push_back(info);
    }
    if (!InjectSyntheticPointerInput(touch_dev_, frame.data(), (UINT32)frame.size())) report("Touch");
    if (e.action == 2 || e.action == 3) touches_.erase(e.id);
}

// ------------------------------------------------------------------ mouse

void Injector::mouse(const InputEvent& e) {
    POINT pt = to_screen(e.x, e.y);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in[4]{};
    int n = 0;
    in[n].type = INPUT_MOUSE;
    in[n].mi.dx = (LONG)(((double)(pt.x - vx) * 65535.0) / std::max(1, vw - 1));
    in[n].mi.dy = (LONG)(((double)(pt.y - vy) * 65535.0) / std::max(1, vh - 1));
    in[n].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    ++n;
    uint8_t now = (e.action == 2 || e.action == 3) ? 0 : (e.buttons & 0x07);
    uint8_t changed = now ^ mouse_buttons_;
    const DWORD downs[3] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN};
    const DWORD ups[3] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP};
    for (int b = 0; b < 3; ++b) {
        if (!(changed & (1 << b))) continue;
        in[n].type = INPUT_MOUSE;
        in[n].mi.dwFlags = (now & (1 << b)) ? downs[b] : ups[b];
        ++n;
    }
    mouse_buttons_ = now;
    SendInput(n, in, sizeof(INPUT));
}
