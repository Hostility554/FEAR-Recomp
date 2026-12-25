// Right-stick look for the F.E.A.R. 1 port, after FEAR's own console gamepad model (GameClient look update
// 0x103B7546: GPadAimPowFn 2, GPadAimSensitivity 2, GPadAimEdgeThreshold 0.75 / DelayTime 0.25 / AccelTime 1 /
// Multiplier 1.6, GPadAimAspectRatio 1). The old curve (u^2 x 900 counts/s = ~300 deg/s at full, no edge boost) made
// fine aim twitchy. Unit-tested in tests/runtime/test_aim_assist.cpp.
//
//   - radial dead zone 0.168 (5500 / 32767), full speed reached at 92 % deflection;
//   - response u^2;
//   - top speed 2.8 rad/s (~160 deg/s) x LOOK SPEED / 100;
//   - edge boost: after the stick has been held past 85 % for 0.2 s, speed ramps to x1.6 over 0.5 s (fast turns);
//   - vertical speed x0.8;
//   - the direction is kept: diagonals are not faster than straight pushes.
#pragma once

#include <algorithm>
#include <cmath>

namespace look {

struct Curve {
    static constexpr double kDeadZone = 0.168, kFull = 0.92, kTopRate = 2.8, kVertical = 0.8;
    static constexpr double kEdge = 0.85, kEdgeDelay = 0.2, kEdgeRamp = 0.5, kEdgeBoost = 1.6;
    double edge_time = 0;

    // sx/sy: stick -1..1 (x right, y up). look_speed: 1.0 = LOOK SPEED 100 %. Outputs radians per second
    // (yaw positive = right, pitch positive = up).
    void rates(double sx, double sy, double dt, double look_speed, double& yaw_rate, double& pitch_rate) {
        yaw_rate = pitch_rate = 0;
        const double mag = std::min(1.0, std::hypot(sx, sy));
        if (mag >= kEdge) edge_time += dt;
        else edge_time = 0;
        if (mag <= kDeadZone) return;
        const double u = std::clamp((mag - kDeadZone) / (kFull - kDeadZone), 0.0, 1.0);
        const double boost = 1.0 + (kEdgeBoost - 1.0) * std::clamp((edge_time - kEdgeDelay) / kEdgeRamp, 0.0, 1.0);
        const double rate = u * u * kTopRate * look_speed * boost;
        yaw_rate = rate * sx / mag;
        pitch_rate = rate * sy / mag * kVertical;
    }
};

}  // namespace look
