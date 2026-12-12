#pragma once
#include "geometry.h"
#include <cstdint>
#include <vector>

struct rgba {
    std::uint8_t r, g, b, a;
    constexpr rgba(std::uint8_t r = 255, std::uint8_t g = 255, std::uint8_t b = 255, std::uint8_t a = 255)
        : r(r), g(g), b(b), a(a) {}
    constexpr bool operator==(const rgba&) const = default;
};

namespace render_batch {
struct colored_vertex { Vec3<float> pos; rgba color; };
extern thread_local Vec3<float> origin;
extern thread_local std::vector<colored_vertex> quad3d_render_list, line3d_render_list;
void draw_box3d_filled(const AABB& box, const rgba& fill, const rgba& outline);
}
