// Controller aim assist core for the F.E.A.R. 1 port: pure logic, no guest memory, so it is unit-tested on the PC
// (tests/runtime/test_aim_assist.cpp simulates FEAR's camera, targets and players). shims/input/aim_assist.cpp feeds
// it from the game: camera, alive hostile characters, line of sight, and turns its output into mouse counts.
//
// What FEAR 1 does with the mouse (measured, GameClient): the Yaw/Pitch bindings read the mouse X/Y axis value
// (count + 256) / 512 with Scale 3 and Offset -1.5 (profiledatabase/Defaults), i.e. 3/512 rad per count, scaled by
// state dampers (MouseAimDampen 0.8 while aiming down the sights, MouseMeleeDampen 0.6, MouseSloMoDampen 1). Mouse
// down = pitch down. Measured on hardware: holding ZL does not change the rate on this port. The port's precise-axis
// hook makes fractional counts reach the game exactly.
//
// Behaviour (built on the FEAR 2 port's assist, made robust after hardware feedback "drifts off target, locks on
// random things"):
//   - Engagement: the assist acts only while the player aims: ZL (zoom) held, ZR (fire) held, or the right stick
//     past 16 %. Letting go of everything releases the target: the view never moves on its own.
//   - Acquisition: a fresh ZL press picks the best visible target within 20 deg x (0.5 + 0.5 s) and snaps onto it in
//     0.055 + 0.15 (1 - s) s (FEAR 2). Otherwise targets are picked up within 14 (ZL) / 10 (ZR) / 7 (stick) deg
//     x (0.5 + 0.5 s), without a snap. Best = smallest angle + distance / 400 units (closer enemies win ties).
//     The snap is open loop (planned once, delivered over the snap time, then 0.15 s to land): robust to the
//     input-to-camera latency that made closed-loop snaps overshoot and wobble on hardware.
//   - Targets: alive hostile characters only (the glue filters); line of sight required to acquire, a tracked target
//     is dropped after two failed checks (~200 ms) or when it leaves 22 (ZL) / 11 deg x (0.5 + 0.5 s). No switching
//     to another target while tracking, except on a fresh ZL press.
//   - Following: the view moves with the target's angular motion (feed-forward) plus a centring pull with time
//     constant max(0.1, 0.032 + 0.15 (1 - s)) s while ZL/ZR is held (three times softer with the stick alone).
//   - Slowdown: look speed max(0.24, 1 - s) on the target, easing back to 1 at the edge of the keep cone.
//   - Player intent wins: steering away (stick out of its dead zone) removes the slowdown and the pull at once;
//     steering away for 0.15 s once the target is 3 deg x (0.5 + 0.5 s) off abandons it (not picked up again for
//     2 s unless the player comes back within 1.5 deg or presses ZL); moving the crosshair onto another enemy
//     (under half the current error, within 2.5 deg x (0.5 + 0.5 s)) switches to it. Stick past 90 % breaks away.
//   - Radians per count: 3/512 (yaw +, pitch -), refined by the median of measured samples per state (zoomed uses
//     the unzoomed value until it has its own), clamped to 0.25x..4x of the default (changed in-game sensitivity).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace aim {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
// LithTech: X right, Y up, Z forward.
inline double yaw_of(const Vec3& d) { return std::atan2(d.x, d.z); }
inline double pitch_of(const Vec3& d) {
    const double l = length(d);
    return l > 0 ? std::asin(std::clamp(d.y / l, -1.0, 1.0)) : 0.0;
}
inline double wrap(double a) {
    while (a > kPi) a -= 2 * kPi;
    while (a < -kPi) a += 2 * kPi;
    return a;
}
inline double angle_between(const Vec3& a, const Vec3& b) {
    const double la = length(a), lb = length(b);
    if (!(la > 0) || !(lb > 0)) return kPi;
    return std::acos(std::clamp(dot(a, b) / (la * lb), -1.0, 1.0));
}

// One alive hostile character this frame.
struct Target {
    uint32_t id = 0;   // engine object handle
    Vec3 pos;          // object position (centre of the character)
};

// What the core asks the game.
struct World {
    virtual ~World() = default;
    // True when a ray from `eye` to `point` hits object `id` first.
    virtual bool visible(uint32_t id, const Vec3& eye, const Vec3& point) = 0;
};

struct Frame {
    double dt = 0;           // seconds since the previous state read
    double now = 0;          // seconds, monotonic
    Vec3 eye;                // camera position
    Vec3 fwd;                // camera forward (unit)
    double stick = 0;        // right-stick deflection 0..1
    double vx = 0, vy = 0;   // stick look velocity, counts/s (before slowdown)
    bool zoom = false;       // ZL held (aim down the sights)
    bool fire = false;       // ZR held
    double strength = 0.4;   // Quick Settings AIM ASSIST: 0.15 / 0.40 / 0.95
    bool learn = true;       // false while something other than mouse counts turns the camera (native stick look)
    std::vector<Target> targets;
};

struct Output {
    double look_scale = 1;        // multiply the stick velocity
    double add_x = 0, add_y = 0;  // extra counts this frame (snap / follow)
};

// Radians per mouse count, per axis and zoom state: median of recent samples, default 3/512 and x0.8 zoomed.
class RateModel {
public:
    static constexpr double kBase = 3.0 / 512.0;
    // Hardware (run 35): holding ZL does NOT slow the camera on this port (zoomed yaw 0.00577 vs 0.0057 unzoomed);
    // the old 0.8 assumption (MouseAimDampen) made every ZL snap overshoot by ~25 %. Zoomed uses the unzoomed rate
    // until enough zoomed samples exist.
    static constexpr double kZoom = 1.0;
    double rate(int axis, bool zoom) const {
        const double def = (axis == 0 ? kBase : -kBase) * (zoom ? kZoom : 1.0);
        const Bucket& b = buckets_[axis][zoom];
        if (b.n >= 8) return clamp_rate(b.median(), def);
        const Bucket& u = buckets_[axis][0];
        if (zoom && u.n >= 5) return clamp_rate(u.median() * kZoom, def);
        return def;
    }
    // One measured sample: `turn` radians for `counts` counts on one axis.
    void add(int axis, bool zoom, double turn, double counts) {
        if (std::fabs(counts) < 3) return;
        const double v = turn / counts;
        const double def = (axis == 0 ? kBase : -kBase) * (zoom ? kZoom : 1.0);
        if (!std::isfinite(v) || (v > 0) != (def > 0)) return;
        if (std::fabs(v) < std::fabs(def) * 0.25 || std::fabs(v) > std::fabs(def) * 4) return;
        buckets_[axis][zoom].push(v);
    }
    int samples(int axis, bool zoom) const { return buckets_[axis][zoom].n; }

private:
    struct Bucket {
        std::array<double, 31> v{};
        int n = 0, next = 0;
        void push(double x) {
            v[next] = x;
            next = (next + 1) % int(v.size());
            n = std::min(n + 1, int(v.size()));
        }
        double median() const {
            std::array<double, 31> s{};
            std::copy(v.begin(), v.begin() + n, s.begin());
            std::nth_element(s.begin(), s.begin() + n / 2, s.begin() + n);
            return s[n / 2];
        }
    };
    static double clamp_rate(double v, double def) {
        const double lo = std::fabs(def) * 0.25, hi = std::fabs(def) * 4;
        const double m = std::clamp(std::fabs(v), lo, hi);
        return def > 0 ? m : -m;
    }
    Bucket buckets_[2][2];
};

struct Stats {
    uint64_t frames = 0, engaged = 0, tracking = 0, picks = 0, snaps = 0, drops_los = 0, drops_cone = 0,
             drops_dead = 0, breakaways = 0, switches = 0, los_checks = 0, los_hits = 0;
};

class Assist {
public:
    static constexpr double kRange = 3200.0, kMinRange = 40.0;
    static constexpr double kChest = 24.0;  // aim point above the object centre; falls back to the centre

    // Counts the game received from the last state read (exact), for the rate model.
    void delivered(double dx, double dy) {
        acc_x_ += dx;
        acc_y_ += dy;
    }

    Output step(const Frame& f, World& world) {
        Output out;
        ++stats_.frames;
        observe(f);
        const double s = std::clamp(f.strength, 0.0, 1.0);
        const bool pressed = f.zoom && !zoom_held_;
        zoom_held_ = f.zoom;
        const bool engaged = f.zoom || f.fire || f.stick >= 0.16;
        if (s <= 0 || f.stick > 0.90 || !engaged) {
            if (target_ && f.stick > 0.90) ++stats_.breakaways;
            release();
            return out;
        }
        ++stats_.engaged;
        const double widen = 0.5 + 0.5 * s;
        const double keep_cone = (f.zoom ? 22.0 : 11.0) * widen * kDeg;
        const double acq_cone = (pressed ? 20.0 : f.zoom ? 14.0 : f.fire ? 10.0 : 7.0) * widen * kDeg;

        // Validate or replace the target.
        if (pressed) {
            release_target();
            next_pick_ = 0;
            cooldown_until_ = 0;
            abandoned_ = 0;
        }
        if (target_ && !validate(f, world, keep_cone)) release_target();
        // The player moved the crosshair onto another enemy: follow the player (no snap).
        if (target_ && snap_left_ <= 0 && f.now >= next_switch_) {
            next_switch_ = f.now + 0.1;
            switch_to_closer(f, world, widen);
        }
        if (!target_ && f.now >= next_pick_ && f.now >= cooldown_until_) {
            next_pick_ = f.now + 0.04;
            pick(f, world, acq_cone);
            if (target_) {
                ++stats_.picks;
                if (pressed) {
                    snap_left_ = 0.055 + 0.15 * (1.0 - s);
                    snap_plan_ = true;  // the turn is planned below, once the error is known
                    ++stats_.snaps;
                }
            }
        }
        if (!target_) return out;
        ++stats_.tracking;

        // Error to the aim point.
        const Vec3 dir = point_ - f.eye;
        const double cam_yaw = yaw_of(f.fwd), cam_pitch = pitch_of(f.fwd);
        const double t_yaw = yaw_of(dir), t_pitch = pitch_of(dir);
        const double ey = wrap(t_yaw - cam_yaw), ep = t_pitch - cam_pitch;
        const double err = angle_between(f.fwd, dir);
        dbg_ey_ = ey;
        dbg_ep_ = ep;

        // Where is the player steering relative to the target? cos of the angle between the stick and the
        // correction direction, in count space (1 = straight at the target, -1 = straight away).
        const double ry = rates_.rate(0, f.zoom), rp = rates_.rate(1, f.zoom);
        const double cx = ey / ry, cy = ep / rp;
        const double vlen = std::hypot(f.vx, f.vy), clen = std::hypot(cx, cy);
        const double steer = (vlen > 0 && clen > 0) ? (f.vx * cx + f.vy * cy) / (vlen * clen) : 0.0;
        const bool steering = vlen > 0 && f.stick >= 0.18;  // stick out of its dead zone
        const bool away = steering && steer < -0.2;          // pushing away: the player wants something else
        const bool sideways = steering && !away && steer < 0.2;
        // Player intent wins: steering away for 0.15 s once the target is a few degrees off abandons it (small
        // overshoots while tracking do not count). It is not picked up again for 2 s unless the player comes back
        // onto it (within 1.5 deg) or presses ZL again.
        if (away && err > 3.0 * widen * kDeg) {
            away_time_ += f.dt;
            if (away_time_ >= 0.15) {
                ++stats_.breakaways;
                abandoned_ = target_;
                abandoned_until_ = f.now + 2.0;
                release_target();
                return out;
            }
        } else {
            away_time_ = std::max(0.0, away_time_ - f.dt);
        }

        // Slowdown, strongest on the target; none while steering away (the player must be able to leave).
        const double full = std::max(0.24, 1.0 - s);
        const double edge = std::clamp((err - 1.5 * kDeg) / std::max(keep_cone - 1.5 * kDeg, 1e-6), 0.0, 1.0);
        out.look_scale = away ? 1.0 : full + (1.0 - full) * edge;

        // Target angular velocity (world directions, so camera turns do not count), smoothed.
        const double step = std::clamp(f.dt, 0.0, 0.1);
        if (have_prev_dir_ && step > 0) {
            const double wy = wrap(t_yaw - prev_t_yaw_) / step, wp = (t_pitch - prev_t_pitch_) / step;
            const double a = 1.0 - std::exp(-step / 0.08);
            w_yaw_ += (std::clamp(wy, -6.0, 6.0) - w_yaw_) * a;
            w_pitch_ += (std::clamp(wp, -6.0, 6.0) - w_pitch_) * a;
        }
        prev_t_yaw_ = t_yaw;
        prev_t_pitch_ = t_pitch;
        have_prev_dir_ = true;

        // Turn this frame (radians).
        // Snap: open loop. The whole turn is planned once on the fresh ZL press and delivered over the snap time;
        // the measured error is not used meanwhile, so input-to-camera latency cannot make it overshoot (closed
        // loop, 1 frame of latency overshot a 10 deg snap by 1.3-4 deg, 3 frames by 7-12 deg: the hardware "moves
        // unpredictably / drifts off" with ZL). Afterwards the centring waits 0.15 s for the turn to land.
        double turn_y, turn_p;
        if (snap_plan_) {
            snap_plan_ = false;
            snap_rem_y_ = ey;
            snap_rem_p_ = ep;
        }
        const double cap = 6.0 * std::max(step, 1.0 / 240);  // never more than 6 rad/s from the assist
        if (snap_left_ > 0) {
            const double share = step >= snap_left_ ? 1.0 : step / snap_left_;
            snap_left_ = std::max(0.0, snap_left_ - step);
            turn_y = std::clamp(snap_rem_y_ * share, -cap, cap);
            turn_p = std::clamp(snap_rem_p_ * share, -cap, cap);
            snap_rem_y_ -= turn_y;
            snap_rem_p_ -= turn_p;
            if (snap_left_ <= 0) settle_until_ = f.now + 0.15;
            turn_y += w_yaw_ * step * s;  // keep up with the target while snapping
            turn_p += w_pitch_ * step * s;
        } else {
            double tau = std::max(0.1, 0.032 + 0.15 * (1.0 - s));  // >= 0.1 s: robust to a few frames of latency
            if (!f.zoom && !f.fire) tau *= 3.0;  // stick-only: gentler, the player keeps control
            double share = err < 0.25 * kDeg ? 0.0 : 1.0 - std::exp(-step / tau);
            double follow = s;
            if (f.now < settle_until_) share = 0.0;  // the snap is still landing
            // Stale view: movement was sent but the camera reading has not changed for 3 frames. Do not keep
            // correcting an error that may already be fixed (hardware run 36: manager globals froze while zoomed).
            if (same_fwd_ >= 3 && std::fabs(acc_x_) + std::fabs(acc_y_) > 1.0) share = follow = 0.0;
            if (away) share = follow = 0.0;  // yield completely while the player steers away
            else if (sideways) share *= 0.5, follow *= 0.5;
            turn_y = ey * share + w_yaw_ * step * follow;
            turn_p = ep * share + w_pitch_ * step * follow;
        }
        turn_y = std::clamp(turn_y, -cap, cap);
        turn_p = std::clamp(turn_p, -cap, cap);
        out.add_x = turn_y / ry;
        out.add_y = turn_p / rp;
        return out;
    }

    bool tracking() const { return target_ != 0; }
    const Vec3& aim_point() const { return point_; }
    bool snapping(double now) const { return target_ && (snap_left_ > 0 || now < settle_until_); }
    double last_error_yaw() const { return dbg_ey_; }
    double last_error_pitch() const { return dbg_ep_; }
    uint32_t target() const { return target_; }
    const Stats& stats() const { return stats_; }
    const RateModel& rates() const { return rates_; }

private:
    void observe(const Frame& f) {
        // The camera forward changes once per frame, after the frame's mouse read. Counts and turn are summed over
        // frames until one axis has moved at least 3 counts (slow turning moves < 3 counts per frame), then that
        // window is one sample: this also averages out input-to-camera latency at the window edges.
        const bool changed = !have_fwd_ || f.fwd.x != last_fwd_.x || f.fwd.y != last_fwd_.y || f.fwd.z != last_fwd_.z;
        if (!changed) {
            ++same_fwd_;
            return;
        }
        same_fwd_ = 0;
        if (have_fwd_) {
            if (!f.learn || f.fire || f.zoom != last_zoom_ || f.now - win_start_ > 0.5) {  // recoil, state change, stale
                win_cx_ = win_cy_ = win_ty_ = win_tp_ = 0;
                win_start_ = f.now;
            } else {
                win_cx_ += acc_x_;
                win_cy_ += acc_y_;
                win_ty_ += wrap(yaw_of(f.fwd) - yaw_of(last_fwd_));
                win_tp_ += pitch_of(f.fwd) - pitch_of(last_fwd_);
                if (std::fabs(win_cx_) >= 3 || std::fabs(win_cy_) >= 3) {
                    if (std::fabs(win_cy_) * 3 <= std::fabs(win_cx_)) rates_.add(0, last_zoom_, win_ty_, win_cx_);
                    if (std::fabs(win_cx_) * 3 <= std::fabs(win_cy_) && std::fabs(pitch_of(f.fwd)) < 75 * kDeg)
                        rates_.add(1, last_zoom_, win_tp_, win_cy_);
                    win_cx_ = win_cy_ = win_ty_ = win_tp_ = 0;
                    win_start_ = f.now;
                }
            }
        } else {
            win_start_ = f.now;
        }
        last_fwd_ = f.fwd;
        last_zoom_ = f.zoom;
        have_fwd_ = true;
        acc_x_ = acc_y_ = 0;
    }

    // Aim point of a target: chest if visible, else the centre; false when neither is in line of sight.
    bool aim_point(const Frame& f, World& world, const Target& t, Vec3& out) {
        const Vec3 chest{t.pos.x, t.pos.y + kChest, t.pos.z};
        ++stats_.los_checks;
        if (world.visible(t.id, f.eye, chest)) {
            ++stats_.los_hits;
            out = chest;
            return true;
        }
        ++stats_.los_checks;
        if (world.visible(t.id, f.eye, t.pos)) {
            ++stats_.los_hits;
            out = t.pos;
            return true;
        }
        return false;
    }

    const Target* find(const Frame& f, uint32_t id) const {
        for (const Target& t : f.targets)
            if (t.id == id) return &t;
        return nullptr;
    }

    bool validate(const Frame& f, World& world, double keep_cone) {
        const Target* t = find(f, target_);
        if (!t) {  // died or no longer hostile
            ++stats_.drops_dead;
            return false;
        }
        const Vec3 point{t->pos.x, chest_ ? t->pos.y + kChest : t->pos.y, t->pos.z};
        const Vec3 d = point - f.eye;
        const double dist = length(d);
        if (dist > kRange || dist < kMinRange || angle_between(f.fwd, d) > keep_cone) {
            ++stats_.drops_cone;
            return false;
        }
        point_ = point;
        if (f.now >= next_los_) {
            next_los_ = f.now + 0.1;
            Vec3 seen;
            if (aim_point(f, world, *t, seen)) {
                los_fails_ = 0;
                point_ = seen;
                const bool chest = seen.y > t->pos.y + 1;
                if (chest != chest_) have_prev_dir_ = false;  // aim point moved: not target motion
                chest_ = chest;
            } else if (++los_fails_ >= 2) {
                ++stats_.drops_los;
                return false;
            }
        }
        return true;
    }

    void pick(const Frame& f, World& world, double cone) {
        struct Cand {
            const Target* t;
            double score;
        };
        std::vector<Cand> c;
        for (const Target& t : f.targets) {
            const Vec3 chest{t.pos.x, t.pos.y + kChest, t.pos.z};
            const Vec3 d = chest - f.eye;
            const double dist = length(d);
            if (dist > kRange || dist < kMinRange) continue;
            const double a = angle_between(f.fwd, d);
            if (a > cone) continue;
            if (t.id == abandoned_ && f.now < abandoned_until_ && a > 1.5 * kDeg) continue;
            c.push_back({&t, a / kDeg + dist / 400.0});
        }
        std::sort(c.begin(), c.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });
        for (size_t k = 0; k < c.size() && k < 4; ++k) {
            Vec3 seen;
            if (aim_point(f, world, *c[k].t, seen)) {
                target_ = c[k].t->id;
                point_ = seen;
                chest_ = seen.y > c[k].t->pos.y + 1;
                next_los_ = f.now + 0.1;
                los_fails_ = 0;
                have_prev_dir_ = false;
                w_yaw_ = w_pitch_ = 0;
                return;
            }
        }
    }

    // While tracking: if another visible enemy is much closer to the crosshair (under half the current error and
    // within 2.5 deg x (0.5 + 0.5 s)), the player has moved onto it: track that one.
    void switch_to_closer(const Frame& f, World& world, double widen) {
        const Target* cur = find(f, target_);
        if (!cur) return;
        const double cur_err = angle_between(f.fwd, point_ - f.eye);
        const Target* best = nullptr;
        double best_a = 1e9;
        for (const Target& t : f.targets) {
            if (t.id == target_) continue;
            const Vec3 chest{t.pos.x, t.pos.y + kChest, t.pos.z};
            const Vec3 d = chest - f.eye;
            const double dist = length(d);
            if (dist > kRange || dist < kMinRange) continue;
            const double a = angle_between(f.fwd, d);
            if (a < best_a) best_a = a, best = &t;
        }
        if (!best || best_a > 2.5 * widen * kDeg || best_a > 0.5 * cur_err) return;
        Vec3 seen;
        if (!aim_point(f, world, *best, seen)) return;
        target_ = best->id;
        point_ = seen;
        chest_ = seen.y > best->pos.y + 1;
        next_los_ = f.now + 0.1;
        los_fails_ = 0;
        have_prev_dir_ = false;
        w_yaw_ = w_pitch_ = 0;
        away_time_ = 0;
        ++stats_.switches;
    }

    void release_target() {
        target_ = 0;
        snap_left_ = 0;
        snap_plan_ = false;
        snap_rem_y_ = snap_rem_p_ = 0;
        settle_until_ = 0;
        away_time_ = 0;
        los_fails_ = 0;
        have_prev_dir_ = false;
        w_yaw_ = w_pitch_ = 0;
    }
    void release() { release_target(); }

    RateModel rates_;
    Stats stats_;
    double acc_x_ = 0, acc_y_ = 0;
    double win_cx_ = 0, win_cy_ = 0, win_ty_ = 0, win_tp_ = 0, win_start_ = 0;
    int same_fwd_ = 0;
    Vec3 last_fwd_;
    bool have_fwd_ = false, last_zoom_ = false;
    bool zoom_held_ = false;
    uint32_t target_ = 0;
    Vec3 point_;
    bool chest_ = true;
    double next_pick_ = 0, next_los_ = 0, cooldown_until_ = 0;
    int los_fails_ = 0;
    double snap_left_ = 0, away_time_ = 0;
    bool snap_plan_ = false;
    double dbg_ey_ = 0, dbg_ep_ = 0;
    double snap_rem_y_ = 0, snap_rem_p_ = 0, settle_until_ = 0;
    uint32_t abandoned_ = 0;
    double abandoned_until_ = 0, next_switch_ = 0;
    bool have_prev_dir_ = false;
    double prev_t_yaw_ = 0, prev_t_pitch_ = 0, w_yaw_ = 0, w_pitch_ = 0;
};

}  // namespace aim
