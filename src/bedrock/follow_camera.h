#pragma once
#include "../render/geometry.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace follow_camera {
using Matrix = std::array<float, 16>;

// the last row of projection * view gives the depth direction for either Z convention
inline std::optional<Vec2<float>> rendered_angles(const Matrix& view, const Matrix& projection) {
    if (std::abs(std::abs(projection[11])-1.f) > .05f || std::abs(projection[15]) > .01f) return {};
    float forward[3]{};
    for (int axis = 0; axis < 3; ++axis)
        for (int row = 0; row < 4; ++row) forward[axis] += projection[row*4+3]*view[axis*4+row];
    const float x = forward[0], y = forward[1], z = forward[2];
    const float flat = std::hypot(x, z), length = std::hypot(flat, y);
    if (!std::isfinite(length) || length < .8f || length > 1.25f) return {};
    constexpr float degrees = 57.2957795f;
    // when looking straight up, the horizontal view row still gives the heading
    const float yaw = flat > .001f ? -std::atan2(x, z) : std::atan2(projection[11]*view[8], projection[11]*view[0]);
    return Vec2<float>{-std::atan2(y, flat)*degrees, yaw*degrees};
}

struct mouse_motion { int x = 0, y = 0; };
class controller {
    Vec2<float> sensitivity{.22f, .22f};
    Vec2<float> at_send{};
    mouse_motion pending{};
    double sent_at = -1.;
    unsigned misses = 0;
    bool system_mouse = false, stalled = false;
    Vec2<float> checked_target{};
    float previous_error = 0.f;
    double checked_at = -1.;
    static float distance(Vec2<float> a, Vec2<float> b) {
        return std::hypot(a.x-b.x, std::remainder(a.y-b.y, 360.f));
    }
    void check_progress(Vec2<float> view, Vec2<float> target, double now) {
        const float error = distance(view, target);
        const bool changed = checked_at < 0. || distance(checked_target, target) > 8.f;
        if (!changed && error > 2.f && now-checked_at < .42) return;
        // view bob moves the camera too, so measure how much closer it gets to the target
        if (!changed && previous_error > 3.f && error > 2.f &&
            previous_error-distance(view, checked_target)<std::clamp(previous_error*.18f, .7f, 4.f)) {
            if (!system_mouse) use_system_mouse();
            else stalled = true;
        } else stalled = false;
        checked_at = now;
        previous_error = error;
        checked_target = target;
    }
    static void learn(float& gain, float degrees, int counts) {
        if (std::abs(counts) < 3 || std::abs(degrees) < .12f) return;
        const float sample = degrees/float(counts);
        if (std::abs(sample) < .015f || std::abs(sample) > 5.f) return;
        gain = (gain*sample < 0.f) ? sample : .6f*gain+.4f*sample;
    }
public:
    bool uses_system_mouse() const { return system_mouse; }
    bool unresponsive() const { return system_mouse && (misses >= 3 || stalled); }
    void use_system_mouse() {
        system_mouse = true;
        misses = 0;
        stalled = false;
        checked_at = -1.;
        pending = {};
        sent_at = -1.;
        sensitivity = {.22f, .22f};
    }
    void pause() {
        pending = {};
        sent_at = checked_at = -1.;
        stalled = false;
    }
    void reset() {
        *this = controller{};
    }
    mouse_motion next(Vec2<float> visible, Vec2<float> target, double now) {
        if (!std::isfinite(target.x) || !std::isfinite(target.y) ||
            !std::isfinite(visible.x) || !std::isfinite(visible.y)) return {};
        check_progress(visible, target, now);
        const double elapsed = sent_at < 0. ? 1./60. : now-sent_at;
        if (elapsed < .012 || (stalled && elapsed < .12)) return {};
        if (pending.x || pending.y) {
            const float yaw = std::remainder(visible.y-at_send.y, 360.f), pitch = visible.x-at_send.x;
            const bool moved = (pending.x && std::abs(yaw) >= .09f) || (pending.y && std::abs(pitch) >= .09f);
            if (!moved) {
                // a turn can still be in the input queue after one frame
                if (elapsed<(unresponsive() ? .6 : .12)) return {};
                if (misses < 3) ++misses;
                if (misses == 3 && !system_mouse) use_system_mouse();
            } else {
                misses = 0;
                learn(sensitivity.x, yaw, pending.x);
                learn(sensitivity.y, pitch, pending.y);
            }
            pending = {};
        }
        const float limit = std::clamp(float(elapsed)*470.f, 4.f, 22.f);
        const auto counts = [&](float error, float gain) {
            if (std::abs(error) <= std::max(.20f, std::abs(gain)*.6f)) return 0;
            const float move = std::clamp(.70f*error, -limit, limit)/gain;
            return int(std::round(std::clamp(move, -70.f, 70.f)));
        };
        mouse_motion move{counts(std::remainder(target.y-visible.y, 360.f), sensitivity.x),
                    counts(std::clamp(target.x, -90.f, 90.f)-visible.x, sensitivity.y)};
        if (move.x || move.y) {
            at_send = visible;
            pending = move;
            sent_at = now;
        }
        return move;
    }
};
}
