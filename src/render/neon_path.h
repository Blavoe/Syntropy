#pragma once
#include "render_batch.h"
#include <array>

namespace neon_path {
using V = Vec3<float>;

[[nodiscard]] double now();
[[nodiscard]] V center(const BlockPos& p, float height);
[[nodiscard]] V sideways(V delta);
[[nodiscard]] V corner_side(V a, V b);

// include vertical travel in the distance so arrows keep their speed on steps
struct trail_edge {
    std::array<V, 4> knots{};
    std::array<float, 4> distances{};
    std::array<V, 4> normals{};
    int count = 2;
    V side;

    trail_edge(V from, V to);

    [[nodiscard]] float length() const noexcept { return distances[count-1]; }

    [[nodiscard]] V raised_point(float distance, float lift) const;
};

void trail(const trail_edge& edge, V entry, V exit, float distance, double time, float alpha, bool glow);
void chevrons(const trail_edge& edge, const trail_edge* previous, V entry, V exit, double distance, double time);
void destination(V base, double time, float alpha, bool glow);
}
