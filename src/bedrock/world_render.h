#pragma once
class LevelRenderer;
class ScreenContext;
namespace world_render {
bool prepare(LevelRenderer* level, ScreenContext* context);
void submit(ScreenContext* context);
}
