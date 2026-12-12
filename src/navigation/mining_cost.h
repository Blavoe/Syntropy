#pragma once
#include <cmath>
#include <string_view>

namespace mining {
struct estimate {
    float ticks = 0.f, setup = 0.f;
};
struct material {
    float hardness;
    int pick = 0;
};

// the sdk has no hardness field for comparing unequipped tools
inline material properties(std::string_view n) {
    if (n.starts_with("minecraft:")) n.remove_prefix(10);
    if (n == "obsidian" || n == "crying_obsidian" || n == "netherite_block" || n == "respawn_anchor") return {50.f, 4};
    if (n == "ancient_debris") return {30.f, 4};
    if (n == "dirt" || n == "coarse_dirt" || n == "sand" || n == "red_sand" || n == "soul_sand") return {.5f};
    if (n == "gravel" || n == "grass" || n == "grass_block" || n == "clay") return {.6f};
    if (n == "snow_layer" || n == "snow" || n.ends_with("leaves") || n == "leaves2") return {.2f};
    if (n.ends_with("glass") || n.ends_with("glass_pane")) return {.3f};
    if (n.ends_with("wool")) return {.8f};
    if (n.ends_with("_log") || n.ends_with("_wood") || n.ends_with("_stem") || n.ends_with("planks")) return {2.f};
    if (n == "netherrack") return {.4f, 1};
    if (n == "end_stone") return {3.f, 1};
    if (n == "glowstone") return {.3f};
    if (n == "redstone_block") return {5.f, 1};
    if (n.ends_with("sandstone")) return {.8f, 1};
    if (n == "cobblestone" || n == "mossy_cobblestone" || n == "brick_block" || n == "bricks") return {2.f, 1};
    if (n.ends_with("_ore")) {
        const int tier = n.ends_with("coal_ore") || n.starts_with("nether_") ? 1 :
            (n.ends_with("iron_ore") || n.ends_with("copper_ore") || n.ends_with("lapis_ore") ? 2 : 3);
        return {n.starts_with("deepslate_") ? 4.5f : 3.f, tier};
    }
    if (n == "iron_block" || n == "copper_block") return {5.f, 2};
    if (n == "diamond_block" || n == "emerald_block" || n == "gold_block") return {n == "gold_block" ? 3.f : 5.f, 3};
    if (n.find("deepslate") != n.npos) return {n == "deepslate" ? 3.f : 3.5f, 1};
    if (n.ends_with("terracotta")) return {1.25f, 1};
    if (n.ends_with("concrete")) return {1.8f, 1};
    if (n.find("stone") != n.npos || n.find("brick") != n.npos ||
        n == "granite" || n == "andesite" || n == "diorite") return {1.5f, 1};
    return {2.f};
}

inline int pick_tier(std::string_view id) {
    if (!id.ends_with("_pickaxe")) return 0;
    if (id.ends_with("diamond_pickaxe") || id.ends_with("netherite_pickaxe")) return 4;
    if (id.ends_with("iron_pickaxe")) return 3;
    if (id.ends_with("stone_pickaxe")) return 2;
    return 1;
}
inline float break_ticks(material block, float speed, int tier) {
    if (!std::isfinite(speed) || speed < 1.f) speed = 1.f;
    return std::ceil(block.hardness*(tier < block.pick ? 100.f : 30.f)/speed);
}
}
