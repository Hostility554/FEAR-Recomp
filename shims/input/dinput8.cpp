// DirectInput 8 for the system keyboard and mouse, on SDL3. Game controllers
// are not enumerated: the game reads pads through XInput.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../guest_com.h"
#include "di_format.h"

namespace shim { unsigned controller_relative(float&,float&,int&); unsigned controller_relative_read(float&,float&,int&,bool); void merge_controller_keys(uint32_t, uint32_t); }
using namespace shim;

namespace {

constexpr uint32_t DI_OK = 0, DI_NOEFFECT = 1, DIERR_UNSUPPORTED = 0x80004001, DIERR_INVALIDPARAM = 0x80070057,
                   DIERR_DEVICENOTREG = 0x80040154;
constexpr uint32_t DI8DEVCLASS_ALL = 0, DI8DEVCLASS_POINTER = 2, DI8DEVCLASS_KEYBOARD = 3;
constexpr uint32_t DI8DEVTYPE_MOUSE = 0x12, DI8DEVTYPE_KEYBOARD = 0x13;

// GUID_SysMouse / GUID_SysKeyboard differ only in the first dword.
constexpr uint32_t kSysMouse = 0x6F1D2B60, kSysKeyboard = 0x6F1D2B61;
const uint8_t kSysGuidTail[12] = {0xA0, 0xD5, 0xCF, 0x11, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};

enum class DevKind { Keyboard, Mouse };
struct Device {
    DevKind kind;
    uint32_t data_size = 0;
    std::vector<int64_t> at;  // per device_objects() entry: offset in the SetDataFormat buffer, -1 = absent
};
std::mutex g_mu;
std::unordered_map<uint32_t, Device> g_devices;  // guest object -> state

void write_guid(uint32_t dst, uint32_t first) {
    wr32(dst, first);
    std::memcpy(rt::host_ptr(dst + 4), kSysGuidTail, 12);
}

// DIDEVICEINSTANCEA (580 bytes).
void fill_instance(uint32_t d, DevKind k) {
    std::memset(rt::host_ptr(d + 4), 0, 576);
    const uint32_t g = k == DevKind::Keyboard ? kSysKeyboard : kSysMouse;
    write_guid(d + 4, g);
    write_guid(d + 20, g);
    wr32(d + 36, k == DevKind::Keyboard ? DI8DEVTYPE_KEYBOARD | 0x100 : DI8DEVTYPE_MOUSE | 0x100);
    copy_out(d + 40, 260, k == DevKind::Keyboard ? "Keyboard" : "Mouse");
    copy_out(d + 300, 260, k == DevKind::Keyboard ? "Keyboard" : "Mouse");
}

// SDL scancode -> DirectInput (PC set 1) scancode.
uint8_t dik_of(SDL_Scancode s) {
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) {
        static const uint8_t letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                            0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
        return letters[s - SDL_SCANCODE_A];
    }
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_0) return uint8_t(0x02 + (s - SDL_SCANCODE_1));
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10) return uint8_t(0x3B + (s - SDL_SCANCODE_F1));
    switch (s) {
        case SDL_SCANCODE_ESCAPE: return 0x01;
        case SDL_SCANCODE_MINUS: return 0x0C;
        case SDL_SCANCODE_EQUALS: return 0x0D;
        case SDL_SCANCODE_BACKSPACE: return 0x0E;
        case SDL_SCANCODE_TAB: return 0x0F;
        case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
        case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
        case SDL_SCANCODE_RETURN: return 0x1C;
        case SDL_SCANCODE_LCTRL: return 0x1D;
        case SDL_SCANCODE_SEMICOLON: return 0x27;
        case SDL_SCANCODE_APOSTROPHE: return 0x28;
        case SDL_SCANCODE_GRAVE: return 0x29;
        case SDL_SCANCODE_LSHIFT: return 0x2A;
        case SDL_SCANCODE_BACKSLASH: return 0x2B;
        case SDL_SCANCODE_COMMA: return 0x33;
        case SDL_SCANCODE_PERIOD: return 0x34;
        case SDL_SCANCODE_SLASH: return 0x35;
        case SDL_SCANCODE_RSHIFT: return 0x36;
        case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
        case SDL_SCANCODE_LALT: return 0x38;
        case SDL_SCANCODE_SPACE: return 0x39;
        case SDL_SCANCODE_CAPSLOCK: return 0x3A;
        case SDL_SCANCODE_F11: return 0x57;
        case SDL_SCANCODE_F12: return 0x58;
        case SDL_SCANCODE_KP_ENTER: return 0x9C;
        case SDL_SCANCODE_RCTRL: return 0x9D;
        case SDL_SCANCODE_RALT: return 0xB8;
        case SDL_SCANCODE_HOME: return 0xC7;
        case SDL_SCANCODE_UP: return 0xC8;
        case SDL_SCANCODE_PAGEUP: return 0xC9;
        case SDL_SCANCODE_LEFT: return 0xCB;
        case SDL_SCANCODE_RIGHT: return 0xCD;
        case SDL_SCANCODE_END: return 0xCF;
        case SDL_SCANCODE_DOWN: return 0xD0;
        case SDL_SCANCODE_PAGEDOWN: return 0xD1;
        case SDL_SCANCODE_INSERT: return 0xD2;
        case SDL_SCANCODE_DELETE: return 0xD3;
        default: return 0;
    }
}

// ---- IDirectInputDevice8A ----

// FEAR 1: LithTech acquires the DirectInput mouse while the player has control and releases it in menus. The
// controller layout (shims/input/engine_gamepad.cpp) uses this to choose gameplay or menu bindings.
// FEAR 1 also acquires and releases the mouse once per MENU frame, so only a mouse that stays acquired counts.
std::atomic<bool> g_mouse_acquired{false};
std::atomic<uint64_t> g_mouse_acquired_ms{0};
std::atomic<uint64_t> g_mouse_polled_ms{0};
std::atomic<int> g_acquire_logs{0};
void note_mouse_poll() { g_mouse_polled_ms.store(SDL_GetTicks(), std::memory_order_relaxed); }
uint32_t dev_acquire(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    if (g_devices[a[0]].kind == DevKind::Mouse && !g_mouse_acquired.exchange(true)) {
        g_mouse_acquired_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
        if (g_acquire_logs++ < 6) rt::log("input: DirectInput mouse acquired");
    }
    return DI_OK;
}
uint32_t dev_unacquire(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    if (g_devices[a[0]].kind == DevKind::Mouse && g_mouse_acquired.exchange(false) && g_acquire_logs++ < 6)
        rt::log("input: DirectInput mouse released");
    return DI_OK;
}

uint32_t dev_get_caps(X86*, const Args& a) {  // (DIDEVCAPS*)
    std::lock_guard lk(g_mu);
    const Device& d = g_devices[a[0]];
    const uint32_t p = a[1];
    const uint32_t size = rd32(p);
    std::memset(rt::host_ptr(p + 4), 0, size > 4 ? size - 4 : 0);
    wr32(p + 4, 1);  // DIDC_ATTACHED
    wr32(p + 8, d.kind == DevKind::Keyboard ? DI8DEVTYPE_KEYBOARD | 0x100 : DI8DEVTYPE_MOUSE | 0x100);
    wr32(p + 12, d.kind == DevKind::Keyboard ? 0 : 3);    // axes
    wr32(p + 16, d.kind == DevKind::Keyboard ? 128 : 5);  // buttons
    return DI_OK;
}
uint32_t dev_ok(X86*, const Args&) { return DI_OK; }
uint32_t dev_unsupported(X86*, const Args&) { return DIERR_UNSUPPORTED; }
// ---- device objects (FEAR 1 resolves its key bindings by object name: "Keyboard"/"M", "Mouse"/"Button 0") ----
// DirectInput's English object names (GetKeyNameText for keys) and type GUIDs. Without these every binding stays
// "<key unassigned>".
struct DiObject { uint32_t ofs, type; const char* name; int guid; };  // guid: 0 key, 1 X, 2 Y, 3 Z, 4 button
const char* key_name(uint32_t dik) {
    static const char* const names[256] = {
        nullptr, "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=", "Backspace", "Tab",
        "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "[", "]", "Enter", "Ctrl", "A", "S",
        "D", "F", "G", "H", "J", "K", "L", ";", "'", "`", "Shift", "\\", "Z", "X", "C", "V",
        "B", "N", "M", ",", ".", "/", "Right Shift", "Num *", "Alt", "Space", "Caps Lock", "F1", "F2", "F3", "F4", "F5",
        "F6", "F7", "F8", "F9", "F10", "Num Lock", "Scroll Lock", "Num 7", "Num 8", "Num 9", "Num -", "Num 4", "Num 5",
        "Num 6", "Num +", "Num 1", "Num 2", "Num 3", "Num 0", "Num Del", nullptr, nullptr, nullptr, "F11", "F12",
    };
    if (dik < 0x59) return names[dik];
    switch (dik) {
        case 0x9C: return "Num Enter";
        case 0x9D: return "Right Ctrl";
        case 0xB5: return "Num /";
        case 0xB7: return "Prnt Scrn";
        case 0xB8: return "Right Alt";
        case 0xC5: return "Pause";
        case 0xC7: return "Home";
        case 0xC8: return "Up";
        case 0xC9: return "Page Up";
        case 0xCB: return "Left";
        case 0xCD: return "Right";
        case 0xCF: return "End";
        case 0xD0: return "Down";
        case 0xD1: return "Page Down";
        case 0xD2: return "Insert";
        case 0xD3: return "Delete";
        default: return nullptr;
    }
}
std::vector<DiObject> device_objects(DevKind kind) {
    std::vector<DiObject> v;
    if (kind == DevKind::Keyboard) {
        for (uint32_t dik = 1; dik < 256; ++dik)
            if (const char* n = key_name(dik)) v.push_back({dik, 0x04u | (dik << 8), n, 0});  // DIDFT_PSHBUTTON
    } else {
        v.push_back({0, 0x01u | (0u << 8), "X-Axis", 1});  // DIDFT_RELAXIS
        v.push_back({4, 0x01u | (1u << 8), "Y-Axis", 2});
        v.push_back({8, 0x01u | (2u << 8), "Wheel", 3});
        static const char* const buttons[5] = {"Button 0", "Button 1", "Button 2", "Button 3", "Button 4"};
        for (uint32_t i = 0; i < 5; ++i) v.push_back({12 + i, 0x04u | ((3 + i) << 8), buttons[i], 4});
    }
    return v;
}
// guidType first dwords: GUID_Key, GUID_XAxis, GUID_YAxis, GUID_ZAxis, GUID_Button (the rest is shared per kind).
constexpr uint32_t kObjGuid[5] = {0x55728220, 0xA36D02E0, 0xA36D02E1, 0xA36D02E2, 0xA36D02F0};

// Where each device object goes in the application's buffer: the SetDataFormat mapping (shims/input/di_format.h),
// or c_dfDIKeyboard / c_dfDIMouse placement (DiObject::ofs) before the game sets a format.
std::vector<int64_t> offsets_of(const Device& d, const std::vector<DiObject>& objs) {
    if (d.at.size() == objs.size()) return d.at;
    std::vector<int64_t> v;
    for (const DiObject& o : objs) v.push_back(o.ofs);
    return v;
}

uint32_t dev_set_data_format(X86*, const Args& a) {  // (LPCDIDATAFORMAT)
    const uint32_t df = a[1];
    if (!df) return DIERR_INVALIDPARAM;
    // DIDATAFORMAT {dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs, rgodf};
    // DIOBJECTDATAFORMAT {const GUID* pguid, dwOfs, dwType, dwFlags}.
    const uint32_t obj_size = rd32(df + 4), data_size = rd32(df + 12), count = rd32(df + 16), rg = rd32(df + 20);
    std::vector<di::FormatObject> fmt;
    for (uint32_t i = 0; rg && obj_size >= 16 && i < count && i < 1024; ++i) {
        const uint32_t p = rg + i * obj_size;
        const uint32_t guid = rd32(p);
        fmt.push_back({guid != 0, guid ? rd32(guid) : 0u, rd32(p + 4), rd32(p + 8)});
    }
    std::lock_guard lk(g_mu);
    Device& d = g_devices[a[0]];
    const auto objs = device_objects(d.kind);
    std::vector<di::DeviceObject> dev;
    for (const DiObject& o : objs) dev.push_back({o.type, kObjGuid[o.guid]});
    d.at = di::map_format(dev, fmt);
    d.data_size = data_size;
    unsigned mapped = 0;
    for (int64_t o : d.at) mapped += o >= 0;
    static int logged = 0;
    if (logged++ < 6) {
        const bool kb = d.kind == DevKind::Keyboard;
        auto at_of = [&](uint32_t ofs) -> long long {
            for (size_t i = 0; i < objs.size(); ++i) if (objs[i].ofs == ofs) return d.at[i];
            return -1;
        };
        rt::log("input: SetDataFormat(%s): %u objects, %u bytes, %u of %u device objects placed (%s at %lld, %s at %lld)",
                kb ? "keyboard" : "mouse", count, data_size, mapped, unsigned(objs.size()), kb ? "W" : "Button 0",
                at_of(kb ? 0x11 : 12), kb ? "Space" : "Button 1", at_of(kb ? 0x39 : 13));
    }
    return DI_OK;
}

// Keyboard state indexed by DIK: the SDL keyboard plus the controller's keys.
void keyboard_now(uint8_t (&now)[256]) {
    std::memset(now, 0, 256);
    int nk = 0;
    const bool* keys = SDL_GetKeyboardState(&nk);
    for (int s = 0; keys && s < nk; ++s)
        if (keys[s])
            if (const uint8_t dik = dik_of(SDL_Scancode(s))) now[dik] = 0x80;
    const uint32_t scratch = rt::heap_alloc(256, true);
    merge_controller_keys(scratch, 256);
    for (int i = 0; i < 256; ++i) now[i] |= rd8(scratch + i);
    rt::heap_free(scratch);
}

uint32_t dev_get_state(X86*, const Args& a) {  // (cbData, lpvData)
    Device d;
    {
        std::lock_guard lk(g_mu);
        d = g_devices[a[0]];
    }
    const uint32_t size = a[1], out = a[2];
    if (!out) return DIERR_INVALIDPARAM;
    std::memset(rt::host_ptr(out), 0, size);
    const auto objs = device_objects(d.kind);
    const auto at = offsets_of(d, objs);
    if (d.kind == DevKind::Keyboard) {
        uint8_t now[256];
        keyboard_now(now);
        for (size_t i = 0; i < objs.size(); ++i)
            if (at[i] >= 0 && at[i] < int64_t(size) && now[objs[i].ofs & 0xFF]) wr8(out + uint32_t(at[i]), 0x80);
        return DI_OK;
    }
    note_mouse_poll();
    float dx = 0, dy = 0;
    const SDL_MouseButtonFlags b = SDL_GetRelativeMouseState(&dx, &dy);
    int wheel = 0;
    const unsigned pad = controller_relative_read(dx, dy, wheel, true);  // the per-frame state read: look + assist
    if (dx != 0 || dy != 0) {
        static int logged = 0;
        if (logged++ < 40) rt::log("input: mouse delta %.0f %.0f", dx, dy);
    }
    const int32_t axes[3] = {int32_t(dx), int32_t(dy), wheel};
    for (size_t i = 0; i < objs.size(); ++i) {
        if (at[i] < 0) continue;
        const uint32_t dst = out + uint32_t(at[i]);
        if (i < 3) {
            if (at[i] + 4 <= int64_t(size)) wr32(dst, uint32_t(axes[i]));
        } else {
            const unsigned btn = unsigned(i - 3);
            const bool down = (pad & (1u << btn)) || (b & SDL_BUTTON_MASK(btn == 1 ? 3 : btn == 2 ? 2 : btn + 1));
            if (down && at[i] < int64_t(size)) wr8(dst, 0x80);
        }
    }
    return DI_OK;
}
// (cbObjectData, rgdod, pdwInOut, flags): buffered input as DIDEVICEOBJECTDATA records
// {dwOfs, dwData, dwTimeStamp, dwSequence[, uAppData]}; dwOfs is the object's offset in the data format.
uint32_t dev_get_data(X86*, const Args& a) {
    const uint32_t cb = a[1], out = a[2], inout = a[3], flags = a[4];
    if (!inout) return DIERR_INVALIDPARAM;
    constexpr uint32_t DIGDD_PEEK = 1;
    const uint32_t capacity = rd32(inout);
    Device d;
    {
        std::lock_guard lk(g_mu);
        d = g_devices[a[0]];
    }
    const auto objs = device_objects(d.kind);
    const auto at = offsets_of(d, objs);
    if (d.kind == DevKind::Keyboard) {
        // One record per key edge since the previous read.
        static uint8_t prev[256] = {};
        static uint32_t ksequence = 0;
        static int klog = 0;
        if (klog++ == 0) rt::log("input: keyboard uses buffered GetDeviceData (cb %u, capacity %u)", cb, capacity);
        int64_t dik_at[256];
        for (int64_t& v : dik_at) v = -1;
        for (size_t i = 0; i < objs.size(); ++i) dik_at[objs[i].ofs & 0xFF] = at[i];
        uint8_t now_state[256];
        keyboard_now(now_state);
        uint32_t n = 0;
        const uint32_t ts = SDL_GetTicks();
        for (int i = 0; i < 256; ++i) {
            if (now_state[i] == prev[i]) continue;
            if (dik_at[i] < 0) {  // not in the format: no record
                if (!(flags & DIGDD_PEEK)) prev[i] = now_state[i];
                continue;
            }
            if (out) {
                if (n >= capacity) break;
                const uint32_t r = out + n * cb;
                std::memset(rt::host_ptr(r), 0, cb);
                wr32(r + 0, uint32_t(dik_at[i]));
                wr32(r + 4, now_state[i]);
                if (cb >= 12) wr32(r + 8, ts);
                if (cb >= 16) wr32(r + 12, ++ksequence);
            }
            if (!(flags & DIGDD_PEEK)) prev[i] = now_state[i];
            ++n;
        }
        wr32(inout, n);
        return DI_OK;
    }
    note_mouse_poll();
    static unsigned prev_buttons = 0;
    static uint32_t sequence = 0;
    static int calls = 0;
    if (calls++ == 0) rt::log("input: mouse uses buffered GetDeviceData (cb %u, capacity %u, flags %X)", cb, capacity, flags);
    float dx = 0, dy = 0;
    int wheel = 0;
    unsigned buttons = 0;
    if (!(flags & DIGDD_PEEK)) {
        const SDL_MouseButtonFlags b = SDL_GetRelativeMouseState(&dx, &dy);
        buttons = controller_relative(dx, dy, wheel);
        for (unsigned i = 0; i < 3; ++i)
            if (b & SDL_BUTTON_MASK(i == 1 ? 3 : i == 2 ? 2 : i + 1)) buttons |= 1u << i;
    } else {
        buttons = prev_buttons;
    }
    struct Rec { uint32_t ofs, data; };
    Rec recs[8];
    uint32_t n = 0;
    auto add = [&](size_t obj, uint32_t data) {
        if (obj < at.size() && at[obj] >= 0) recs[n++] = {uint32_t(at[obj]), data};
    };
    if (int32_t(dx)) add(0, uint32_t(int32_t(dx)));  // X axis
    if (int32_t(dy)) add(1, uint32_t(int32_t(dy)));  // Y axis
    if (wheel) add(2, uint32_t(wheel));              // wheel
    for (unsigned i = 0; i < 5; ++i)
        if ((buttons ^ prev_buttons) & (1u << i)) add(3 + i, (buttons & (1u << i)) ? 0x80u : 0u);  // Button i
    if (!(flags & DIGDD_PEEK)) prev_buttons = buttons;
    if (n && calls < 400) {
        static int logged = 0;
        if (logged++ < 40) rt::log("input: buffered mouse %d %d wheel %d buttons %X", int(dx), int(dy), wheel, buttons);
    }
    if (!out) { wr32(inout, n); return DI_OK; }  // count / flush query
    n = std::min(n, capacity);
    const uint32_t ts = SDL_GetTicks();
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t r = out + i * cb;
        std::memset(rt::host_ptr(r), 0, cb);
        wr32(r + 0, recs[i].ofs);
        wr32(r + 4, recs[i].data);
        if (cb >= 12) wr32(r + 8, ts);
        if (cb >= 16) wr32(r + 12, ++sequence);
    }
    wr32(inout, n);
    return DI_OK;
}
// DIDEVICEOBJECTINSTANCEA: dwSize, guidType, dwOfs, dwType, dwFlags, tszName[260], FF/HID fields = 316 bytes.
void fill_object(uint32_t d, uint32_t size, const DiObject& o) {
    if (size < 32) return;
    const uint32_t n = std::min<uint32_t>(size, 316);
    std::memset(rt::host_ptr(d + 4), 0, n - 4);
    static const uint8_t key_tail[12] = {0x3C, 0xD3, 0xCF, 0x11, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
    static const uint8_t axis_tail[12] = {0xF3, 0xC9, 0xCF, 0x11, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
    wr32(d + 4, kObjGuid[o.guid]);
    std::memcpy(rt::host_ptr(d + 8), o.guid == 0 ? key_tail : axis_tail, 12);
    wr32(d + 20, o.ofs);
    wr32(d + 24, o.type);
    wr32(d + 28, (o.type & 3) ? 0x100u : 0u);  // DIDOI_ASPECTPOSITION for axes
    if (n >= 292) copy_out(d + 32, 260, o.name);
}
const DiObject* find_object(const std::vector<DiObject>& objs, uint32_t obj, uint32_t how) {
    for (const DiObject& o : objs) {
        if (how == 1 && o.ofs == obj) return &o;                                   // DIPH_BYOFFSET
        if (how == 2 && (o.type & 0x00FFFFFF) == (obj & 0x00FFFFFF)) return &o;    // DIPH_BYID
    }
    return nullptr;
}
// GetObjectInfo / GetProperty object lookup: DIPH_BYOFFSET means the offset in the game's data format.
const DiObject* find_device_object(uint32_t dev, const std::vector<DiObject>& objs, uint32_t obj, uint32_t how) {
    if (how == 1) {
        Device d;
        {
            std::lock_guard lk(g_mu);
            d = g_devices[dev];
        }
        const auto at = offsets_of(d, objs);
        for (size_t i = 0; i < objs.size(); ++i)
            if (at[i] == int64_t(obj)) return &objs[i];
        return nullptr;
    }
    return find_object(objs, obj, how);
}
uint32_t dev_enum_objects(X86* c, const Args& a) {  // (LPDIENUMDEVICEOBJECTSCALLBACKA, pvRef, dwFlags)
    DevKind kind;
    {
        std::lock_guard lk(g_mu);
        kind = g_devices[a[0]].kind;
    }
    const auto objs = device_objects(kind);
    const uint32_t filter = a[3] & 0xFF;
    static const uint32_t buf = rt::heap_alloc(316, true);
    wr32(buf, 316);
    static int logged = 0;
    if (logged++ < 4) rt::log("input: EnumObjects(%s, flags %X): %u objects", kind == DevKind::Keyboard ? "keyboard" : "mouse", a[3],
                              unsigned(objs.size()));
    for (const DiObject& o : objs) {
        if (filter && !(o.type & filter)) continue;
        wr32(buf, 316);
        fill_object(buf, 316, o);
        if (!callback(c, a[1], {buf, a[2]})) break;  // DIENUM_STOP
    }
    return DI_OK;
}
uint32_t dev_get_object_info(X86*, const Args& a) {  // (LPDIDEVICEOBJECTINSTANCEA, dwObj, dwHow)
    DevKind kind;
    {
        std::lock_guard lk(g_mu);
        kind = g_devices[a[0]].kind;
    }
    const auto objs = device_objects(kind);
    const DiObject* o = find_device_object(a[0], objs, a[2], a[3]);
    if (!o || !a[1]) return 0x80070002;  // DIERR_OBJECTNOTFOUND
    fill_object(a[1], rd32(a[1]), *o);
    return DI_OK;
}
// GetProperty(REFGUID, LPDIPROPHEADER): DIPROP_KEYNAME (20) returns the object's name as a DIPROPSTRING (UTF-16).
uint32_t dev_get_property(X86*, const Args& a) {
    const uint32_t prop = a[1], hdr = a[2];
    if (!hdr) return DIERR_INVALIDPARAM;
    if (prop == 20 || prop == 21) {  // DIPROP_KEYNAME / DIPROP_SCANCODE
        DevKind kind;
        {
            std::lock_guard lk(g_mu);
            kind = g_devices[a[0]].kind;
        }
        const auto objs = device_objects(kind);
        const DiObject* o = find_device_object(a[0], objs, rd32(hdr + 8), rd32(hdr + 12));
        if (!o) return 0x80070002;
        if (prop == 20) copy_out_w(hdr + 16, 260, o->name);
        else wr32(hdr + 16, o->ofs);
        return DI_OK;
    }
    if (prop == 1) {  // DIPROP_BUFFERSIZE
        wr32(hdr + 16, 16);
        return DI_OK;
    }
    // Axis properties. FEAR 1 asks DIPROP_GRANULARITY for every axis it binds (0x481A31) and drops the binding when
    // the call fails: unanswered, mouse look and the wheel never worked while buttons did.
    if (prop >= 2 && prop <= 6) {
        DevKind kind;
        {
            std::lock_guard lk(g_mu);
            kind = g_devices[a[0]].kind;
        }
        const uint32_t how = rd32(hdr + 12);
        const auto objs = device_objects(kind);
        const DiObject* o = how ? find_device_object(a[0], objs, rd32(hdr + 8), how) : nullptr;
        const bool axis = o && (o->type & 3);
        static int logged = 0;
        if (logged++ < 12)
            rt::log("input: GetProperty(%s, %u) obj %X how %u -> %s", kind == DevKind::Keyboard ? "keyboard" : "mouse", prop,
                    rd32(hdr + 8), how, o ? o->name : how ? "not found" : "device");
        if (how && !o) return 0x80070002;  // DIERR_OBJECTNOTFOUND
        switch (prop) {
            case 2:  // DIPROP_AXISMODE: the mouse reports relative motion
                wr32(hdr + 16, kind == DevKind::Mouse ? 1u : 0u);
                return DI_OK;
            case 3:  // DIPROP_GRANULARITY: 1 count per step; the wheel moves in WHEEL_DELTA (120)
                wr32(hdr + 16, axis && o->ofs == 8 ? 120u : 1u);
                return DI_OK;
            case 4:  // DIPROP_RANGE: relative axes have none
                wr32(hdr + 16, 0x80000000u);  // DIPROPRANGE_NOMIN
                wr32(hdr + 20, 0x7FFFFFFFu);  // DIPROPRANGE_NOMAX
                return DI_OK;
            case 5:  // DIPROP_DEADZONE
                wr32(hdr + 16, 0);
                return DI_OK;
            case 6:  // DIPROP_SATURATION
                wr32(hdr + 16, 10000);
                return DI_OK;
        }
    }
    return DIERR_UNSUPPORTED;
}

uint32_t dev_get_info(X86*, const Args& a) {  // (DIDEVICEINSTANCEA*)
    std::lock_guard lk(g_mu);
    fill_instance(a[1], g_devices[a[0]].kind);
    return DI_OK;
}
uint32_t dev_poll(X86*, const Args&) { return DI_NOEFFECT; }

uint32_t device_vtable() {
    static uint32_t vt = make_vtable({
        &COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
        &COM_FN<1, dev_get_caps>,        // GetCapabilities
        &COM_FN<3, dev_enum_objects>,    // EnumObjects
        &COM_FN<2, dev_get_property>,    // GetProperty
        &COM_FN<2, dev_ok>,              // SetProperty
        &COM_FN<0, dev_acquire>,         // Acquire
        &COM_FN<0, dev_unacquire>,       // Unacquire
        &COM_FN<2, dev_get_state>,       // GetDeviceState
        &COM_FN<4, dev_get_data>,        // GetDeviceData
        &COM_FN<1, dev_set_data_format>, // SetDataFormat
        &COM_FN<1, dev_ok>,              // SetEventNotification
        &COM_FN<2, dev_ok>,              // SetCooperativeLevel
        &COM_FN<3, dev_get_object_info>, // GetObjectInfo
        &COM_FN<1, dev_get_info>,        // GetDeviceInfo
        &COM_FN<2, dev_ok>,              // RunControlPanel
        &COM_FN<3, dev_ok>,              // Initialize
        &COM_FN<4, dev_unsupported>,     // CreateEffect
        &COM_FN<3, dev_ok>,              // EnumEffects
        &COM_FN<2, dev_unsupported>,     // GetEffectInfo
        &COM_FN<1, dev_unsupported>,     // GetForceFeedbackState
        &COM_FN<1, dev_unsupported>,     // SendForceFeedbackCommand
        &COM_FN<3, dev_ok>,              // EnumCreatedEffectObjects
        &COM_FN<1, dev_unsupported>,     // Escape
        &COM_FN<0, dev_poll>,            // Poll
        &COM_FN<4, dev_unsupported>,     // SendDeviceData
        &COM_FN<4, dev_unsupported>,     // EnumEffectsInFile
        &COM_FN<4, dev_unsupported>,     // WriteEffectToFile
        &COM_FN<3, dev_unsupported>,     // BuildActionMap
        &COM_FN<3, dev_unsupported>,     // SetActionMap
        &COM_FN<1, dev_unsupported>,     // GetImageInfo
    });
    return vt;
}

// ---- IDirectInput8A ----

uint32_t di_create_device(X86*, const Args& a) {  // (REFGUID, IDirectInputDevice8A**, outer)
    const uint32_t first = a[1] ? rd32(a[1]) : 0;
    if (first != kSysKeyboard && first != kSysMouse) {
        if (a[2]) wr32(a[2], 0);
        return DIERR_DEVICENOTREG;
    }
    const uint32_t o = new_object(device_vtable(), 0);
    {
        std::lock_guard lk(g_mu);
        g_devices[o] = Device{first == kSysKeyboard ? DevKind::Keyboard : DevKind::Mouse};
    }
    if (a[2]) wr32(a[2], o);
    return DI_OK;
}
uint32_t di_enum_devices(X86* c, const Args& a) {  // (devType, callback, pvRef, flags)
    const uint32_t cls = a[1] & 0xFF;
    const uint32_t inst = rt::heap_alloc(580, true);
    wr32(inst, 580);
    for (DevKind k : {DevKind::Keyboard, DevKind::Mouse}) {
        const bool want = cls == DI8DEVCLASS_ALL || (k == DevKind::Keyboard && cls == DI8DEVCLASS_KEYBOARD) ||
                          (k == DevKind::Mouse && cls == DI8DEVCLASS_POINTER);
        if (!want) continue;
        fill_instance(inst, k);
        if (callback(c, a[2], {inst, a[3]}) == 0) break;  // DIENUM_STOP
    }
    rt::heap_free(inst);
    return DI_OK;
}
uint32_t di_device_status(X86*, const Args& a) {
    const uint32_t first = a[1] ? rd32(a[1]) : 0;
    return first == kSysKeyboard || first == kSysMouse ? DI_OK : 1;  // DI_NOTATTACHED
}
uint32_t di_ok(X86*, const Args&) { return DI_OK; }
uint32_t di_unsupported(X86*, const Args&) { return DIERR_UNSUPPORTED; }

uint32_t dinput_vtable() {
    static uint32_t vt = make_vtable({
        &COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
        &COM_FN<3, di_create_device>,  // CreateDevice
        &COM_FN<4, di_enum_devices>,   // EnumDevices
        &COM_FN<1, di_device_status>,  // GetDeviceStatus
        &COM_FN<2, di_ok>,             // RunControlPanel
        &COM_FN<2, di_ok>,             // Initialize
        &COM_FN<3, di_unsupported>,    // FindDevice
        &COM_FN<5, di_unsupported>,    // EnumDevicesBySemantics
        &COM_FN<4, di_unsupported>,    // ConfigureDevices
    });
    return vt;
}

}  // namespace

namespace shim {
// Gameplay = the game holds the DirectInput mouse and polled it recently.
bool dinput_mouse_gameplay() {
    const uint64_t now = SDL_GetTicks();
    return g_mouse_acquired.load(std::memory_order_relaxed) &&
           now - g_mouse_acquired_ms.load(std::memory_order_relaxed) >= 300 &&
           now - g_mouse_polled_ms.load(std::memory_order_relaxed) < 500;
}
}  // namespace shim

STDCALL(dinput8, DirectInput8Create, 5) {  // (hinst, version, riid, ppvOut, punkOuter)
    if (!a[3]) return DIERR_INVALIDPARAM;
    wr32(a[3], new_object(dinput_vtable(), 0));
    return DI_OK;
}
