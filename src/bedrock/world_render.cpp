#include "world_render.h"
#include "../navigation/navigator.h"
#include "sdk/render/level_renderer.h"
#include "sdk/render/mesh_helpers.h"

void world_render::draw(LevelRenderer* level, ScreenContext* context) {
    if (!context || !level || !level->levelRendererPlayer || !context->tessellator ||
        !context->currentShaderColor || !Game::getLocalPlayer()) return;
    render_batch::origin = level->levelRendererPlayer->realOrigin;
    render_batch::quad3d_render_list.clear();
    render_batch::line3d_render_list.clear();
    navigator::get()->on_level_render();
    if (render_batch::quad3d_render_list.empty() && render_batch::line3d_render_list.empty()) return;
    static const HashedString name("fullscreen_cube_overlay_blend");
    // Don't assume these pointers survive a resource-pack reload. Bedrock can
    // swap the renderer and the material registry without unloading our DLL.
    static LevelRenderer* owner = nullptr;
    static Tessellator* previous_tess = nullptr;
    static void* registry = nullptr;
    static mce::MaterialPtr* material = nullptr;
    const auto slot = reinterpret_cast<void**>(Addresses::MaterialRegistry);
    auto* current_registry = slot ? *slot : nullptr;
    if (!material || owner != level || previous_tess != context->tessellator || registry != current_registry) {
        owner = level;
        previous_tess = context->tessellator;
        registry = current_registry;
        material = mce::MaterialPtr::createMaterial(name);
    }
    if (!material) return;
    auto* tess = context->tessellator;
    auto* shader = context->currentShaderColor;
    const auto previous = shader->color;
    shader->color = mce::Color(1, 1, 1, 1);
    shader->dirty = true;
    auto submit = [&](VertextFormat primitive, const auto& vertices) {
        if (vertices.empty()) return;
        tess->begin(primitive);
        for (const auto& v : vertices) {
            const auto c = v.color;
            tess->color(c.r/255.f, c.g/255.f, c.b/255.f, c.a/255.f);
            tess->vertex(v.pos.x, v.pos.y, v.pos.z);
        }
        MeshHelpers::renderMeshImmediately(context, tess, material);
    };
    submit(VertextFormat::QUAD, render_batch::quad3d_render_list);
    submit(VertextFormat::LINE_LIST, render_batch::line3d_render_list);
    shader->color = previous;
    shader->dirty = true;
}
