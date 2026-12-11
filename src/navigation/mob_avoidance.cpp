#include "mob_avoidance.h"
#include "pathfinder.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr unsigned monster_flag = 0x800;
constexpr float nearby_radius = 32.f;
constexpr float vertical_scan_limit = 15.f;
constexpr std::size_t max_tracked_mobs = 16;

enum actor_kind : unsigned {
    Creeper = 2849, Spider = 264995, PigZombie = 68388, Enderman = 2854,
    Piglin = 379, PiglinBrute = 383, Hoglin = 4988, Bee = 378,
    Wolf = 21262, IronGolem = 788, Warden = 2947,
    Skeleton = 1116962, Stray = 1116974, Blaze = 2859, Ghast = 2857
};

float clearance(Actor* actor, unsigned type) {
    switch (type) {
    case Creeper: {
        const float base = actor->getStatusFlag(ActorFlags::Powered) ? 8.f : 4.5f;
        return base + (actor->getStatusFlag(ActorFlags::Ignited) ? 1.5f : 0.f);
    }
    case PigZombie:
    case Enderman:
    case Piglin:
    case Bee:
    case Wolf:
    case IronGolem:
        return actor->getStatusFlag(ActorFlags::Angry) ? 3.f : 0.f;
    case Hoglin:
    case PiglinBrute:
        return 3.5f;
    case Skeleton:
    case Stray:
    case Blaze:
    case Ghast:
        return 4.f;
    case Warden:
        return 7.f;
    case Spider:
        return 2.f;
    default:
        return (type & monster_flag) ? 2.75f : 0.f;
    }
}
}

bool mob_avoidance::sample(LocalPlayer* player, int dimension, mob_contacts& result) {
    result.clear();
    if (!player || !player->level || !Addresses::try_getActorTypeComponent) return false;

    auto player_feet = player->getPos();
    if (player->aabbShape) player_feet.y = player->aabbShape->aabb.lower.y;

    for (auto* actor : player->level->getRuntimeActorList()) {
        if (!actor || actor == player || !actor->stateVector || !actor->aabbShape ||
            actor->level != player->level) continue;

        auto feet = actor->getPos();
        feet.y = actor->aabbShape->aabb.lower.y;
        const float dx = feet.x - player_feet.x;
        const float dz = feet.z - player_feet.z;
        if (!std::isfinite(dx) || !std::isfinite(dz) || !std::isfinite(feet.y) ||
            dx * dx + dz * dz > nearby_radius * nearby_radius ||
            std::abs(feet.y - player_feet.y) > vertical_scan_limit) continue;

        auto* type = actor->getActorTypeComponent();
        if (!type) continue;
        const float radius = clearance(actor, type->id);
        if (radius == 0.f) continue;

        auto* dim = actor->getDimensionTypeComponent();
        if (!dim || dim->type != dimension || !actor->isAlive()) continue;
        result.push_back({feet, radius});
    }

    // A powered creeper can outrank a closer spider because its danger radius is larger.
    if (result.size() > max_tracked_mobs) {
        const auto margin = [&](const mob_contact& contact) {
            const auto& feet = contact.feet;
            return std::hypot(feet.x - player_feet.x, feet.y - player_feet.y,
                              feet.z - player_feet.z) - contact.radius;
        };
        std::partial_sort(result.begin(), result.begin() + max_tracked_mobs, result.end(),
            [&](const mob_contact& a, const mob_contact& b) { return margin(a) < margin(b); });
        result.resize(max_tracked_mobs);
    }
    return true;
}

float mob_avoidance::risk(BlockSource* region, const mob_contacts& mobs, const Vec3<float>& feet) {
    float worst = 0.f;
    for (const auto& mob : mobs) {
        const float dx = mob.feet.x - feet.x;
        const float dz = mob.feet.z - feet.z;
        const float dy = mob.feet.y - feet.y;
        const float reach = mob.radius + 4.f;
        const float distance_sq = dx * dx + dz * dz + dy * dy;
        if (distance_sq >= reach * reach) continue;

        const float danger = (reach - std::sqrt(distance_sq)) * .25f;
        if (danger <= worst) continue;

        // Don't let a mob on the other side of a wall veto an otherwise usable path.
        // Only the immediate overlap gets a free pass on the line-of-sight test.
        const BlockPos torso{int(std::floor(mob.feet.x)), int(std::floor(mob.feet.y + 1.f)),
                             int(std::floor(mob.feet.z))};
        if (distance_sq > .25f &&
            !pathfinder::can_interact(region, feet.add(0.f, 1.f, 0.f), torso, reach + 1.5f)) continue;
        worst = danger;
    }
    return worst;
}
