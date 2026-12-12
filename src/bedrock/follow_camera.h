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
    Vec2<float> velocity{}, carry{}, last_view{};
    mouse_motion last_motion{};
    double sampled_at = -1., last_progress_at = -1., last_feedback_at = -1.;
    float last_error = 0.f;
    bool sampled = false, stalled = false;
    static void learn(float& gain, float degrees, int counts) {
        if (std::abs(counts) < 3 || std::abs(degrees) < .12f) return;
        const float estimate = degrees/float(counts);
        if (!std::isfinite(estimate) || std::abs(estimate) < .04f || std::abs(estimate) > 1.5f) return;
        gain = estimate*gain < 0.f ? estimate : .90f*gain+.10f*estimate;
    }
    static int axis(float error, float speed, float dt, float gain, float& fraction) {
        if (std::abs(error) < .24f || std::abs(gain) < .01f) { fraction = 0.f; return 0; }
        // cap a frame to the visible error, dont turn past the target just to keep the same speed
        float step = std::clamp(speed*dt, -std::abs(error)*.65f, std::abs(error)*.65f);
        if (step*error <= 0.f) { fraction = 0.f; return 0; }
        const float wanted = step/gain+fraction;
        const int counts = std::clamp(int(std::round(wanted)), -50, 50);
        fraction = std::clamp(wanted-float(counts), -1.f, 1.f);
        return counts;
    }
public:
    bool unresponsive() const { return stalled; }
    void pause() {
        velocity = carry = {};
        sampled_at = last_progress_at = last_feedback_at = -1.;
        last_error = 0.f;
        last_motion = {};
        sampled = stalled = false;
    }
    void reset() { *this = controller{}; }
    mouse_motion next(Vec2<float> visible, Vec2<float> target, double now) {
        if (!std::isfinite(target.x) || !std::isfinite(target.y) ||
            !std::isfinite(visible.x) || !std::isfinite(visible.y) || !std::isfinite(now)) return {};
        const double elapsed = sampled_at < 0. ? 1./60. : now-sampled_at;
        if (elapsed < .005) return {};
        if (elapsed > .25) pause();
        const float dt = float(std::clamp(elapsed, 1./240., 1./25.));
        if (sampled) {
            const float yaw = std::remainder(visible.y-last_view.y, 360.f);
            const float pitch = visible.x-last_view.x;
            if (std::abs(yaw) > .07f || std::abs(pitch) > .07f) last_feedback_at = now;
            if (elapsed <= .025) {
                learn(sensitivity.x, yaw, last_motion.x);
                learn(sensitivity.y, pitch, last_motion.y);
            }
        }
        if (last_feedback_at < 0.) last_feedback_at = now;
        last_view = visible;
        sampled = true;
        sampled_at = now;
        const Vec2<float> error{std::clamp(target.x, -90.f, 90.f)-visible.x,
                                std::remainder(target.y-visible.y, 360.f)};
        const float magnitude = std::hypot(error.x, error.y);
        if (last_progress_at < 0. || magnitude < last_error-.16f || magnitude < 1.f) {
            last_progress_at = now;
            stalled = false;
        } else if (magnitude > 3.f && now-last_progress_at > .55) stalled = true;
        last_error = magnitude;
        // use elapsed render time so each frame makes a small, smooth correction
        const float blend = 1.f-std::exp(-dt*12.f);
        const float feedback_silence = float(now-last_feedback_at);
        const float feedback_scale = feedback_silence > .045f ? std::clamp(.045f/feedback_silence, .35f, 1.f) : 1.f;
        const float max_speed = std::clamp(280.f-std::max(0.f, dt-.02f)*8500.f, 130.f, 280.f)*feedback_scale;
        velocity.x += (std::clamp(error.y*6.f, -max_speed, max_speed)-velocity.x)*blend;
        velocity.y += (std::clamp(error.x*6.f, -max_speed, max_speed)-velocity.y)*blend;
        if (std::abs(error.y) < .24f) velocity.x = 0.f;
        if (std::abs(error.x) < .24f) velocity.y = 0.f;
        last_motion = {axis(error.y, velocity.x, dt, sensitivity.x, carry.x),
                       axis(error.x, velocity.y, dt, sensitivity.y, carry.y)};
        return last_motion;
    }
};
}
