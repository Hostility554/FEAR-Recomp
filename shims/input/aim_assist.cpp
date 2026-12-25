// Controller aim assist for F.E.A.R. 1: game glue around the tested core (shims/input/aim_core.h, simulated on the PC
// by tests/runtime/test_aim_assist.cpp). This file reads the game state, asks the engine for positions and line of
// sight, and makes the view turn exactly (precise mouse axes).
//
// Game facts used (GameClient v1.08, base 0x10300000; engine FEAR.exe):
//   camera     0x104A401C position, 0x104A4028 forward: written every frame by FEAR's console auto-target manager
//              (0x10304B30). It runs only when the weapon's UseAutoTarget allows it: every weapon has 1 = "Easy only"
//              (client shell +0x5F08 is the difficulty), so GetInt32 for that read (returning to 0x10304B99) is
//              answered 2 while the assist is on. FEAR's own target selection never produces candidates on this port;
//              the core picks targets instead.
//   characters client shell 0x104A4FE8 +0x6198: 200 slots of CCharacterFX*. +0x24 object handle, +0x84 == 2 hostile
//              (0x103049B2), +0x4E dead (set by the death handler 0x10313A80, "Death"), +0x4D player.
//   engine     ILTClient 0x104A5418: GetObjectPos vtable +0x20 (hObj, LTVector*), IntersectSegment +0xD4
//              (IntersectQuery*, IntersectInfo*). Query as FEAR builds it (0x10303900): From +0x00, To +0x0C, Flags
//              +0x18 = 7, object filter +0x20 (FEAR's 0x10303720: visible + ray-hit objects, skips the player), no poly
//              filter (FEAR's 0x103035C0 let rays through floors on this port), user data +0x2C. Hit object: info
//              +0x1C.
//   mouse      CLTInput (vtable 0x554E78) +0x2C GetDeviceObjectValue 0x481FA0 / +0x30 GetDeviceObjectValues 0x482020:
//              (state - min) * scale per object; device array [this+0x0C] (0x54 bytes, +0x04 type 1 = mouse,
//              +0x10 objects of 0x20 bytes: +0x00 dwType, +0x08 scale). Hooked to add the fraction the integer
//              DirectInput state cannot carry.
//   database   ILTDatabase [0x104AFA30]: GetInt32 vtable +0x7C.
// FEAR1_AIM_ASSIST=0 turns the assist off; FEAR1_PRECISE_LOOK=0 the precise axes.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "aim_core.h"
#include "recomp/host.h"
#include "recomp/x86.h"
#if defined(__SWITCH2__)
#include "switch_settings.h"
#endif

namespace shim {
void note_precise_axis_read();
double precise_axis_extra(unsigned axis);
extern bool (*aim_qsort_hook)(X86* c);
bool native_look_active();
}

namespace {

constexpr uint32_t kCamPos = 0x104A401Cu, kCamForward = 0x104A4028u;
constexpr uint32_t kShell = 0x104A4FE8u, kClient = 0x104A5418u, kDatabase = 0x104AFA30u;
constexpr uint32_t kUseAutoTargetRet = 0x10304B99u;
constexpr uint32_t kObjectFilter = 0x10303720u;

double seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool enabled() {
    static const bool on = [] { const char* v = std::getenv("FEAR1_AIM_ASSIST"); return !v || v[0] != '0'; }();
    return on;
}

// Preset camera help: LOW = shot bend only (no snap, tracking or slowdown), STANDARD / HIGH = full (overlay AIM ASSIST).
bool camera_help() {
#if defined(__SWITCH2__)
    return switch_ui::tracking.load(std::memory_order_relaxed);
#else
    return true;
#endif
}

double strength() {
#if defined(__SWITCH2__)
    return std::clamp(switch_ui::aim.load(std::memory_order_relaxed), 0, 100) * 0.01;
#else
    return 0.40;
#endif
}

// ---- UseAutoTarget 1 -> 2: keeps FEAR's auto-target manager updating the camera globals on every difficulty. ----
recomp_fn g_get_int = nullptr;
void get_int_hook(X86* c) {
    const uint32_t ret = rd32(c->esp);
    g_get_int(c);
    if (ret != kUseAutoTargetRet || !enabled() || strength() <= 0 || c->eax != 1) return;
    c->eax = 2;
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) rt::log("aim-assist: camera tracking enabled on every difficulty (UseAutoTarget 1 -> 2)");
}
bool feed_manager(X86* c);
void install_database_hook() {
    static bool done = false;
    if (done) return;
    shim::aim_qsort_hook = feed_manager;
    const uint32_t db = rd32(kDatabase);
    if (!db || !rt::guest_span_backed(db, 4)) return;
    const uint32_t vt = rd32(db);
    if (!rt::guest_span_backed(vt + 0x7C, 4)) return;
    done = true;
    const uint32_t fn = rd32(vt + 0x7C);
    if (!rt::lookup(fn)) {
        rt::log("aim-assist: database GetInt32 %08X is not a lifted function; camera tracking stays Easy-only", fn);
        return;
    }
    g_get_int = rt::override_function(fn, get_int_hook);
    rt::log("aim-assist: UseAutoTarget override on database GetInt32 %08X", fn);
}

bool gameclient_ready() {
    static bool ready = false;
    if (ready) return true;
    const rt::RecompModule* m = rt::find_module("gameclient");
    if (!m || !m->info) return false;
    const uint32_t base = m->info->image_base, end = base + m->info->image_size;
    ready = kCamPos >= base && kDatabase + 4 <= end && rt::guest_span_backed(kCamPos, 0x20) &&
            rt::guest_span_backed(kShell, 4) && rt::guest_span_backed(kDatabase, 4);
    if (ready) rt::log("aim-assist: core v6 (direct camera, native shot assist, open-loop snap), camera globals at %08X", kCamPos);
    return ready;
}

bool read_vec(uint32_t a, aim::Vec3& v, bool unit) {
    float f[3];
    std::memcpy(f, rt::host_ptr(a), 12);
    v = {f[0], f[1], f[2]};
    const double l2 = aim::dot(v, v);
    if (!std::isfinite(l2)) return false;
    return !unit || (l2 > 0.8 && l2 < 1.2);
}

// ---- Engine calls from the guest thread (the mouse read runs on it). ----
struct Engine : aim::World {
    X86* cpu = nullptr;
    uint32_t client = 0, get_pos = 0, intersect = 0;
    uint32_t buffer = 0;  // guest scratch: query 0x40, info 0x40, position 0x10
    uint64_t rays = 0, hits = 0, world_blocks = 0, other_blocks = 0, misses = 0;

    bool ready() {
        cpu = rt::current_cpu();
        client = rd32(kClient);
        if (!cpu || !client || !rt::guest_span_backed(client, 4)) return false;
        const uint32_t vt = rd32(client);
        if (!rt::guest_span_backed(vt + 0xD4, 4)) return false;
        get_pos = rd32(vt + 0x20);
        intersect = rd32(vt + 0xD4);
        if (!rt::lookup(get_pos) || !rt::lookup(intersect)) return false;
        if (!buffer) buffer = rt::heap_alloc(0xC0, true);
        return buffer != 0;
    }
    uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args) const {
        X86 local = *cpu;
        if (local.esp < 512 || !rt::guest_span_backed(local.esp - 512, 512)) return 0;
        local.esp -= 256;
        local.ecx = client;
        return rt::invoke(&local, fn, args, true);
    }
    uint32_t call_this(uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) const {
        X86 local = *cpu;
        if (local.esp < 512 || !rt::guest_span_backed(local.esp - 512, 512)) return 0;
        local.esp -= 256;
        local.ecx = self;
        return rt::invoke(&local, fn, args, true);
    }
    // The player camera, read directly (FEAR's auto-target manager writes the camera globals only on frames where
    // its own checks pass: they froze for 0.25-0.5 s while ZL was held, run 36, so the assist steered on a stale
    // view). Same computation as the manager: rotation = 0x10301730 (camera +0xB8 x +0x1C), forward = 0x10301650,
    // position = camera +0x10. Camera = [[0x104ACAC4] + 0x28].
    bool camera(aim::Vec3& eye, aim::Vec3& fwd) const {
        const uint32_t mgr = rd32(0x104ACAC4u);
        if (!mgr || !rt::guest_span_backed(mgr + 0x28, 4)) return false;
        const uint32_t cam = rd32(mgr + 0x28);
        if (!cam || !rt::guest_span_backed(cam, 0xC8)) return false;
        if (!rt::lookup(0x10301730u) || !rt::lookup(0x10301650u)) return false;
        const uint32_t q = buffer + 0x90, out = buffer + 0xA0;
        call_this(0x10301730u, cam, {q});
        call_this(0x10301650u, q, {out});
        return read_vec(out, fwd, true) && read_vec(cam + 0x10, eye, false);
    }
    bool position(uint32_t obj, aim::Vec3& out) const {
        const uint32_t p = buffer + 0x80;
        wr32(p, 0); wr32(p + 4, 0); wr32(p + 8, 0);
        call(get_pos, {obj, p});
        return read_vec(p, out, false);
    }
    bool visible(uint32_t id, const aim::Vec3& eye, const aim::Vec3& point) override {
        const uint32_t q = buffer, info = buffer + 0x40;
        std::memset(rt::host_ptr(q), 0, 0x80);
        const float from[3] = {float(eye.x), float(eye.y), float(eye.z)}, to[3] = {float(point.x), float(point.y), float(point.z)};
        std::memcpy(rt::host_ptr(q), from, 12);
        std::memcpy(rt::host_ptr(q + 0x0C), to, 12);
        wr32(q + 0x18, 7);
        wr32(q + 0x20, kObjectFilter);
        wr32(q + 0x2C, q);
        wr32(info + 0x20, 0xFFFFFFFFu);
        wr32(info + 0x24, 0xFFFFFFFFu);
        ++rays;
        const bool hit = (call(intersect, {q, info}) & 0xFF) != 0;
        const uint32_t what = rd32(info + 0x1C);
        if (hit && what == id) { ++hits; return true; }
        if (!hit) ++misses;
        else if (what) ++other_blocks;
        else ++world_blocks;
        return false;
    }
};

// Alive hostile characters with their positions.
void gather(Engine& e, std::vector<aim::Target>& out) {
    out.clear();
    const uint32_t shell = rd32(kShell);
    if (!shell || !rt::guest_span_backed(shell + 0x6198, 12)) return;
    const uint32_t arr = rd32(shell + 0x6198), count = std::min<uint32_t>(rd32(shell + 0x61A0), 256);
    if (!arr || !rt::guest_span_backed(arr, count * 4)) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t fx = rd32(arr + i * 4);
        if (!fx || !rt::guest_span_backed(fx, 0x88)) continue;
        if (rd32(fx + 0x84) != 2 || rt::host_ptr(fx + 0x4E)[0] != 0 || rt::host_ptr(fx + 0x4D)[0] != 0) continue;
        const uint32_t obj = rd32(fx + 0x24);
        aim::Target t;
        t.id = obj;
        if (obj && e.position(obj, t.pos)) out.push_back(t);
    }
}

aim::Assist g_assist;
Engine g_engine;
std::vector<aim::Target> g_targets;

// ---- Precise look: engine axis reads get the fraction the integer DirectInput state could not carry. ----
recomp_fn g_axis_value = nullptr, g_axis_values = nullptr;
constexpr uint32_t kAxisValue = 0x481FA0u, kAxisValues = 0x482020u;

bool mouse_axis(uint32_t self, uint32_t dev_idx, uint32_t obj_idx, unsigned& axis, float& scale) {
    if (!rt::guest_span_backed(self + 0x0C, 4)) return false;
    const uint32_t devs = rd32(self + 0x0C);
    if (!devs || dev_idx > 64) return false;
    const uint32_t dev = devs + dev_idx * 0x54;
    if (!rt::guest_span_backed(dev, 0x54) || rd32(dev + 4) != 1) return false;
    const uint32_t objs = rd32(dev + 0x10), end = rd32(dev + 0x14);
    const uint32_t entry = objs + obj_idx * 0x20;
    if (!objs || obj_idx > 64 || entry + 0x20 > end || !rt::guest_span_backed(entry, 12)) return false;
    const uint32_t type = rd32(entry);
    if (!(type & 3)) return false;
    axis = (type >> 8) & 0xFFFF;
    if (axis > 1) return false;
    std::memcpy(&scale, rt::host_ptr(entry + 8), 4);
    return std::isfinite(scale);
}
void add_extra(uint32_t out, unsigned axis, float scale) {
    shim::note_precise_axis_read();
    const double extra = shim::precise_axis_extra(axis);
    if (extra == 0 || !rt::guest_span_backed(out, 4)) return;
    float v;
    std::memcpy(&v, rt::host_ptr(out), 4);
    v += float(extra * scale);
    std::memcpy(rt::host_ptr(out), &v, 4);
}
void axis_value_hook(X86* c) {
    const uint32_t self = c->ecx, dev = rd32(c->esp + 4), obj = rd32(c->esp + 8), out = rd32(c->esp + 12);
    g_axis_value(c);
    unsigned axis;
    float scale;
    if (c->eax == 0 && out && mouse_axis(self, dev, obj, axis, scale)) add_extra(out, axis, scale);
}
void axis_values_hook(X86* c) {
    const uint32_t self = c->ecx, dev = rd32(c->esp + 4), first = rd32(c->esp + 8), count = rd32(c->esp + 12),
                   out = rd32(c->esp + 16);
    g_axis_values(c);
    if (c->eax != 0 || !out) return;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        unsigned axis;
        float scale;
        if (mouse_axis(self, dev, first + i, axis, scale)) add_extra(out + i * 4, axis, scale);
    }
}
void install_precise_axes() {
    static bool done = false;
    if (done) return;
    done = true;
    const char* v = std::getenv("FEAR1_PRECISE_LOOK");
    if (v && v[0] == '0') {
        rt::log("look: precise mouse axes off (FEAR1_PRECISE_LOOK=0)");
        return;
    }
    if (rt::lookup(kAxisValue)) g_axis_value = rt::override_function(kAxisValue, axis_value_hook);
    if (rt::lookup(kAxisValues)) g_axis_values = rt::override_function(kAxisValues, axis_values_hook);
    rt::log("look: precise mouse axes %s (engine axis reads %08X / %08X)", g_axis_value ? "on" : "unavailable",
            kAxisValue, kAxisValues);
}

// ---- Native shot assist: FEAR's console auto-target manager (0x10304B30) sorts its candidates with qsort (return
// address 0x10304CB1: qsort(mgr + 0x34, count byte mgr + 0x474, 16, 0x103037D0)) and then runs its own selection
// (0x10303900: ray from the camera to each candidate point, lock when it hits the candidate object), eases its aim
// direction toward the lock (0x10304150, AutoTargetSpeed) and the weapon fires along it (0x1032B8DF): the Xbox 360
// shot assist. On this port its candidate collection finds nothing, so the assist's tracked target is handed to it
// as the single candidate (entry: point xyz, object) when it lies inside FEAR's own cone (AutoTargetAngle 10, used
// as a 5 deg half angle).
constexpr uint32_t kManager = 0x104A3BA0u, kSortRet = 0x10304CB1u;
uint64_t g_fed = 0, g_native_locks = 0;
bool feed_manager(X86* c) {
    if (rd32(c->esp) != kSortRet || !enabled() || strength() <= 0 || !g_assist.tracking()) return false;
    const uint32_t base = rd32(c->esp + 4);
    if (base != kManager + 0x34 || !rt::guest_span_backed(kManager, 0x480)) return false;
    aim::Vec3 cam, fwd;
    if (!read_vec(kCamPos, cam, false) || !read_vec(kCamForward, fwd, true)) return false;
    const aim::Vec3 p = g_assist.aim_point();
    // Shot-bend window by preset: LOW 2.6, STANDARD 3.6, HIGH 5 deg (FEAR's own half angle is the ceiling).
    if (aim::angle_between(fwd, p - cam) > std::min(5.0, 2.0 + 4.0 * strength()) * aim::kDeg) return false;
    const float pt[3] = {float(p.x), float(p.y), float(p.z)};
    std::memcpy(rt::host_ptr(base), pt, 12);
    wr32(base + 12, g_assist.target());
    rt::host_ptr(kManager + 0x474)[0] = 1;
    ++g_fed;
    c->eax = 0;
    c->esp += 4;  // cdecl: pop the return address, the caller removes the arguments
    return true;
}

int g_logs = 0;
double g_last_log = 0;

}  // namespace

namespace shim {

// Counts the game received from the last state read (exact), for the core's rate model.
void aim_assist_delivered(double dx, double dy) { g_assist.delivered(dx, dy); }

// The per-frame mouse state read: scales the stick look and returns the assist's exact extra counts.
void aim_assist_step(double& vx, double& vy, double dt, double stick, bool zoom, bool fire, double& add_x, double& add_y) {
    add_x = add_y = 0;
    install_precise_axes();
    if (!enabled() || !gameclient_ready()) return;
    install_database_hook();
    aim::Frame f;
    const bool engine = g_engine.ready();
    static uint64_t direct = 0, fallback = 0;
    if (engine && g_engine.camera(f.eye, f.fwd)) {
        ++direct;
    } else if (read_vec(kCamForward, f.fwd, true) && read_vec(kCamPos, f.eye, false)) {
        ++fallback;
    } else {
        return;
    }
    if ((direct + fallback) % 3600 == 1)
        rt::log("aim-assist: camera read directly %llu, from manager globals %llu", (unsigned long long)direct,
                (unsigned long long)fallback);
    f.dt = dt;
    f.now = seconds();
    f.stick = stick;
    f.vx = vx;
    f.vy = vy;
    f.zoom = zoom;
    f.fire = fire;
    f.strength = strength();
    f.learn = !shim::native_look_active();  // the native stick turns the camera without mouse counts
    const bool engaged = zoom || fire || stick >= 0.16;
    if ((engaged || g_assist.tracking()) && engine) gather(g_engine, g_targets);
    else g_targets.clear();
    f.targets = g_targets;
    const uint64_t snaps_before = g_assist.stats().snaps;
    const aim::Output o = g_assist.step(f, g_engine);
    // Trace of the first three ZL snaps (error, counts sent, camera yaw per frame): shows the input-to-camera latency.
    static int traced_snaps = 0;
    static double trace_until = 0;
    if (g_assist.stats().snaps != snaps_before && traced_snaps < 3) {
        ++traced_snaps;
        trace_until = f.now + 0.5;
    }
    if (f.now < trace_until)
        rt::log("aim-trace: t %.3f dt %.4f err %.2f/%.2f deg add %.2f/%.2f counts cam yaw %.3f pitch %.3f deg %s",
                f.now, f.dt, g_assist.last_error_yaw() / aim::kDeg, g_assist.last_error_pitch() / aim::kDeg, o.add_x,
                o.add_y, aim::yaw_of(f.fwd) / aim::kDeg, aim::pitch_of(f.fwd) / aim::kDeg,
                g_assist.snapping(f.now) ? "snap" : g_assist.tracking() ? "track" : "-");
    if (!camera_help()) return;  // LOW: the target is still chosen for the shot bend, the camera is left alone
    vx *= o.look_scale;
    vy *= o.look_scale;
    add_x = o.add_x;
    add_y = o.add_y;
}

// Periodic summary (rate limited).
void aim_assist_report() {
    const double t = seconds();
    if (t - g_last_log < (g_logs < 60 ? 10.0 : 60.0)) return;  // every 10 s for 10 minutes, then every minute
    g_last_log = t;
    ++g_logs;
    const aim::Stats& s = g_assist.stats();
    const aim::RateModel& r = g_assist.rates();
    if (rt::guest_span_backed(kManager, 4) && rt::host_ptr(kManager)[0]) ++g_native_locks;
    rt::log("aim-assist: native shot assist fed %llu, locked at report %llu", (unsigned long long)g_fed,
            (unsigned long long)g_native_locks);
    rt::log("aim-assist: strength %.2f frames %llu engaged %llu tracking %llu picks %llu snaps %llu switches %llu "
            "drops los/cone/dead %llu/%llu/%llu breakaways %llu; rays %llu hit %llu (world %llu other %llu none %llu); "
            "rad/count yaw %.5f/%.5f pitch %.5f/%.5f (samples %d/%d %d/%d); hostiles %zu",
            strength(), (unsigned long long)s.frames, (unsigned long long)s.engaged, (unsigned long long)s.tracking,
            (unsigned long long)s.picks, (unsigned long long)s.snaps, (unsigned long long)s.switches,
            (unsigned long long)s.drops_los, (unsigned long long)s.drops_cone, (unsigned long long)s.drops_dead,
            (unsigned long long)s.breakaways, (unsigned long long)g_engine.rays, (unsigned long long)g_engine.hits,
            (unsigned long long)g_engine.world_blocks, (unsigned long long)g_engine.other_blocks,
            (unsigned long long)g_engine.misses, r.rate(0, false), r.rate(0, true), r.rate(1, false), r.rate(1, true),
            r.samples(0, false), r.samples(0, true), r.samples(1, false), r.samples(1, true), g_targets.size());
}

}  // namespace shim
