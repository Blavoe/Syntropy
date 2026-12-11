#include "neon_path.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace neon_path {
double now() {
    using Clock = std::chrono::steady_clock;
    static const auto epoch = Clock::now();
    return std::chrono::duration<double>(Clock::now()-epoch).count();
}
// Work camera-relative first. Large world coordinates lose enough float
// precision to make a thin ribbon shake when we add tiny offsets.
V center(const BlockPos& p, float height) {
    return {float(double(p.x)-render_batch::origin.x+.5), float(double(p.y)-render_batch::origin.y+height),
            float(double(p.z)-render_batch::origin.z+.5)};
}
namespace {
rgba color(rgba base, float white, float opacity) {
    auto mix = [white](int c) {return static_cast<uint8_t>(c+(255-c)*white);};
    return {mix(base.r), mix(base.g), mix(base.b), static_cast<uint8_t>(base.a*std::clamp(opacity, 0.f, 1.f))};
}
// Both windings are intentional. Otherwise a ribbon vanishes as soon as
// the camera goes around to its other side.
// interpolate across the band to keep the glow off the core depth plane
void face(V a, V b, V c, V d, rgba ca, rgba cb, rgba cc, rgba cd) {
    auto& q = render_batch::quad3d_render_list;
    q.emplace_back(a, ca);
    q.emplace_back(b, cb);
    q.emplace_back(c, cc);
    q.emplace_back(d, cd);
    q.emplace_back(d, cd);
    q.emplace_back(c, cc);
    q.emplace_back(b, cb);
    q.emplace_back(a, ca);
}
}

V sideways(V delta) {
    const float run = std::hypot(delta.x, delta.z);
    return run > .0001f ? V{-delta.z / run, 0, delta.x / run} : V{1, 0, 0};
}

V corner_side(V a, V b) {
    const float denominator = 1.f + a.x*b.x + a.z*b.z;
    if (denominator < .25f) return b;
    return a.add(b) * (1.f / denominator);
}

trail_edge::trail_edge(V from, V to) : side(sideways(to.sub(from))) {
    const V delta = to.sub(from);
    knots[0] = from;
    if (std::abs(delta.y) > .001f && std::hypot(delta.x, delta.z) > .001f) {
        count = 4;
        const float begin = delta.y > 0 ? .28f : .55f;
        knots[1] = from.add(delta.x*begin, 0, delta.z*begin);
        knots[2] = from.add(delta.x*(begin+.17f), delta.y, delta.z*(begin+.17f));
    }
    knots[count-1] = to;
    V last_normal{0, 1, 0};
    for (int i = 1; i < count; ++i) {
        const V run = knots[i].sub(knots[i-1]);
        const float span = std::sqrt(run.squaredlen());
        distances[i] = distances[i-1] + span;
        if (span < .0001f) continue;
        const V t = run * (1.f/span);
        const V normal{-side.z*t.y, side.z*t.x-side.x*t.z, side.x*t.y};
        const V sum = last_normal.add(normal);
        normals[i-1] = i == 1 ? normal : sum * (1.f/std::sqrt(sum.squaredlen()));
        normals[i] = last_normal = normal;
    }
}

V trail_edge::raised_point(float distance, float lift) const {
    int end = 1;
    while (end+1 < count && distance > distances[end]) ++end;
    const V delta = knots[end].sub(knots[end-1]);
    const float length = distances[end] - distances[end-1];
    if (length <= .0001f) return knots[end];
    const float t = std::clamp((distance-distances[end-1])/length, 0.f, 1.f);
    const V normal = normals[end-1].lerp(normals[end], t);
    return knots[end-1].add(delta*t).add(normal*lift);
}

namespace {
float wave(double distance, double time) {
    return float(.5 + .5*std::cos((distance - time*1.65) * 2.35));
}

rgba violet(float light, float white, float alpha) {
    const rgba hue(static_cast<uint8_t>(136 + 87*light),
                      static_cast<uint8_t>(38 + 49*light), static_cast<uint8_t>(247 + 8*light));
    return color(hue, white, alpha);
}
}

void trail(const trail_edge& edge, V entry, V exit, float distance, double time, float alpha, bool glow) {
    if (alpha <= 0 || edge.length() < .0001f) return;
    constexpr float widths[] = {-.22f, -.070f, -.022f, .022f, .070f, .22f};
    constexpr float heights[] = {0.f, .015f, .032f, .032f, .015f, 0.f};
    constexpr float opacity[] = {0.f, .52f, 1.f, 1.f, .52f, 0.f};
    constexpr float white[] = {0.f, .03f, .39f, .39f, .03f, 0.f};
    const int first = glow ? 0 : 1, last = glow ? 5 : 4;
    std::array<V, 6> previous{};
    std::array<rgba, 6> previous_ink{};
    auto& lines = render_batch::line3d_render_list;
    for (int i = 0; i < edge.count; ++i) {
        const V side = i == 0 ? entry : i == edge.count-1 ? exit : edge.side;
        const float light = wave(distance + edge.distances[i], time);
        std::array<V, 6> row{};
        std::array<rgba, 6> ink{};
        for (int j = first; j <= last; ++j) {
            row[j] = edge.knots[i].add(side*widths[j]).add(0, heights[j], 0);
            ink[j] = violet(light, white[j] * (1.f+.68f*light), opacity[j]*alpha);
            if (i && j > first)
                face(previous[j-1], row[j-1], row[j], previous[j],
                     previous_ink[j-1], ink[j-1], ink[j], previous_ink[j]);
        }
        if (i) {
            // a ground ribbon almost disappears when viewed edge-on
            lines.emplace_back(edge.knots[i-1].add(0, .038f, 0), previous_ink[2]);
            lines.emplace_back(edge.knots[i].add(0, .038f, 0), ink[2]);
        }
        previous = row;
        previous_ink = ink;
    }
}

void chevrons(const trail_edge& edge, const trail_edge* previous, V entry, V exit, double distance, double time) {
    constexpr double period = 1.34;
    constexpr double marks[] = {0., .30, .60};
    constexpr float length = .23f;
    const double phase = std::fmod(time*1.65, period);
    // anchor distance at the last node, keeping the biggest arrow gap at 0.74 blocks
    // this leaves a full arrow even on a one-block segment
    const double first = phase + period*std::floor((distance-phase)/period) - distance;
    for (double group = first; group < edge.length(); group += period) {
        for (int j = 0; j < 3; ++j) {
            const float tip_distance = float(group + marks[j]);
            if (tip_distance < 0 || tip_distance >= edge.length() || (!previous && tip_distance < length)) continue;
            auto point = [&](float along, float lift) {
                return along < 0 && previous ? previous->raised_point(previous->length()+along, lift)
                                             : edge.raised_point(along, lift);
            };
            const float back = tip_distance-length;
            V side = edge.side;
            if (back < 0 && previous) side = entry.lerp(previous->side, std::min(1.f, -back/length));
            else if (back < length) side = entry.lerp(edge.side, back/length);
            else if (edge.length()-back < length) side = exit.lerp(edge.side, (edge.length()-back)/length);

            // tilt the chevron around the path tangent so it shows from above and from the side
            const V center = point(tip_distance, .10f);
            const V tangent = center.sub(point(tip_distance-.1f, .10f));
            const V facing{center.y*tangent.z-center.z*tangent.y,
                           center.z*tangent.x-center.x*tangent.z,
                           center.x*tangent.y-center.y*tangent.x};
            if (facing.squaredlen() > .0002f * tangent.squaredlen() * center.squaredlen()) {
                const float sign = (facing.x*side.x + facing.y*side.y + facing.z*side.z) < 0 ? -1.f : 1.f;
                side = side.lerp(facing * (sign/std::sqrt(facing.squaredlen())), .82f);
            }
            const float lift = std::abs(side.y)*.14f;
            const V tip = point(tip_distance, .115f+lift);
            const V notch = point(tip_distance-.10f, .099f+lift);
            const V tail = point(back, .085f+lift);
            const float light = wave(distance+tip_distance, time);
            const float strength = float(j)*.5f;
            const auto crest = violet(light, .36f+.53f*strength, .89f+.10f*strength);
            const auto wing = violet(light, .10f+.25f*strength, .54f+.36f*strength);
            face(tip, tail.add(side*.167f), tail.add(side*.082f), notch, crest, wing, wing, crest);
            face(notch, tail.sub(side*.082f), tail.sub(side*.167f), tip, crest, wing, wing, crest);
        }
    }
}

// turn the frame in world space and keep the check facing the camera
void destination(V base, double time, float alpha, bool glow) {
    if (alpha <= 0 || base.squaredlen() > 192.f*192.f) return;
    constexpr double tau = 6.283185307179586;
    const float radius = std::hypot(base.x, base.z);
    const float size = std::clamp(.57f + .115f * radius, .68f, 1.22f);
    const float beat = float(.5 + .5*std::sin(time*3.6));
    const float lift = size * float(.28 + .075*std::sin(time*2.45));
    const double yaw = time*.96 + .22*std::sin(time*1.4);
    const V right{float(std::cos(yaw)), 0, float(-std::sin(yaw))};
    const V depth{-right.z, 0, right.x};

    const int sides = radius > 48.f ? 16 : 24;
    const float phase = float(time*.73 - std::floor(time*.73));
    const float wave_radius = .31f+.33f*phase;
    auto rings = [&](float angle) {
        const V offset{std::cos(angle)*size, 0, std::sin(angle)*size};
        const auto point = [&](float r, float h) { return base.add(offset*r).add(0, h*size, 0); };
        return std::array<V, 6>{point(.192f, .055f), point(.26f, .055f), point(.25f, .012f),
                                point(.32f, .010f), point(wave_radius, .006f), point(wave_radius+.065f, .006f)};
    };
    auto prev = rings(0);
    for (int i = 1; i <= sides; ++i) {
        const float angle = float(tau * i/sides);
        const auto next = rings(angle);
        const float orbit = float(.5 + .5*std::cos(angle-time*2.4));
        const auto inside = violet(beat, .43f, alpha*.68f);
        const auto rim = violet(orbit, .64f, alpha*(.65f+.31f*orbit));
        face(prev[0], next[0], next[1], prev[1], inside, inside, rim, rim);
        const auto wall = violet(orbit, .08f, alpha*.85f);
        face(prev[1], next[1], next[2], prev[2], rim, rim, wall, wall);
        if (glow) {
            const auto clear = violet(beat, 0, 0);
            face(prev[2], next[2], next[3], prev[3], wall, wall, clear, clear);
            const auto wave_ink = violet(beat, .23f, alpha*(1.f-phase)*.46f);
            face(prev[4], next[4], next[5], prev[5], wave_ink, wave_ink, clear, clear);
        }
        prev = next;
    }

    const V pivot = base.add(0, lift, 0);
    auto vertex = [&](float x, float y, float z) {
        return pivot.add(right*(size*x)).add(0, size*y, 0).add(depth*(size*z));
    };
    constexpr float outline[4][2] = {{0, 0}, {.43f, .82f}, {0, 1.21f}, {-.43f, .82f}};
    constexpr float hole[4][2] = {{0, .23f}, {.302f, .80f}, {0, 1.055f}, {-.302f, .80f}};
    std::array<V, 4> front, back, inner, inner_back, halo;
    std::array<rgba, 4> lip, cut;
    const auto side_ink = violet(.12f, .02f, .93f*alpha);
    const auto clear = violet(.3f, 0, 0);
    for (int i = 0; i < 4; ++i) {
        const auto& o = outline[i];
        const auto& h = hole[i];
        front[i] = vertex(o[0], o[1], .072f);
        back[i] = vertex(o[0], o[1], -.072f);
        inner[i] = vertex(h[0], h[1], .046f);
        inner_back[i] = vertex(h[0], h[1], -.046f);
        halo[i] = vertex(o[0]*1.30f, .67f+(o[1]-.67f)*1.17f, 0);
        const float sparkle = float(.5+.5*std::cos(i*tau/4-time*2.5));
        lip[i] = violet(sparkle, .37f+.47f*sparkle, alpha);
        cut[i] = violet(.3f+.6f*beat, .12f+.18f*sparkle, alpha);
    }
    // draw the far face before the cut surfaces and the near bevel
    const float toward = -base.x*depth.x-base.z*depth.z;
    const auto& near_rim = toward >= 0 ? front : back;
    const auto& far_rim = toward >= 0 ? back : front;
    const auto& near_hole = toward >= 0 ? inner : inner_back;
    const auto& far_hole = toward >= 0 ? inner_back : inner;
    for (int i = 0; i < 4; ++i) {
        const int j = (i+1)%4;
        if (glow) {
            const auto bloom = violet(beat, .04f, alpha*(.26f+.18f*beat));
            face(halo[i], halo[j], far_rim[j], far_rim[i], clear, clear, bloom, bloom);
        }
        face(far_rim[i], far_rim[j], far_hole[j], far_hole[i], lip[i], lip[j], cut[j], cut[i]);
    }
    for (int i = 0; i < 4; ++i) {
        const int j = (i+1)%4;
        face(far_rim[i], far_rim[j], near_rim[j], near_rim[i], side_ink, side_ink, lip[j], lip[i]);
        face(far_hole[i], far_hole[j], near_hole[j], near_hole[i], side_ink, side_ink, cut[j], cut[i]);
    }
    for (int i = 0; i < 4; ++i) {
        const int j = (i+1)%4;
        face(near_rim[i], near_rim[j], near_hole[j], near_hole[i], lip[i], lip[j], cut[j], cut[i]);
    }

    const V center = pivot.add(0, .74f*size, 0);
    const float range = std::sqrt(center.squaredlen());
    const V eye = range > .001f ? center*(-1.f/range) : V{0, 0, 1};
    const V across = radius > .001f ? V{-base.z/radius, 0, base.x/radius} : V{1, 0, 0};
    const V up{eye.y*across.z, eye.z*across.x-eye.x*across.z, -eye.y*across.x};
    const float frontal = std::min(1.f, std::abs(toward)/std::max(.001f, radius));
    const V mark = center.add(eye*((.10f+.18f*(1.f-frontal))*size));
    auto glyph = [&](float x, float y) {
        return mark.add(across*(size*x*(.52f+.48f*frontal))).add(up*(size*y));
    };
    const auto light = violet(beat, .79f+.17f*beat, alpha);
    const auto pink = violet(beat, .51f, alpha);
    const V joint = glyph(-.039f, -.039f), corner = glyph(-.039f, -.117f);
    face(glyph(-.173f, .035f), glyph(-.131f, .077f), joint, corner, pink, light, light, pink);
    face(corner, joint, glyph(.135f, .137f), glyph(.18f, .094f), pink, light, light, pink);
}
}
