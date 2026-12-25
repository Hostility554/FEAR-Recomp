// PC simulation of the F.E.A.R. 1 controller aim assist (shims/input/aim_core.h).
//
// The simulated game behaves like FEAR 1 measured on hardware: the camera turns 3/512 rad per mouse count (x0.8 while
// zoomed, MouseAimDampen), mouse down = pitch down, the camera takes the frame's input before the next read. Options:
// a different true rate (changed in-game sensitivity), extra frames of latency, variable frame time. Targets move,
// hide behind cover and die; scripted players hold ZL/ZR, steer with the stick, overshoot and break away.
#include "../../shims/input/aim_core.h"
#include "../../shims/input/look_curve.h"

#include <cstdio>
#include <deque>
#include <functional>
#include <random>
#include <string>

using namespace aim;

namespace {

struct SimTarget {
    uint32_t id;
    Vec3 pos;
    Vec3 vel;
    bool alive = true;
    std::function<bool(double)> hidden;  // line of sight blocked at time t
};

struct SimWorld : World {
    std::vector<SimTarget>* targets = nullptr;
    double t = 0;
    bool visible(uint32_t id, const Vec3&, const Vec3&) override {
        for (const SimTarget& s : *targets)
            if (s.id == id) return s.alive && !(s.hidden && s.hidden(t));
        return false;
    }
};

struct Game {
    double yaw = 0, pitch = 0;
    double r_yaw = 3.0 / 512, r_pitch = -3.0 / 512, zoom_damp = 1.0;  // hardware: ZL does not change the rate
    int latency = 0;
    std::deque<std::pair<double, double>> pending;
    Vec3 eye{0, 0, 0};
    Vec3 fwd() const { return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)}; }
    // What the assist reads: refreshed only every `stale_every` frames (1 = always fresh).
    int stale_every = 1, frame = 0;
    Vec3 seen{0, 0, 1};
    Vec3 read() {
        if (frame++ % stale_every == 0) seen = fwd();
        return seen;
    }
    void apply(double cx, double cy, bool zoom) {
        pending.push_back({cx, cy});
        while (int(pending.size()) > latency) {
            const auto c = pending.front();
            pending.pop_front();
            const double k = zoom ? zoom_damp : 1.0;
            yaw = wrap(yaw + c.first * r_yaw * k);
            pitch = std::clamp(pitch + c.second * r_pitch * k, -85 * kDeg, 85 * kDeg);
        }
    }
};

struct Input {
    double sx = 0, sy = 0;  // stick -1..1 (x right, y up)
    bool zoom = false, fire = false;
};

struct Sim {
    Game game;
    std::vector<SimTarget> targets;
    SimWorld world;
    Assist assist;
    double strength = 0.4;
    double t = 0;
    std::mt19937 rng{7};
    bool variable_dt = false;
    // History for metrics.
    std::vector<double> err_hist;  // degrees to `focus` target
    std::vector<bool> track_hist;
    uint32_t focus = 1;
    std::function<void(const Frame&, const Output&)> inspect;
    look::Curve curve;

    double error_to(uint32_t id) const {
        for (const SimTarget& s : targets)
            if (s.id == id) {
                const Vec3 chest{s.pos.x, s.pos.y + Assist::kChest, s.pos.z};
                return angle_between(game.fwd(), chest - game.eye) / kDeg;
            }
        return 999;
    }
    double signed_yaw_error(uint32_t id) const {
        for (const SimTarget& s : targets)
            if (s.id == id) {
                const Vec3 chest{s.pos.x, s.pos.y + Assist::kChest, s.pos.z};
                return wrap(yaw_of(chest - game.eye) - game.yaw) / kDeg;
            }
        return 0;
    }

    void run(double seconds, const std::function<Input(Sim&)>& player) {
        world.targets = &targets;
        std::uniform_real_distribution<double> jitter(1.0 / 60, 1.0 / 30);
        const double end = t + seconds;
        while (t < end) {
            const double dt = variable_dt ? jitter(rng) : 1.0 / 60;
            t += dt;
            world.t = t;
            for (SimTarget& s : targets)
                if (s.alive) s.pos = s.pos + Vec3{s.vel.x * dt, s.vel.y * dt, s.vel.z * dt};
            const Input in = player(*this);
            Frame f;
            f.dt = dt;
            f.now = t;
            f.eye = game.eye;
            f.fwd = game.read();
            f.stick = std::min(1.0, std::hypot(in.sx, in.sy));
            // The port's stick curve (shims/input/look_curve.h, as platform/sdl/sdl_main.cpp uses it), converted to
            // mouse counts at 3/512 rad per count. Stick up = mouse up = negative counts.
            double yaw_rate = 0, pitch_rate = 0;
            curve.rates(in.sx, in.sy, dt, 1.0, yaw_rate, pitch_rate);
            f.vx = yaw_rate / (3.0 / 512);
            f.vy = -pitch_rate / (3.0 / 512);
            f.zoom = in.zoom;
            f.fire = in.fire;
            f.strength = strength;
            for (const SimTarget& s : targets)
                if (s.alive) f.targets.push_back({s.id, s.pos});
            const Output o = assist.step(f, world);
            if (inspect) inspect(f, o);
            const double cx = f.vx * o.look_scale * dt + o.add_x, cy = f.vy * o.look_scale * dt + o.add_y;
            assist.delivered(cx, cy);
            game.apply(cx, cy, in.zoom);
            err_hist.push_back(error_to(focus));
            track_hist.push_back(assist.tracking());
        }
    }
    void clear_hist() {
        err_hist.clear();
        track_hist.clear();
    }
    double max_err_after(size_t from) const {
        double m = 0;
        for (size_t i = from; i < err_hist.size(); ++i) m = std::max(m, err_hist[i]);
        return m;
    }
    bool tracked_throughout(size_t from) const {
        for (size_t i = from; i < track_hist.size(); ++i)
            if (!track_hist[i]) return false;
        return true;
    }
};

// Place a target at (yaw, pitch) degrees and distance from the origin camera.
Vec3 at(double yaw_deg, double pitch_deg, double dist) {
    const double y = yaw_deg * kDeg, p = pitch_deg * kDeg;
    return {std::sin(y) * std::cos(p) * dist, std::sin(p) * dist - Assist::kChest, std::cos(y) * std::cos(p) * dist};
}

int fails = 0, passes = 0;
void check(bool ok, const char* name, const std::string& detail) {
    std::printf("%s %-58s %s\n", ok ? "PASS" : "FAIL", name, detail.c_str());
    (ok ? passes : fails)++;
}
std::string fmt(const char* f, double a = 0, double b = 0, double c = 0) {
    char buf[200];
    std::snprintf(buf, sizeof buf, f, a, b, c);
    return buf;
}

}  // namespace

// Runs every scenario at one strength (cones scale with 0.5 + 0.5 s, so targets are placed relative to them).
void suite(double strength, const char* level) {
    std::printf("\n== %s (strength %.2f)\n", level, strength);
    const double w = 0.5 + 0.5 * strength;
    auto name = [&](const char* n) { static std::string buf; buf = std::string(level) + " " + n; return buf.c_str(); };
    auto mk = [&](Sim& s) { s.strength = strength; };
    // S1: no input -> the view never moves, even with a target next to the crosshair.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(3, 0, 1500), {}, true, {}});
        s.run(2.0, [](Sim&) { return Input{}; });
        check(std::fabs(s.game.yaw) < 1e-9 && std::fabs(s.game.pitch) < 1e-9, name("S1 idle: no drift"),
              fmt("yaw %.4f deg", s.game.yaw / kDeg));
    }
    // S2: fresh ZL snaps onto a target at 80 % of the snap cone.
    {
        Sim s; mk(s);
        const double a = 0.8 * 20 * w;
        s.targets.push_back({1, at(a, 2, 1500), {}, true, {}});
        s.run(0.1, [](Sim&) { return Input{}; });
        s.clear_hist();
        s.run(0.6, [](Sim&) { Input i; i.zoom = true; return i; });
        const size_t settle = size_t((0.055 + 0.15 * (1 - strength) + 0.1) * 60);
        check(s.max_err_after(settle) < 0.5 && s.assist.stats().snaps == 1, name("S2 ZL snap onto target, error < 0.5 deg"),
              fmt("target %.1f deg, max error after snap %.3f deg", a, s.max_err_after(settle)));
    }
    // S2b: ZL with the nearest enemy outside the snap cone does not move the view.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(22 * w + 3, 0, 1500), {}, true, {}});
        s.run(0.6, [](Sim&) { Input i; i.zoom = true; return i; });
        check(std::fabs(s.game.yaw) < 1e-9, name("S2b ZL with no target in the snap cone: view untouched"),
              fmt("yaw %.4f deg", s.game.yaw / kDeg));
    }
    // S3: holding ZL follows a strafing target (~11 deg/s) with no stick input.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(0.6 * 20 * w, 0, 1500), {300, 0, 0}, true, {}});
        s.run(3.0, [](Sim&) { Input i; i.zoom = true; return i; });
        const size_t settle = size_t(0.6 * 60);
        const double limit = strength < 0.3 ? 4.0 : 1.5;
        check(s.max_err_after(settle) < limit && s.tracked_throughout(settle), name("S3 ZL follow strafing target (11 deg/s)"),
              fmt("max error %.3f deg after 0.6 s", s.max_err_after(settle)));
    }
    // S4: ZR alone picks up a nearby target without a snap and centres it without overshoot.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(0.6 * 10 * w, 0, 1200), {}, true, {}});
        double min_signed = 1e9;
        s.run(2.0, [&](Sim& sim) { Input i; i.fire = true; min_signed = std::min(min_signed, sim.signed_yaw_error(1)); return i; });
        check(s.err_hist.back() < 1.0 && min_signed > -0.5 && s.assist.stats().snaps == 0,
              name("S4 ZR pick-up: centres, no snap, no overshoot"),
              fmt("final error %.3f deg, overshoot %.3f deg", s.err_hist.back(), std::max(0.0, -min_signed)));
    }
    // S5: stick-only steering toward a target slows down near it and does not fly past.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(10, 0, 1500), {}, true, {}});
        double min_signed = 1e9;
        s.run(2.0, [&](Sim& sim) {
            Input i;
            const double e = sim.signed_yaw_error(1);
            i.sx = e > 0.3 ? 0.35 : 0.0;
            min_signed = std::min(min_signed, e);
            return i;
        });
        check(min_signed > -1.0, name("S5 stick-only approach: no fly-by"),
              fmt("overshoot %.3f deg, final error %.3f deg", std::max(0.0, -min_signed), s.err_hist.back()));
    }
    // S6: full stick away breaks the lock immediately.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(4, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        const bool was = s.assist.tracking();
        s.run(0.1, [](Sim&) { Input i; i.zoom = true; i.sx = -1.0; return i; });
        check(was && !s.assist.tracking(), name("S6 full stick away breaks the lock"), "");
    }
    // S7: a steady 60 % push away gets the player off the target within 0.5 s.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(2, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; i.sx = -0.6; return i; });
        check(!s.assist.tracking() && s.error_to(1) > 10, name("S7 60 % push away escapes within 0.5 s"),
              fmt("%.2f deg from target", s.error_to(1)));
    }
    // S8: a lagging, overshooting human tracking a strafing target keeps the lock.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(3, 0, 1500), {-260, 0, 0}, true, {}});
        s.run(0.3, [](Sim&) { Input i; i.zoom = true; return i; });
        s.clear_hist();
        double lag_e = 0;
        s.run(3.0, [&](Sim& sim) {
            Input i;
            i.zoom = true;
            lag_e += (sim.signed_yaw_error(1) - lag_e) * 0.12;
            i.sx = std::clamp(lag_e * 0.6, -0.8, 0.8);
            return i;
        });
        check(s.tracked_throughout(0), name("S8 lagging human tracking never drops the lock"),
              fmt("max error %.3f deg", s.max_err_after(0)));
    }
    // S9: a target that dies is dropped and never picked up again.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(3, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        const bool was = s.assist.tracking();
        s.targets[0].alive = false;
        s.run(1.0, [](Sim&) { Input i; i.zoom = true; return i; });
        check(was && !s.assist.tracking(), name("S9 dead target dropped, not re-acquired"), "");
    }
    // S10: brief cover keeps the lock, longer cover drops it, hidden targets are never picked.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(3, 0, 1500), {}, true, [](double t) { return t > 0.6 && t < 0.75; }});
        s.run(1.0, [](Sim&) { Input i; i.zoom = true; return i; });
        const bool kept = s.assist.tracking() && s.assist.stats().drops_los == 0;
        Sim h; mk(h);
        h.targets.push_back({1, at(3, 0, 1500), {}, true, [](double t) { return t > 0.6 && t < 1.2; }});
        h.run(1.0, [](Sim&) { Input i; i.zoom = true; return i; });
        Sim n; mk(n);
        n.targets.push_back({1, at(3, 0, 1500), {}, true, [](double) { return true; }});
        n.run(1.0, [](Sim&) { Input i; i.zoom = true; return i; });
        check(kept && !h.assist.tracking() && n.assist.stats().picks == 0,
              name("S10 cover: 150 ms kept, 600 ms dropped, hidden never picked"), "");
    }
    // S11: no switching to another target while tracking; a fresh ZL picks the one at the crosshair.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(3, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        s.targets.push_back({2, at(-2, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        const bool stayed = s.assist.target() == 1;
        s.run(0.1, [](Sim&) { return Input{}; });
        s.game.yaw = -1.5 * kDeg;
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        check(stayed && s.assist.target() == 2, name("S11 no auto-switch; fresh ZL picks the target at the crosshair"),
              fmt("stayed %.0f, now %.0f", stayed, double(s.assist.target())));
    }
    // S12: changed in-game sensitivity (true rate x1.3 / x0.7): after normal turning, snaps stay accurate.
    for (double k : {1.3, 0.7}) {
        Sim s; mk(s);
        s.game.r_yaw *= k;
        s.game.r_pitch *= k;
        s.run(1.5, [](Sim& sim) { Input i; i.sx = std::sin(sim.t * 3) * 0.6; i.sy = std::cos(sim.t * 2) * 0.4; return i; });
        s.run(0.3, [](Sim&) { return Input{}; });
        s.targets.push_back({1, at(s.game.yaw / kDeg + 0.6 * 20 * w, s.game.pitch / kDeg + 2, 1500), {}, true, {}});
        s.clear_hist();
        s.run(0.6, [](Sim&) { Input i; i.zoom = true; return i; });
        const size_t settle = size_t(0.35 * 60);
        check(s.max_err_after(settle) < 1.0, name(k > 1 ? "S12a true rate x1.3: snap accurate" : "S12b true rate x0.7: snap accurate"),
              fmt("max error %.3f deg (yaw rate est %.5f)", s.max_err_after(settle), s.assist.rates().rate(0, false)));
    }
    // S13: one extra frame of latency: ZL follow stays stable (no oscillation).
    {
        Sim s; mk(s);
        s.game.latency = 1;
        s.targets.push_back({1, at(0.5 * 20 * w, 0, 1500), {250, 0, 0}, true, {}});
        s.run(3.0, [](Sim&) { Input i; i.zoom = true; return i; });
        const size_t settle = size_t(0.6 * 60);
        int flips = 0;
        double prev = 0;
        for (size_t i = settle; i + 1 < s.err_hist.size(); ++i) {
            const double d = s.err_hist[i + 1] - s.err_hist[i];
            if (prev != 0 && (d > 0) != (prev > 0) && std::fabs(d) > 0.05) ++flips;
            if (d != 0) prev = d;
        }
        const double limit = strength < 0.3 ? 4.0 : 2.0;
        check(s.max_err_after(settle) < limit && flips < 20, name("S13 one frame latency: stable follow"),
              fmt("max error %.3f deg, direction flips %.0f", s.max_err_after(settle), flips));
    }
    // S14: no targets: output is exactly the player's input.
    {
        Sim s; mk(s);
        s.run(1.0, [&](Sim&) { Input i; i.zoom = true; i.fire = true; i.sx = 0.5; return i; });
        const bool clean = s.assist.stats().tracking == 0 && std::fabs(s.game.yaw - wrap(std::pow((0.5 - 0.168) / (0.92 - 0.168), 2) * 2.8)) < 0.02;
        check(clean, name("S14 no targets: input untouched"), fmt("yaw %.3f deg", s.game.yaw / kDeg));
    }
    // S15: two targets at similar angles: the near one wins.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(4, 0, 3000), {}, true, {}});
        s.targets.push_back({2, at(4.5, 0, 500), {}, true, {}});
        s.run(0.3, [](Sim&) { Input i; i.zoom = true; return i; });
        check(s.assist.target() == 2, name("S15 near enemy preferred over far one at similar angle"),
              fmt("picked %.0f", double(s.assist.target())));
    }
    // S16: variable frame time 30-60 fps: ZL follow stable.
    {
        Sim s; mk(s);
        s.variable_dt = true;
        s.targets.push_back({1, at(0.5 * 20 * w, 2, 1500), {-200, 30, 0}, true, {}});
        s.run(3.0, [](Sim&) { Input i; i.zoom = true; return i; });
        const size_t settle = size_t(0.6 * 45);
        const double limit = strength < 0.3 ? 4.0 : 2.0;
        check(s.max_err_after(settle) < limit, name("S16 variable frame time: stable follow"),
              fmt("max error %.3f deg", s.max_err_after(settle)));
    }
    // S17: locked on A, the player steers (50 %) toward B 8 deg away: reaches B and ends up on B.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(0, 0, 1500), {}, true, {}});
        s.targets.push_back({2, at(-8, 0, 1500), {}, true, {}});
        s.run(0.5, [](Sim&) { Input i; i.zoom = true; return i; });
        const bool on_a = s.assist.target() == 1;
        s.focus = 2;
        s.clear_hist();
        s.run(2.0, [&](Sim& sim) {
            Input i;
            i.zoom = true;
            const double e = sim.signed_yaw_error(2);
            i.sx = std::fabs(e) > 1.0 ? (e > 0 ? 0.5 : -0.5) : 0.0;  // push toward B, release once there
            return i;
        });
        check(on_a && s.err_hist.back() < 1.5 && s.assist.target() == 2, name("S17 steering from A to B 8 deg away works"),
              fmt("final error to B %.3f deg, target %.0f", s.err_hist.back(), double(s.assist.target())));
    }
    // S19: first ZL snaps of a session, before any rate samples, whatever ZL does to the true rate (x1.0 as measured
    // on hardware, x0.8 if the game did dampen): overshoot stays small and the crosshair settles on the target.
    for (double damp : {1.0, 0.8}) {
        Sim s; mk(s);
        s.game.zoom_damp = damp;
        const double a = 0.8 * 20 * w;
        s.targets.push_back({1, at(a, 3, 1500), {}, true, {}});
        double min_signed = 1e9;
        s.run(0.8, [&](Sim& sim) { Input i; i.zoom = true; min_signed = std::min(min_signed, sim.signed_yaw_error(1)); return i; });
        const double overshoot = std::max(0.0, -min_signed);
        check(overshoot < 0.1 * a + 0.3 && s.err_hist.back() < 0.6,
              name(damp == 1.0 ? "S19a first ZL snap, ZL rate x1.0: no big overshoot" : "S19b first ZL snap, ZL rate x0.8: no big overshoot"),
              fmt("target %.1f deg, overshoot %.2f deg, final %.2f deg", a, overshoot, s.err_hist.back()));
    }
    // S20: input-to-camera latency of 0-3 frames: the ZL snap does not overshoot and the follow stays on a strafing
    // target (closed-loop snaps overshot 1.3-12 deg here: the hardware "unpredictable crosshair" with ZL).
    for (int lat = 0; lat <= 3; ++lat) {
        Sim s; mk(s);
        s.game.latency = lat;
        const double a = 0.6 * 20 * w;
        s.targets.push_back({1, at(a, 2, 1500), {}, true, {}});
        double min_signed = 1e9;
        s.run(1.2, [&](Sim& sim) { Input i; i.zoom = true; min_signed = std::min(min_signed, sim.signed_yaw_error(1)); return i; });
        const double overshoot = std::max(0.0, -min_signed);
        Sim f; mk(f);
        f.game.latency = lat;
        f.targets.push_back({1, at(0.4 * 20 * w, 0, 1500), {300, 0, 0}, true, {}});
        f.run(3.0, [](Sim&) { Input i; i.zoom = true; return i; });
        const double follow = f.max_err_after(60);
        const double limit = strength < 0.3 ? 4.0 : 2.0;
        char nm[96];
        std::snprintf(nm, sizeof nm, "S20 latency %d frames: snap without overshoot, stable follow", lat);
        check(overshoot < 0.5 && s.err_hist.back() < 0.6 && follow < limit, name(nm),
              fmt("snap %.1f deg overshoot %.2f, follow max error %.2f deg", a, overshoot, follow));
    }
    // S21: the camera reading refreshes only every 15 frames (as the manager globals did while zoomed): ZL on a
    // strafing target never runs away from it.
    {
        Sim s; mk(s);
        s.game.stale_every = 15;
        s.targets.push_back({1, at(0.4 * 20 * w, 0, 1500), {200, 0, 0}, true, {}});
        double worst = 0;
        s.run(3.0, [&](Sim& sim) { Input i; i.zoom = true; worst = std::max(worst, sim.error_to(1)); return i; });
        check(worst < 0.4 * 20 * w + 3.0 && s.err_hist.back() < 6.0, name("S21 stale camera reading: no runaway"),
              fmt("worst error %.2f deg, final %.2f deg", worst, s.err_hist.back()));
    }
    // S18: slow precise aim (20 % stick) near a target is not fought by the assist.
    {
        Sim s; mk(s);
        s.targets.push_back({1, at(1.0, 0, 1500), {}, true, {}});
        s.run(0.4, [](Sim&) { Input i; i.zoom = true; return i; });
        const double before = s.game.yaw;
        s.run(1.0, [](Sim&) { Input i; i.zoom = true; i.sx = -0.3; return i; });
        const double moved = (before - s.game.yaw) / kDeg;
        check(moved > 3.0, name("S18 30 % stick away from a locked target still moves the view"),
              fmt("moved %.2f deg in 1 s", moved));
    }
}

// Randomised episodes: invariants that must hold whatever the player and the targets do.
void fuzz() {
    std::printf("\n== fuzz\n");
    std::mt19937 rng(12345);
    std::uniform_real_distribution<double> u(0, 1);
    int bad_finite = 0, bad_idle = 0, bad_cap = 0, bad_break = 0, bad_dead = 0;
    uint64_t frames = 0, tracking = 0;
    for (int ep = 0; ep < 2000; ++ep) {
        Sim s;
        s.strength = u(rng) < 0.33 ? 0.15 : u(rng) < 0.5 ? 0.4 : 0.95;
        s.variable_dt = u(rng) < 0.5;
        s.game.latency = int(u(rng) * 4);  // 0-3 frames of input-to-camera latency
        const double k = 0.6 + 0.8 * u(rng);  // true sensitivity relative to the default
        s.game.r_yaw *= k;
        s.game.r_pitch *= k;
        const int n = 1 + int(u(rng) * 5);
        for (int i = 0; i < n; ++i) {
            const double y = (u(rng) - 0.5) * 60, p = (u(rng) - 0.5) * 20, d = 200 + u(rng) * 3500;
            const Vec3 vel{(u(rng) - 0.5) * 600, (u(rng) - 0.5) * 60, (u(rng) - 0.5) * 600};
            const double h0 = u(rng) * 4, h1 = h0 + u(rng) * 1.5;
            const bool flicker = u(rng) < 0.5;
            s.targets.push_back({uint32_t(i + 1), at(y, p, d), vel, true,
                                 [h0, h1, flicker](double t) { return flicker && t > h0 && t < h1; }});
        }
        const double death_t = u(rng) * 4;
        const uint32_t victim = 1 + uint32_t(u(rng) * n);
        // Player: piecewise random inputs every 0.1-0.6 s.
        Input cur;
        double next_change = 0;
        std::mt19937 prng(ep);
        s.inspect = [&](const Frame& f, const Output& o) {
            ++frames;
            tracking += s.assist.tracking();
            if (!std::isfinite(o.add_x) || !std::isfinite(o.add_y) || !std::isfinite(o.look_scale)) ++bad_finite;
            const bool engaged = f.zoom || f.fire || f.stick >= 0.16;
            if (!engaged && (o.add_x != 0 || o.add_y != 0 || o.look_scale != 1)) ++bad_idle;
            if (f.stick > 0.90 && (o.add_x != 0 || o.add_y != 0)) ++bad_break;
            const double ry = std::fabs(s.assist.rates().rate(0, f.zoom)), rp = std::fabs(s.assist.rates().rate(1, f.zoom));
            const double cap = 6.0 * std::max(std::clamp(f.dt, 0.0, 0.1), 1.0 / 240) * 1.0001;
            if (std::fabs(o.add_x) * ry > cap || std::fabs(o.add_y) * rp > cap) ++bad_cap;
            if (s.assist.tracking()) {
                bool alive = false;
                for (const Target& t : f.targets) alive |= t.id == s.assist.target();
                if (!alive) ++bad_dead;
            }
        };
        s.run(5.0, [&](Sim& sim) {
            if (sim.t >= death_t && victim <= sim.targets.size()) sim.targets[victim - 1].alive = false;
            if (sim.t >= next_change) {
                std::uniform_real_distribution<double> pu(0, 1);
                next_change = sim.t + 0.1 + pu(prng) * 0.5;
                cur.zoom = pu(prng) < 0.5;
                cur.fire = pu(prng) < 0.3;
                const double mag = pu(prng) < 0.3 ? 0.0 : pu(prng);
                const double ang = pu(prng) * 2 * kPi;
                cur.sx = mag * std::cos(ang);
                cur.sy = mag * std::sin(ang) * 0.5;
            }
            return cur;
        });
    }
    char buf[200];
    std::snprintf(buf, sizeof buf, "%llu frames, tracking %.1f %%", (unsigned long long)frames, 100.0 * double(tracking) / double(frames));
    check(bad_finite == 0, "F1 outputs always finite", buf);
    check(bad_idle == 0, "F2 nothing happens when the player is not aiming", std::to_string(bad_idle) + " frames");
    check(bad_break == 0, "F3 stick past 90 % never fought", std::to_string(bad_break) + " frames");
    check(bad_cap == 0, "F4 assist turn rate within 6 rad/s", std::to_string(bad_cap) + " frames");
    check(bad_dead == 0, "F5 never tracks a dead / missing target", std::to_string(bad_dead) + " frames");
}

// The right-stick curve on its own.
void curve_tests() {
    std::printf("\n== look curve\n");
    look::Curve c;
    double y, p;
    c.rates(0.15, 0, 1.0 / 60, 1.0, y, p);
    const bool dead = y == 0 && p == 0;
    double prev = 0;
    bool mono = true;
    for (double m = 0.17; m <= 1.0; m += 0.01) {
        look::Curve t;
        t.rates(m, 0, 1.0 / 60, 1.0, y, p);
        if (y + 1e-12 < prev) mono = false;
        prev = y;
    }
    look::Curve full;
    full.rates(1.0, 0, 1.0 / 60, 1.0, y, p);
    const double first = y;
    for (int i = 0; i < 60; ++i) full.rates(1.0, 0, 1.0 / 60, 1.0, y, p);
    const double boosted = y;
    look::Curve d1, d2;
    double ya, pa, yb, pb;
    d1.rates(0.7, 0.7, 1.0 / 60, 1.0, ya, pa);
    d2.rates(0.99, 0, 1.0 / 60, 1.0, yb, pb);
    const double diag = std::hypot(ya, pa / look::Curve::kVertical), straight = yb;
    look::Curve sp;
    sp.rates(0.6, 0, 1.0 / 60, 1.5, y, p);
    look::Curve sp1;
    double y1, p1;
    sp1.rates(0.6, 0, 1.0 / 60, 1.0, y1, p1);
    check(dead, "C1 dead zone", "");
    check(mono, "C2 speed grows with deflection", "");
    check(std::fabs(first - 2.8) < 1e-9 && std::fabs(boosted - 2.8 * 1.6) < 1e-9, "C3 full stick 2.8 rad/s, x1.6 after holding",
          fmt("%.3f -> %.3f rad/s", first, boosted));
    check(std::fabs(diag - straight) < 1e-6, "C4 diagonal not faster than straight", fmt("%.4f vs %.4f", diag, straight));
    check(std::fabs(y - 1.5 * y1) < 1e-9, "C5 LOOK SPEED scales the speed", "");
}

int main() {
    curve_tests();
    fuzz();
    suite(0.15, "LOW     ");
    suite(0.40, "STANDARD");
    suite(0.95, "HIGH    ");
    std::printf("\ntest_aim_assist: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
