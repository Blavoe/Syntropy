#pragma once
#include "../bedrock/sdk/game.h"
#include <vector>

namespace mob_avoidance {
struct mob_contact {
    Vec3<float> feet;
    float radius;
};
using mob_contacts = std::vector<mob_contact>;
bool sample(LocalPlayer* player, int dimension, mob_contacts& result);
float risk(BlockSource* region, const mob_contacts& mobs, const Vec3<float>& feet);
inline Vec3<float> centre(const BlockPos& p) { return {p.x+.5f, float(p.y), p.z+.5f}; }
inline bool unsafe_step(float from, float to) { return to >= 1.f && (from < 1.f || to>from+.015f); }
}
