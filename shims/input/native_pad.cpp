// Native console look for F.E.A.R. 1 (Xbox 360 feel), the way EchoPatch (github.com/Wemino/EchoPatch, GPL-3; studied,
// not copied) adds XInput support: FEAR 1 PC still contains the console gamepad look. The player's look update
// (GameClient 0x103B7320) reads the analog Yaw (23) and Pitch (22) commands through CBindMgr::GetExtremalCommandValue
// (0x1030A7C0), shapes them with the console model (GPadAimPowFn 2, GPadAimSensitivity 2, GPadAimEdge* acceleration,
// GPadAimAspectRatio, zoom scaling), multiplies by the frame time and adds the result to the mouse look (0x103B799F).
// On PC nothing is bound to those commands, so the model sits idle.
//
// The look code calls 0x1030A7C0 directly (dispatch overrides cannot catch it), so tools/scripts/add_entry_hooks.py
// puts `if (fear1_cmd_value_hook(c)) return;` at the top of the lifted function. The hook answers 23 / 22 with the
// right stick (radial dead zone 7849/32767 as EchoPatch, x LOOK SPEED^0.5 because the model squares it, x the aim
// assist slowdown). While it is active the port stops sending the stick as mouse counts (shims/user32); the aim
// assist keeps adding its corrections on the mouse path. FEAR1_NATIVE_LOOK=0 returns to mouse-emulated look.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include "recomp/host.h"
#include "recomp/x86.h"

namespace {

std::atomic<float> g_rx{0}, g_ry{0}, g_lx{0}, g_ly{0}, g_scale{1}, g_speed{1};
std::atomic<bool> g_play{false};
std::atomic<uint64_t> g_served_ms{0};
std::atomic<uint64_t> g_served{0};

uint64_t now_ms() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

bool enabled() {
    static const bool on = [] { const char* v = std::getenv("FEAR1_NATIVE_LOOK"); return !v || v[0] != '0'; }();
    return on;
}
bool analog_move() {
    static const bool on = [] { const char* v = std::getenv("FEAR1_ANALOG_MOVE"); return !v || v[0] != '0'; }();
    return on;
}

// Radial dead zone, rescaled so the value starts from 0 at its edge (component of the stick vector).
double stick_axis(double value, double other) {
    constexpr double kDead = 7849.0 / 32767.0;
    const double mag = std::sqrt(value * value + other * other);
    if (mag <= kDead) return 0.0;
    return value * std::min((mag - kDead) / (1.0 - kDead), 1.0) / mag;
}

}  // namespace

namespace shim {

// Platform layer, each controller update: sticks (-1..1, y up), gameplay or not, LOOK SPEED (1 = 100 %).
void native_pad_sticks(float lx, float ly, float rx, float ry, bool play, float look_speed) {
    g_lx.store(lx, std::memory_order_relaxed);
    g_ly.store(ly, std::memory_order_relaxed);
    g_rx.store(rx, std::memory_order_relaxed);
    g_ry.store(ry, std::memory_order_relaxed);
    g_play.store(play, std::memory_order_relaxed);
    g_speed.store(look_speed, std::memory_order_relaxed);
}
// Aim assist slowdown for the native look (1 = none).
void native_pad_scale(float s) { g_scale.store(s, std::memory_order_relaxed); }
// True while FEAR's console look is being fed (the mouse read must not also turn the stick into counts).
bool native_look_active() { return enabled() && now_ms() - g_served_ms.load(std::memory_order_relaxed) < 250; }

}  // namespace shim

// CBindMgr::GetExtremalCommandValue(commandId), thiscall, returns a float on the x87 stack, ret 4.
extern "C" int fear1_cmd_value_hook(X86* c) {
    const uint32_t cmd = rd32(c->esp + 4);
    if (!g_play.load(std::memory_order_relaxed)) return 0;
    if ((cmd == 2 || cmd == 5) && analog_move()) {
        // Analog movement: Forward (2) / Strafe (5). FEAR's flag routine (0x103380D0) sets the direction when the value
        // is non-zero and its movement vector code (0x10335240) scales speed by |value|; W/A/S/D from the stick still
        // press at 52 % / release at 31 % deflection, above this dead zone, so direction never disagrees.
        constexpr double kDead = 7849.0 / 32767.0;
        const double lx = g_lx.load(std::memory_order_relaxed), ly = g_ly.load(std::memory_order_relaxed);
        const double axis = cmd == 2 ? ly : lx, other = cmd == 2 ? lx : ly;
        fpush(c, std::fabs(axis) < kDead ? 0.0 : stick_axis(axis, other));
        c->esp += 8;
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) rt::log("move: FEAR 1 analog movement active (Forward/Strafe fed from the left stick)");
        return 1;
    }
    if ((cmd != 22 && cmd != 23) || !enabled()) return 0;
    const double rx = g_rx.load(std::memory_order_relaxed), ry = g_ry.load(std::memory_order_relaxed);
    const double gain = std::sqrt(std::max(0.1f, g_speed.load(std::memory_order_relaxed))) *
                        std::clamp(double(g_scale.load(std::memory_order_relaxed)), 0.0, 1.0);
    // Yaw: stick right = turn right. Pitch: positive = stick down (EchoPatch feeds SDL's Y, down positive).
    const double v = cmd == 23 ? stick_axis(rx, ry) * gain : stick_axis(-ry, rx) * gain;
    fpush(c, v);
    c->esp += 8;  // return address + commandId (ret 4)
    g_served_ms.store(now_ms(), std::memory_order_relaxed);
    if (g_served.fetch_add(1, std::memory_order_relaxed) == 0)
        rt::log("look: FEAR 1 native console look active (Yaw/Pitch commands fed from the right stick)");
    return 1;
}
