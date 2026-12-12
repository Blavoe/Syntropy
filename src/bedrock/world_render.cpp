#include "world_render.h"
#include "../navigation/syntropy_navigation.h"
#include "sdk/render/level_renderer.h"
#include "sdk/render/mesh_helpers.h"
#include <cmath>
#include <limits>

bool world_render::prepare(LevelRenderer* level, ScreenContext* context) {
    if (!context || !level || !level->levelRendererPlayer || !context->tessellator ||
        !context->currentShaderColor || !Game::getLocalPlayer()) return false;
    const auto origin = level->levelRendererPlayer->realOrigin;
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)) return false;
    render_batch::origin = origin;
    render_batch::quad3d_render_list.clear();
    render_batch::line3d_render_list.clear();
    Syntropy_navigation::get()->on_level_render();
    return !render_batch::quad3d_render_list.empty() || !render_batch::line3d_render_list.empty();
}

void world_render::submit(ScreenContext* context) {
    if (!context || !context->tessellator || !context->currentShaderColor) return;
    static const HashedString name("fullscreen_cube_overlay_blend");
    // this pointer belongs to Bedrock, get it for this draw instead of keeping it across resource reloads
    auto* material = mce::MaterialPtr::createMaterial(name);
    if (!material) return;
    auto* tess = context->tessellator;
    auto* shader = context->currentShaderColor;
    struct color_guard {
        ShaderColor* shader;
        mce::Color previous;
        ~color_guard() { shader->color = previous; shader->dirty = true; }
    } color_restore{shader, shader->color};
    shader->color = mce::Color(1, 1, 1, 1);
    shader->dirty = true;
    auto submit = [&](VertextFormat primitive, const auto& vertices) {
        if (vertices.empty() || vertices.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return;
        for (const auto& v : vertices)
            if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) || !std::isfinite(v.pos.z)) return;
        tess->begin(primitive, static_cast<int>(vertices.size()));
        rgba last_color{};
        bool colored = false;
        for (const auto& v : vertices) {
            const auto c = v.color;
            if (!colored || c != last_color) {
                tess->color(c.r/255.f, c.g/255.f, c.b/255.f, c.a/255.f);
                last_color = c;
                colored = true;
            }
            tess->vertex(v.pos.x, v.pos.y, v.pos.z);
        }
        MeshHelpers::renderMeshImmediately(context, tess, material);
    };
    submit(VertextFormat::QUAD, render_batch::quad3d_render_list);
    submit(VertextFormat::LINE_LIST, render_batch::line3d_render_list);
}
