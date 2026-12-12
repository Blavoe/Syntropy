#include "render_batch.h"
#include <array>

thread_local Vec3<float> render_batch::origin;
thread_local std::vector<render_batch::colored_vertex> render_batch::quad3d_render_list, render_batch::line3d_render_list;

void render_batch::draw_box3d_filled(const AABB& box, const rgba& fill, const rgba& outline) {
    const auto low = box.lower.sub(origin), high = box.upper.sub(origin);
    const std::array<Vec3<float>, 8> corners{{
        {low.x, low.y, low.z}, {high.x, low.y, low.z}, {high.x, low.y, high.z}, {low.x, low.y, high.z},
        {low.x, high.y, low.z}, {high.x, high.y, low.z}, {high.x, high.y, high.z}, {low.x, high.y, high.z}}};
    constexpr int faces[6][4] = {{0, 1, 2, 3}, {4, 7, 6, 5}, {0, 4, 5, 1}, {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}};
    constexpr int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    if (fill.a) for (auto& face:faces)
        for (int corner:face) quad3d_render_list.emplace_back(corners[corner], fill);
    if (outline.a) for (auto& edge:edges)
        for (int corner:edge) line3d_render_list.emplace_back(corners[corner], outline);
}
