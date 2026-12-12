#include "syntropy_path.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cmath>
#include <limits>
#include <memory_resource>
#include <string_view>
#include <unordered_map>

namespace {
    constexpr float inf = 1000000000.f;
    struct pos_hash {
        std::size_t operator()(const BlockPos& p) const {
            std::size_t h = static_cast<uint32_t>(p.x) * std::size_t(73856093);
            h ^= static_cast<uint32_t>(p.y) * std::size_t(19349663);
            return h ^ (static_cast<uint32_t>(p.z) * std::size_t(83492791));
        }
    };
    struct open_entry {
        double f;
        float g;
        int index;
    };
    struct node_record {
        float g = inf, step_cost = 0.f;
        int parent = -1, cell = 0, queue = -1, action = -1;
        Syntropy_path::step_kind type = Syntropy_path::step_kind::start;
        bool closed = false;
    };
    struct edge_actions {
        std::vector<BlockPos> to_break;
        BlockPos to_place{};
        bool has_place = false;
    };
    bool contains_word(std::string_view name, std::string_view word) {
        return name.find(word) != std::string::npos;
    }
    bool swimmable_water(std::string_view name) {
        return name == "water" || name == "flowing_water";
    }
    bool has_partial_shape(std::string_view n) {
        return n.find("slab") != std::string::npos || n == "carpet" || n.ends_with("_carpet") ||
            n == "lantern" || n.ends_with("_lantern") || n == "snow_layer" || n == "farmland" ||
            n == "dirt_path" || n == "grass_path" || n == "soul_sand" || n == "honey_block";
    }
    bool air_name(std::string_view n) {
        return n == "air" || n == "cave_air" || n == "void_air" || n == "structure_void";
    }
    bool fluid_name(std::string_view n) {
        return swimmable_water(n) || n == "kelp" || n == "kelp_plant" || n == "seagrass" ||
            n == "tall_seagrass" || n == "bubble_column" || n == "lava" || n == "flowing_lava";
    }
    bool dangerous_name(std::string_view n) {
        return n.empty() || n == "unknown" || n.starts_with("info_update") || fluid_name(n) || n == "fire" || n == "soul_fire" ||
            n == "magma" || n == "magma_block" || n == "cactus" || n == "sweet_berry_bush" || n == "powder_snow" ||
            n == "campfire" || n == "soul_campfire" || n == "wither_rose" || n == "pointed_dripstone";
    }
    bool unbreakable_name(std::string_view n) {
        return n == "bedrock" || n == "invisible_bedrock" || n == "barrier" || n == "border_block" ||
            n == "end_portal_frame" || n == "end_portal" || n == "end_gateway" || n == "portal" || n == "nether_portal";
    }
    bool container_name(std::string_view n) {
        return n == "chest" || n == "trapped_chest" || n == "ender_chest" || n == "barrel" || contains_word(n, "shulker_box");
    }
    bool protected_name(std::string_view n) {
        return container_name(n) || unbreakable_name(n) || n == "hopper" || n == "dispenser" ||
            n == "dropper" || contains_word(n, "furnace") || contains_word(n, "smoker") ||
            n == "brewing_stand" || contains_word(n, "spawner") || contains_word(n, "command_block") || contains_word(n, "anvil");
    }
    bool passable_name(std::string_view n) {
        if (dangerous_name(n)) return false;
        if (air_name(n)) return true;
        return n == "tallgrass" || n == "short_grass" || n == "fern" || n == "deadbush" ||
            n == "dandelion" || n == "poppy" || n == "yellow_flower" || n == "red_flower" ||
            n == "light_block" || n.starts_with("light_block_") || n == "vine" || n == "glow_lichen" ||
            n == "hanging_roots" || n == "tripwire" ||
            n == "tall_grass" || n == "large_fern" || n == "azure_bluet" || n == "oxeye_daisy" ||
            n == "blue_orchid" || n == "cornflower" || n == "lily_of_the_valley" || n == "allium" ||
            n.ends_with("_tulip") || n.ends_with("_sapling") || n == "wheat" || n == "carrots" || n == "potatoes" ||
            n == "torch" || n.ends_with("_torch") || n.ends_with("_button") || n == "lever" ||
            n.ends_with("_pressure_plate") || n == "trip_wire" || n == "tripwire_hook" ||
            n == "redstone_wire" || n == "standing_sign" || n == "wall_sign" || (n.ends_with("_sign") && !n.ends_with("hanging_sign")) ||
            n == "rail" || n.ends_with("_rail") || n == "standing_banner" || n == "wall_banner" ||
            n == "nether_sprouts" || n == "crimson_roots" || n == "warped_roots" ||
            n == "nether_wart" || n == "beetroots" || n == "melon_stem" || n == "pumpkin_stem";
    }
    bool shulker_name(std::string_view n) { return n == "shulker_box" || n.ends_with("_shulker_box"); }
    bool support_name(std::string_view n, bool solid, bool shulkers) {
        if (shulkers && shulker_name(n)) return true;
        if (dangerous_name(n) || passable_name(n)) return false;
        if (has_partial_shape(n) || n.ends_with("_stairs")) return true;
        return solid && !container_name(n) && !contains_word(n, "fence") && !contains_word(n, "wall") &&
            !contains_word(n, "pane") && !contains_word(n, "door") && n != "bed" && n != "slime" && n != "slime_block";
    }
    std::optional<std::pair<float, float>> partial_outline(BlockSource* region, BlockPos pos, Block* block) {
        if (!region || !block || !block->blockLegacy) return {};
        AABB bounds{};
        if (!block->blockLegacy->getOutline(block, region, &pos, &bounds)) return {};
        float low = bounds.lower.y - pos.y, high = bounds.upper.y - pos.y;
        auto valid = [](float a, float b) {
            return std::isfinite(a) && std::isfinite(b) && a >= -.001f && b <= 1.001f && b > a;
        };
        // outlines can use world or block coordinates
        if (!valid(low, high)) {
            low = bounds.lower.y;
            high = bounds.upper.y;
            if (!valid(low, high)) return {};
        }
        return std::pair{std::max(0.f, low), std::min(1.f, high)};
    }
    template<typename Lookup>
    bool safe_mining_neighbors(const BlockPos& pos, Lookup lookup, const std::optional<BlockPos>& water_side) {
        static constexpr int offsets[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto& d : offsets) {
            const auto neighbor = pos.add(d[0], d[1], d[2]);
            Block* block = lookup(neighbor);
            const auto n = Syntropy_path::normalized_block_name(block);
            if (n.empty() || n == "unknown" || n.starts_with("info_update")) return false;
            if (fluid_name(n)) {
                if (!water_side || d[1] > 0 || !swimmable_water(n)) return false;
                const int side = std::abs(neighbor.x-water_side->x)+std::abs(neighbor.z-water_side->z);
                // the opening at foot level can fill before the second hit finishes
                const bool connected_below = d[1] < 0 && side == 1 && neighbor.y == water_side->y &&
                    Syntropy_path::is_water(lookup(*water_side));
                if (side != 0 && !connected_below) return false;
            }
            if (d[1] == 1) {
                if (n == "sand" || n == "red_sand" || n == "gravel" || n == "suspicious_sand" || n == "suspicious_gravel" ||
                    n == "dragon_egg" || n == "pointed_dripstone" || contains_word(n, "anvil") || contains_word(n, "concrete_powder")) return false;
            }
        }
        return true;
    }

    template<class Surface>
    bool open_water_diagonal(const BlockPos& from, const BlockPos& to, Surface surface) {
        return from.y == to.y && std::abs(to.x-from.x) == 1 && std::abs(to.z-from.z) == 1 &&
            surface(from) && surface(to) && surface({to.x, from.y, from.z}) && surface({from.x, from.y, to.z});
    }
}

bool Syntropy_path::chunk_has_terrain(BlockSource* region, const BlockPos& probe, int player_y, int dimension, int* reads) {
    if (!region) return false;
    const int bottom = dimension == 0 ? -64 : 0;
    const int top = dimension == 1 ? 127 : (dimension == 2 ? 255 : 319);
    const int x = chunk_of(probe.x) * 16 + 8;
    const int z = chunk_of(probe.z) * 16 + 8;
    // bedrock can return air before a chunk arrives
    const auto present = [&](int bx, int y, int bz) {
        if (reads) ++*reads;
        auto* block = region->getBlock({bx, std::clamp(y, bottom, top), bz});
        const auto name = normalized_block_name(block);
        return !name.empty() && name != "unknown" && !name.starts_with("info_update") && !is_air_like(block);
    };
    if (present(probe.x, probe.y-1, probe.z) || present(probe.x, probe.y, probe.z)) return true;
    for (const int y : {bottom, bottom+1, player_y-1, probe.y-1, 63, 72, 32})
        if (present(x, y, z)) return true;
    return false;
}

bool Syntropy_path::water_crossing::nearby(const BlockPos& p) const {
    return std::abs(p.x-to.x) <= 8 && std::abs(p.z-to.z) <= 8 && std::abs(p.y-to.y) <= 3;
}

bool Syntropy_path::water_crossing::blocks(const BlockPos& from, const BlockPos& dest, bool entering) const {
    if (std::abs(dest.y-to.y) > 2) return false;
    const int x = dest.x-to.x, z = dest.z-to.z;
    if (std::abs(x) > 4 || std::abs(z) > 4) return false;
    if (entering && avoid_entry && std::max(std::abs(x), std::abs(z)) <= 2) return true;
    // the opposite bank can still be a valid approach
    const int forward = (dest.x - from.x) * dx + (dest.z - from.z) * dz;
    if (forward <= 0) return false;
    const int along = x * dx + z * dz;
    const int across = x * dz - z * dx;
    const int squared_length = dx * dx + dz * dz;
    return along * along <= squared_length && across * across <= 4 * squared_length;
}

struct Syntropy_path::search_context {
    struct Cell {
        Block* block = nullptr;
        bool known = false, passable = false, water = false, hazard = true;
        bool solid = false, support = false, hard = false, protected_block = false;
        bool open_air = false, pool_water = false, air_like = false, flowing = false;
        bool shaped = false;
        mutable std::int8_t surface = -1, safe_water = -1;
        block_shape shape{0.f, 1.f, false};
    };
    // only material properties carry over to the next search slice
    struct Cache {
        std::unordered_map<std::string, Cell> materials[2];
        std::unordered_map<BlockPos, BlockPos, pos_hash> witnesses;
    };
    Cache* cache = nullptr;
    BlockSource* region;
    int reads = 0;
    std::pmr::unordered_map<BlockPos, Cell, pos_hash> cells;
    std::pmr::unordered_map<Block*, Cell> types;
    std::pmr::unordered_map<BlockPos, bool, pos_hash> hard_neighbors;
    std::pmr::unordered_map<Block*, mining::estimate> mining_costs;
    std::pmr::unordered_map<BlockPos, bool, pos_hash> dry_cuts;
    std::pmr::unordered_map<BlockPos, bool, pos_hash> chunks;
    std::pmr::unordered_map<BlockPos, float, pos_hash> danger;
    Cell unknown;
    int dimension = -1, player_y = 0;
    bool walk_on_shulkers, missing = false, blocked_by_mob = false;
    search_context(BlockSource* source, bool allow_shulkers, std::size_t reserve = 2048,
                   std::pmr::memory_resource* memory = std::pmr::get_default_resource())
        : region(source), cells(memory), types(memory), hard_neighbors(memory), mining_costs(memory),
          dry_cuts(memory), chunks(memory), danger(memory), walk_on_shulkers(allow_shulkers) {
        cells.reserve(reserve);
    }
    static BlockPos chunk_key(const BlockPos& p) { return {chunk_of(p.x), 0, chunk_of(p.z)}; }
    float risk(const BlockPos& p, const search_options& options) {
        auto [it, inserted] = danger.try_emplace(p, 0.f);
        if (inserted) it->second = mob_avoidance::risk(region, options.mobs, mob_avoidance::centre(p));
        return it->second;
    }
    bool unsafe_bank(const BlockPos& pos, const search_options& options) {
        if (options.mobs.empty() || risk(pos, options) < .6f) return false;
        blocked_by_mob = true;
        return true;
    }
    bool observed(const BlockPos& p) {
        if (dimension < 0) return true;
        auto [it, fresh] = chunks.try_emplace(chunk_key(p), false);
        if (fresh) {
            if (cache) {
                const auto witness = cache->witnesses.find(chunk_key(p));
                if (witness != cache->witnesses.end()) {
                    auto* block = region->getBlock(witness->second);
                    ++reads;
                    const auto name = normalized_block_name(block);
                    if (!name.empty() && name != "unknown" && !name.starts_with("info_update") && !is_air_like(block)) {
                        it->second = true;
                        return true;
                    }
                    cache->witnesses.erase(witness);
                }
            }
            it->second = chunk_has_terrain(region, p, player_y, dimension, &reads);
        }
        return it->second;
    }
    std::optional<BlockPos> unloaded_neighbor(const BlockPos& p, const BlockPos& target) {
        if (dimension < 0 || ((p.x & 15) != 0 && (p.x & 15) != 15 && (p.z & 15) != 0 && (p.z & 15) != 15)) return {};
        const auto key = chunk_key(p);
        std::optional<BlockPos> edge;
        double nearest = std::numeric_limits<double>::infinity();
        static constexpr int sides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        // a contour can reach an unloaded chunk on the far side of the mountain
        for (const auto& side : sides) {
            const auto next = p.add(side[0], 0, side[1]);
            if (chunk_key(next) == key || observed(next)) continue;
            const double distance = std::hypot(double(next.x)-target.x, double(next.z)-target.z);
            if (distance >= nearest) continue;
            nearest = distance;
            edge = next;
        }
        return edge;
    }
    const Cell& at(const BlockPos& pos) {
        auto found = cells.find(pos);
        if (found != cells.end()) return found->second;
        Block* block = region->getBlock(pos);
        ++reads;
        auto type = types.find(block);
        Cell cell;
        if (type != types.end()) {
            cell = type->second;
        } else {
            const auto name = normalized_block_name(block);
            const bool solid = isSolid(block);
            auto* material = cache ? &cache->materials[solid ? 1 : 0] : nullptr;
            const auto classify = [&] {
                Cell cell;
                cell.known = !name.empty() && name != "unknown" && !name.starts_with("info_update");
                cell.passable = passable_name(name);
                cell.water = !solid && swimmable_water(name);
                cell.hazard = dangerous_name(name);
                cell.solid = solid;
                cell.support = support_name(name, solid, walk_on_shulkers);
                cell.hard = unbreakable_name(name);
                cell.protected_block = protected_name(name);
                cell.shaped = has_partial_shape(name);
                cell.open_air = name == "air" || name == "cave_air";
                cell.pool_water = !solid && name == "water";
                cell.air_like = air_name(name);
                cell.flowing = name == "flowing_water";
                return cell;
            };
            if (material) {
                if (material->size() >= 512) material->clear();
                auto [it, fresh] = material->try_emplace(name);
                if (fresh) it->second = classify();
                cell = it->second;
            } else {
                cell = classify();
            }
            cell.block = block;
            types.emplace(block, cell);
        }
        if (!cell.known) {
            missing = true;
            return cells.emplace(pos, unknown).first->second;
        }
        if (dimension >= 0) {
            if (!cell.air_like) {
                const auto key = chunk_key(pos);
                chunks[key] = true;
                if (cache) cache->witnesses.try_emplace(key, pos);
            } else if (!observed(pos)) {
                missing = true;
                return unknown;
            }
        }
        // blocks with the same name can have different floor heights
        cell.shape = cell.shaped ? shape_at(region, pos, block, walk_on_shulkers)
                                 : block_shape{0.f, cell.passable ? 0.f : 1.f, cell.support};
        cell.support = cell.shape.supports;
        // a single snow layer has an empty collision box, dont cache that by block name
        if (cell.shaped && !cell.hazard && cell.shape.top == 0.f) cell.passable = true;
        return cells.emplace(pos, cell).first->second;
    }
    bool surface(const BlockPos& node) {
        const auto& cell = at(node);
        if (!cell.water) return false;
        if (cell.surface < 0) {
            const auto& ceiling = at(node.add(0, 2, 0));
            cell.surface = at(node.add(0, 1, 0)).passable && (ceiling.passable ||
                (ceiling.known && !ceiling.hazard && ceiling.shape.bottom >= swim_feet_offset + 1.8f - 2.f));
        }
        return cell.surface != 0;
    }
    bool safe_water(const BlockPos& node) {
        const auto& water = at(node);
        if (!water.water) return false;
        if (water.safe_water >= 0) return water.safe_water != 0;
        // only the position cache owns this result, never copy it to the material cache
        water.safe_water = 0;
        const auto& floor = at(node.add(0, -1, 0));
        if (!floor.known || (!floor.water && !floor.support)) return false;
        static constexpr int sides[][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (const auto& side : sides) {
            const auto near = node.add(side[0], 0, side[1]);
            const auto& cell = at(near);
            if (!cell.known || (cell.hazard && !cell.water)) return false;
            const auto& head = at(near.add(0, 1, 0));
            if (!head.known || (head.hazard && !head.water)) return false;
            if (cell.water) {
                const auto& under = at(near.add(0, -1, 0));
                if (!under.known || (under.hazard && !under.water)) return false;
            } else if (cell.passable) {
                // dont let a sideways push send us down an open shaft
                const auto& below = at(near.add(0, -1, 0));
                if (below.water || below.support) continue;
                if (!below.passable) return false;
                const auto& lower = at(near.add(0, -2, 0));
                if (!lower.water && !lower.support) return false;
            }
        }
        water.safe_water = 1;
        return true;
    }

    bool safe_cut(const BlockPos& pos, const std::optional<BlockPos>& water_side) {
        const auto lookup = [&](const BlockPos& p) { return at(p).block; };
        if (water_side) return safe_mining_neighbors(pos, lookup, water_side);
        const auto [it, fresh] = dry_cuts.try_emplace(pos, false);
        if (fresh) it->second = safe_mining_neighbors(pos, lookup, {});
        return it->second;
    }

    bool gap_clear(const BlockPos& from, const BlockPos& to) {
        const int dx = to.x-from.x, dz = to.z-from.z, distance = std::abs(dx)+std::abs(dz);
        if (from.y != to.y || (dx != 0 && dz != 0) || distance < 2 || distance > 3) return false;
        const int sx = dx/distance, sz = dz/distance;
        for (int i = 0; i <= distance; ++i) {
            const auto node = from.add(sx*i, 0, sz*i);
            const auto& floor = at(node.add(0, -1, 0));
            if (i == 0 || i == distance) {
                if (!floor.support || floor.shape.top < .999f || normalized_block_name(floor.block).ends_with("_stairs")) return false;
            } else {
                if (!floor.passable) return false;
                // a missed jump needs open water or a floor within four blocks of takeoff
                bool recoverable = false;
                for (int depth = 2; depth <= 5; ++depth) {
                    const auto pos = node.add(0, -depth, 0);
                    const auto& below = at(pos);
                    if (below.support || surface(pos)) {
                        recoverable = true;
                        break;
                    }
                    if (!below.passable) break;
                }
                if (!recoverable) return false;
            }
            // near the top of the arc the head rises above the third cell
            for (int height = 0; height < 4; ++height)
                if (!at(node.add(0, height, 0)).passable) return false;
        }
        return true;
    }

    std::optional<BlockPos> water_landing(const BlockPos& from, int dx, int dz) {
        const auto& ledge = at(from.add(0, -1, 0));
        if (!ledge.support || ledge.shape.top < .999f || is_shulker(ledge.block) ||
            normalized_block_name(ledge.block).ends_with("_stairs") || !at(from).passable || !at(from.add(0, 1, 0)).passable)
            return {};
        const auto lip = from.add(dx, 0, dz);
        const auto centre = lip.add(dx, 0, dz);
        // the whole body needs clearance off the ledge and into the water
        for (int depth = -1; depth <= max_water_drop; ++depth) {
            const auto edge = lip.add(0, -depth, 0);
            const auto p = centre.add(0, -depth, 0);
            const auto& near_cell = at(edge);
            const auto& far_cell = at(p);
            if (near_cell.open_air && far_cell.open_air) continue;
            if (depth < 8 || p.y < -62 || !near_cell.pool_water || !far_cell.pool_water) return {};
            for (int x = -1; x <= 1; ++x)
                for (int z = -1; z <= 1; ++z) {
                    const auto surface = p.add(x, 0, z);
                    if (!at(surface.add(0, 1, 0)).open_air || !at(surface.add(0, 2, 0)).open_air) return {};
                    for (int y = 0; y < 3; ++y)
                        if (!at(surface.add(0, -y, 0)).pool_water) return {};
                }
            return p;
        }
        return {};
    }

    bool hard_near(const BlockPos& feet) {
        auto old = hard_neighbors.find(feet);
        if (old != hard_neighbors.end()) return old->second;
        bool blocked = false;
        for (int y = 0; y <= 1 && !blocked; ++y)
            for (int x = -1; x <= 1 && !blocked; ++x)
                for (int z = -1; z <= 1; ++z)
                    if ((x || z) && at(BlockPos(feet.x + x, feet.y + y, feet.z + z)).hard) {
                        blocked = true;
                        break;
                    }
        hard_neighbors.emplace(feet, blocked);
        return blocked;
    }
};

Syntropy_path::path_goal Syntropy_path::make_block_goal(const BlockPos& pos) {
    path_goal goal;
    goal.target = pos;
    return goal;
}
Syntropy_path::path_goal Syntropy_path::make_near_goal(const BlockPos& pos, float radius) {
    path_goal goal = make_block_goal(pos);
    goal.type = goal_kind::near;
    goal.near_radius = std::max(0.f, radius);
    return goal;
}
Syntropy_path::path_goal Syntropy_path::make_interact_goal(const BlockPos& pos, float reach) {
    path_goal goal = make_near_goal(pos, std::clamp(reach, 1.3f, 4.25f));
    goal.type = goal_kind::interact;
    return goal;
}
Syntropy_path::path_goal Syntropy_path::make_xz_goal(int x, int z) {
    path_goal goal = make_block_goal(BlockPos(x, 0, z));
    goal.type = goal_kind::xz;
    return goal;
}
Syntropy_path::path_goal Syntropy_path::make_directional_goal(const BlockPos& start, int x, int z,
                                                    int distance, float penalty) {
    path_goal goal;
    goal.type = goal_kind::directional_axis;
    if (std::abs(x) >= std::abs(z)) {
        goal.dir_x = x >= 0 ? 1 : -1;
        goal.dir_z = 0;
    }
    else {
        goal.dir_x = 0;
        goal.dir_z = z >= 0 ? 1 : -1;
    }
    goal.axis_x = start.x;
    goal.axis_z = start.z;
    goal.forward_distance = std::max(1, distance);
    goal.axis_penalty = std::max(0.f, penalty);
    goal.target = BlockPos(start.x + goal.dir_x * goal.forward_distance, start.y,
                          start.z + goal.dir_z * goal.forward_distance);
    return goal;
}
std::string Syntropy_path::normalized_block_name(Block* block) {
    if (!block || !block->blockLegacy) return {};
    std::string name = block->blockLegacy->mName;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}
bool Syntropy_path::is_air_like(Block* block) { return air_name(normalized_block_name(block)); }
bool Syntropy_path::is_water(Block* block) { return swimmable_water(normalized_block_name(block)) && !isSolid(block); }
bool Syntropy_path::is_fluid(Block* block) { return fluid_name(normalized_block_name(block)); }
bool Syntropy_path::is_dangerous(Block* block) { return dangerous_name(normalized_block_name(block)); }
bool Syntropy_path::is_unbreakable(Block* block) { return unbreakable_name(normalized_block_name(block)); }
bool Syntropy_path::is_container(Block* block) { return container_name(normalized_block_name(block)); }
bool Syntropy_path::is_protected(Block* block) { return protected_name(normalized_block_name(block)); }
bool Syntropy_path::can_safely_break(BlockSource* region, const BlockPos& pos, bool allow_container_break,
                                  std::optional<BlockPos> water_side) {
    if (!region) return false;
    Block* block = region->getBlock(pos);
    if (!block || !block->blockLegacy || is_dangerous(block)) return false;
    if (is_protected(block) && !(allow_container_break && is_container(block))) return false;
    return safe_mining_neighbors(pos, [&](const BlockPos& p) {return region->getBlock(p);}, water_side);
}
bool Syntropy_path::isSolid(Block* block) {
    return block && block->blockLegacy && block->blockLegacy->isSolid();
}
bool Syntropy_path::is_body_passable(Block* block, bool allow_water) {
    const auto name = normalized_block_name(block);
    return (allow_water && swimmable_water(name) && !isSolid(block)) || passable_name(name);
}
bool Syntropy_path::body_passable_at(BlockSource* region, const BlockPos& pos, bool allow_water) {
    if (!region) return false;
    auto* block = region->getBlock(pos);
    if (is_body_passable(block, allow_water)) return true;
    return normalized_block_name(block) == "snow_layer" && shape_at(region, pos, block).top == 0.f;
}
bool Syntropy_path::is_shulker(Block* block) { return shulker_name(normalized_block_name(block)); }
bool Syntropy_path::is_safe_support(Block* block, bool walk_on_shulkers) {
    const auto name = normalized_block_name(block);
    return support_name(name, isSolid(block), walk_on_shulkers);
}
bool Syntropy_path::is_replaceable(BlockSource* region, const BlockPos& pos, Block* block) {
    return region && block && block->blockLegacy && block->blockLegacy->canBeBuiltOver(region, pos);
}
Syntropy_path::block_shape Syntropy_path::shape_at(BlockSource* region, BlockPos pos, Block* block, bool shulkers) {
    const auto name = normalized_block_name(block);
    if (passable_name(name)) return {0.f, 0.f, false};
    if (!region || !block || !block->blockLegacy || dangerous_name(name)) return {0.f, 1.f, false};
    if (!has_partial_shape(name)) return {0.f, 1.f, support_name(name, isSolid(block), shulkers)};
    if (name == "carpet" || (name.ends_with("_carpet") && name != "pale_moss_carpet"))
        return {0.f, 1.f / 16.f, true};
    const auto outline = partial_outline(region, pos, block);
    if (!outline) return {0.f, 1.f, false};
    const auto [low, high] = *outline;
    if (name == "snow_layer") {
        // bedrock 1.21.2 snow outlines include one more eighth than the collision box
        const float layers = std::round(high * 8.f);
        if (std::abs(low) > .001f || layers < 1.f || layers > 8.f ||
            std::abs(high - layers / 8.f) > .001f) return {0.f, 1.f, false};
        const float collision = (layers - 1.f) / 8.f;
        return {0.f, collision, collision > 0.f};
    }
    const bool lantern = name == "lantern" || name.ends_with("_lantern");
    return {std::max(0.f, low), std::min(1.f, high), !lantern || low < .001f};
}

int Syntropy_path::jumpable_gap(float travel_speed, bool sprint) {
    const float horizontal = .24f * std::clamp(travel_speed, .25f, 1.25f) * (sprint ? 1.30f : 1.f);
    if (sprint && horizontal >= .225f) return 2;
    return horizontal >= .16f ? 1 : 0;
}

bool Syntropy_path::gap_clear(BlockSource* region, const BlockPos& from, const BlockPos& to, bool shulkers) {
    if (!region) return false;
    search_context cells(region, shulkers, 32);
    return cells.gap_clear(from, to);
}

bool Syntropy_path::has_footing(BlockSource* region, double x, double z, float min_feet_y, float max_feet_y, bool shulkers) {
    if (!region || !std::isfinite(min_feet_y) || !std::isfinite(max_feet_y) || min_feet_y > max_feet_y ||
        max_feet_y-min_feet_y > 1.f) return false;
    // a snow step can change the support cell without moving the feet a full block
    constexpr double radius = .2999;
    constexpr float tolerance = .035f;
    for (int bx = int(std::floor(x-radius)); bx <= int(std::floor(x+radius)); ++bx)
        for (int bz = int(std::floor(z-radius)); bz <= int(std::floor(z+radius)); ++bz)
            for (int y = int(std::ceil(min_feet_y-tolerance))-1; y <= int(std::floor(max_feet_y+tolerance)); ++y) {
                const BlockPos below(bx, y, bz);
                const auto shape = shape_at(region, below, region->getBlock(below), shulkers);
                const float surface = y + shape.top;
                if (shape.supports && surface >= min_feet_y-tolerance && surface <= max_feet_y+tolerance) return true;
            }
    return false;
}

std::optional<BlockPos> Syntropy_path::water_contact(LocalPlayer* player, BlockSource* region) {
    if (!player || !region) return {};
    const auto p = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(player_feet_y(player));
    const BlockPos centre{int(std::floor(p.x)), int(std::floor(feet + .015f)), int(std::floor(p.z))};
    Block* base = region->getBlock(centre);
    if (is_water(base)) return centre;
    if (is_dangerous(base)) return {};
    const BlockPos torso{centre.x, int(std::floor(feet + .8f)), centre.z};
    if (torso.y != centre.y && is_water(region->getBlock(torso))) return torso;
    if (player->onGround()) return {};
    // the edge of the body can enter water before the center or the contact flag
    for (int x = int(std::floor(p.x-.29f)); x <= int(std::floor(p.x+.29f)); ++x)
        for (int z = int(std::floor(p.z-.29f)); z <= int(std::floor(p.z+.29f)); ++z) {
            const BlockPos edge{x, centre.y, z};
            if (edge != centre && is_water(region->getBlock(edge))) return edge;
        }
    if (player->isInWater()) {
        const BlockPos toe{centre.x, int(std::floor(feet-.08f)), centre.z};
        if (toe.y != centre.y && is_water(region->getBlock(toe))) return toe;
    }
    return {};
}

bool Syntropy_path::surface_water(BlockSource* region, const BlockPos& node) {
    return region && is_water(region->getBlock(node)) && body_passable_at(region, node.add(0, 1, 0)) &&
           clear_span(region, node.add(0, 2, 0), node.y+swim_feet_offset, node.y+swim_feet_offset+1.8f);
}

bool Syntropy_path::safe_swim_diagonal(BlockSource* region, const BlockPos& from, const BlockPos& to) {
    if (!region) return false;
    search_context cells(region, false, 48);
    return open_water_diagonal(from, to, [&](const BlockPos& p) {return cells.surface(p) && cells.safe_water(p);});
}

bool Syntropy_path::safe_surface(BlockSource* region, const BlockPos& node, bool need_bank) {
    if (!region) return false;
    std::array<std::byte, 4096> scratch;
    std::pmr::monotonic_buffer_resource memory(scratch.data(), scratch.size());
    search_context cells(region, false, 24, &memory);
    if (!cells.surface(node) || !cells.safe_water(node)) return false;
    if (!need_bank) return true;
    search_options options;
    options.allow_swim = true;
    options.allow_break = options.allow_place = false;
    return has_bank(cells, node, options, true);
}

bool Syntropy_path::valid_water_drop(BlockSource* region, const BlockPos& from, const BlockPos& to) {
    const int dx = to.x-from.x, dz = to.z-from.z;
    if (!region || (dx && dz) || std::abs(dx)+std::abs(dz) != 2) return false;
    search_context cells(region, false, 160);
    return cells.water_landing(from, dx/2, dz/2) == to && safe_surface(region, to, true);
}

float Syntropy_path::standing_y(BlockSource* region, const BlockPos& node) {
    if (!region) return float(node.y);
    if (surface_water(region, node)) return node.y + swim_feet_offset;
    const auto floor = node.add(0, -1, 0);
    const auto shape = shape_at(region, floor, region->getBlock(floor), true);
    return shape.supports ? floor.y + shape.top : float(node.y);
}

BlockPos Syntropy_path::player_node(LocalPlayer* player, BlockSource* region, bool swim) {
    const auto position = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(player_feet_y(player));
    BlockPos node(int(std::floor(position.x)), int(std::floor(feet + .001f)), int(std::floor(position.z)));
    if (swim && region && (!player->onGround() || is_water(region->getBlock(node)))) {
        // bobbing can move the feet across a block boundary on the same water surface
        for (int dy : {0, 1, -1}) {
            auto cell = node.add(0, dy, 0);
            if (std::abs(feet-(cell.y+swim_feet_offset)) <= 1.15f && surface_water(region, cell)) return cell;
        }
    }
    if (region && player->onGround()) {
        auto* support = region->getBlock(node);
        const auto shape = shape_at(region, node, support, true);
        const float fraction = feet - node.y;
        const auto name = normalized_block_name(support);
        const bool partial = shape.top < .999f && std::abs(fraction - shape.top) < .06f;
        // the centre can reach a lower snow layer while the edge still rests on the higher one
        const bool snow_edge = !partial && name == "snow_layer" && shape.supports && fraction >= shape.top-.035f &&
            fraction-shape.top <= .60f && has_footing(region, position.x, position.z, feet, feet, true);
        if (shape.supports && (partial || snow_edge ||
            (std::abs(fraction - .5f) < .06f && name.ends_with("_stairs")))) ++node.y;
    }
    return node;
}

bool Syntropy_path::clear_span(BlockSource* region, const BlockPos& pos, float bottom, float top, bool swim) {
    if (!region || top <= pos.y || bottom >= pos.y + 1.f) return true;
    auto* block = region->getBlock(pos);
    if (is_body_passable(block, swim)) return true;
    const auto shape = shape_at(region, pos, block);
    return shape.top == 0.f || top <= pos.y + shape.bottom + .001f || bottom >= pos.y + shape.top - .001f;
}

int Syntropy_path::player_feet_y(LocalPlayer* player) {
    if (!player) return 0;
    return static_cast<int>(std::floor((player->aabbShape ? player->aabbShape->aabb.lower.y : player->getPos().y) + 0.05f));
}

namespace {
constexpr int face_normal[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
bool visible_point(BlockSource* region, const Vec3<float>& eye, const BlockPos& target, const Vec3<float>& end, float reach) {
    if (!region || !std::isfinite(reach)) return false;
    const float dx = end.x - eye.x, dy = end.y - eye.y, dz = end.z - eye.z;
    const float length = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(length) || length > reach || length < 0.01f) return false;

    const int samples = std::max(1, static_cast<int>(std::ceil(length / 0.10f)));
    BlockPos previous{};
    bool open = false;
    for (int i = 0; i <= samples; ++i) {
        const float t = static_cast<float>(i) / samples;
        const BlockPos p(static_cast<int>(std::floor(eye.x + dx * t)),
                         static_cast<int>(std::floor(eye.y + dy * t)),
                         static_cast<int>(std::floor(eye.z + dz * t)));
        if (p == target) return true;
        if (i == 0 || p != previous) {
            previous = p;
            open = Syntropy_path::is_body_passable(region->getBlock(p), true);
        }
        if (open) continue;
        const float ray_y = eye.y + dy*t;
        auto* block = region->getBlock(p);
        // thin snow doesnt block walking, but the native selection ray can still hit it
        if (Syntropy_path::normalized_block_name(block) == "snow_layer") {
            const auto outline = partial_outline(region, p, block);
            if (!outline || (ray_y+.001f > p.y+outline->first && ray_y-.001f < p.y+outline->second)) return false;
        } else if (!Syntropy_path::clear_span(region, p, ray_y-.001f, ray_y+.001f, true)) return false;
    }
    return false;
}
}

bool Syntropy_path::can_interact(BlockSource* region, const Vec3<float>& eye, const BlockPos& target, float reach) {
    return visible_point(region, eye, target, {target.x+.5f, target.y+.5f, target.z+.5f}, reach);
}

Vec3<float> Syntropy_path::face_point(const BlockPos& block, uint8_t face) {
    const auto& n = face_normal[face];
    return {block.x+.5f+n[0]*.48f, block.y+.5f+n[1]*.48f, block.z+.5f+n[2]*.48f};
}

std::optional<uint8_t> Syntropy_path::mining_face(BlockSource* region, const Vec3<float>& eye, const BlockPos& block, float reach) {
    std::optional<uint8_t> best;
    float nearest = reach*reach;
    for (uint8_t face = 0; face < 6; ++face) {
        const auto p = face_point(block, face);
        const auto delta = eye.sub(p);
        const auto& n = face_normal[face];
        if (delta.x*n[0]+delta.y*n[1]+delta.z*n[2] < .02f) continue;
        const float distance = delta.squaredlen();
        if (distance <= nearest && visible_point(region, eye, block, p, reach)) {
            best = face;
            nearest = distance;
        }
    }
    return best;
}
float Syntropy_path::heuristic(const path_goal& goal, const BlockPos& pos) {
    const float dx = std::abs(static_cast<float>(pos.x - goal.target.x));
    const float dy = std::abs(static_cast<float>(pos.y - goal.target.y));
    const float dz = std::abs(static_cast<float>(pos.z - goal.target.z));
    const float octile = std::max(dx, dz) + 0.41421356f * std::min(dx, dz);
    switch (goal.type) {
    case goal_kind::dry_bank: return 0.f;
    case goal_kind::coordinates: return octile;
    case goal_kind::block: return std::max(octile, dy);
    case goal_kind::xz: return octile;
    case goal_kind::work:
    case goal_kind::interact:
        return std::max(0.f, std::hypot(std::hypot(dx, dz), float(pos.y+1.12f-goal.target.y)) - goal.near_radius - 1.f)*.7f;
    case goal_kind::near: return std::max(0.f, std::sqrt(dx*dx + dy*dy + dz*dz) - goal.near_radius) * 0.8f;
    case goal_kind::directional_axis: {
        const int x = pos.x - goal.axis_x, z = pos.z - goal.axis_z;
        const float progress = static_cast<float>(x * goal.dir_x + z * goal.dir_z);
        const float lateral = std::abs(static_cast<float>(-x * goal.dir_z + z * goal.dir_x));
        return std::max(0.f, goal.forward_distance - progress) + lateral * goal.axis_penalty + dy * 1.25f;
    }
    }
    return octile;
}
bool Syntropy_path::reached(const path_goal& goal, const BlockPos& pos, BlockSource* region, bool walk_on_shulkers) {
    switch (goal.type) {
    case goal_kind::dry_bank: {
        const auto floor = pos.add(0, -1, 0);
        if (!region || !shape_at(region, floor, region->getBlock(floor), walk_on_shulkers).supports ||
            is_water(region->getBlock(pos))) return false;
        const auto y = standing_y(region, pos);
        return clear_span(region, pos, y, y+1.8f) && clear_span(region, pos.add(0, 1, 0), y, y+1.8f);
    }
    // manual travel ends on this column, work and interaction still need the real height
    case goal_kind::coordinates: return pos.x == goal.target.x && pos.z == goal.target.z;
    case goal_kind::block: return pos == goal.target;
    case goal_kind::xz: return pos.x == goal.target.x && pos.z == goal.target.z;
    case goal_kind::near: {
        const float x = static_cast<float>(pos.x - goal.target.x), y = static_cast<float>(pos.y - goal.target.y), z = static_cast<float>(pos.z - goal.target.z);
        return x*x + y*y + z*z <= goal.near_radius * goal.near_radius;
    }
    case goal_kind::work: {
        if (!region) return false;
        const auto floor = pos.add(0, -1, 0);
        if (!shape_at(region, floor, region->getBlock(floor), walk_on_shulkers).supports) return false;
        const float surface = standing_y(region, pos);
        if (pos.x == goal.target.x && pos.z == goal.target.z &&
            goal.target.y >= int(std::floor(surface)) - 1 && goal.target.y <= surface+1.8f) return false;
        return clear_span(region, pos, surface, surface+1.8f) && clear_span(region, pos.add(0, 1, 0), surface, surface+1.8f) &&
            can_interact(region, {pos.x+.5f, surface+1.62f, pos.z+.5f}, goal.target, goal.near_radius-.15f);
    }
    case goal_kind::interact: {
        const auto floor = pos.add(0, -1, 0);
        if (!region || !shape_at(region, floor, region->getBlock(floor), walk_on_shulkers).supports) return false;
        const float surface = standing_y(region, pos);
        return clear_span(region, pos, surface, surface+1.8f) && clear_span(region, pos.add(0, 1, 0), surface, surface+1.8f) &&
            can_interact(region, {pos.x+.5f, surface+1.62f, pos.z+.5f}, goal.target, std::max(1.f, goal.near_radius-.25f));
    }
    case goal_kind::directional_axis:
        return (pos.x - goal.axis_x) * goal.dir_x + (pos.z - goal.axis_z) * goal.dir_z >= goal.forward_distance;
    }
    return false;
}
mining::estimate Syntropy_path::break_cost(Block* block, const search_options& options) {
    if (options.mining_time) return options.mining_time(block);
    const auto material = mining::properties(normalized_block_name(block));
    const float speed = options.tool_speed ? options.tool_speed(block) : 1.f;
    return {mining::break_ticks(material, speed, speed > 1.f ? 1 : 0), 4.f};
}
bool Syntropy_path::can_occupy(search_context& context, const BlockPos& pos, const search_options& options,
                              float bottom, float top, std::vector<BlockPos>& breaks, float& extra,
                              const std::optional<BlockPos>& water_side) {
    if (top <= pos.y + .001f || bottom >= pos.y + 1.f - .001f) return true;
    const auto& c = context.at(pos);
    if (!c.known) return false;
    if (c.passable || top <= pos.y + c.shape.bottom + .001f || bottom >= pos.y + c.shape.top - .001f) return true;
    if (c.water) return options.allow_swim && pos.y <= bottom+.001f;
    if (c.hazard || c.hard || !options.allow_break) return false;
    if (options.constrain_break && (pos.x<options.break_min.x || pos.x>options.break_max.x || pos.y<options.break_min.y || pos.y>options.break_max.y || pos.z<options.break_min.z || pos.z>options.break_max.z)) return false;
    if (std::find(options.protected_break_cells.begin(), options.protected_break_cells.end(), pos) != options.protected_break_cells.end()) return false;
    if (c.protected_block && !(options.allow_container_break && is_container(c.block))) return false;
    if (!context.safe_cut(pos, water_side)) return false;
    if (std::find(breaks.begin(), breaks.end(), pos) != breaks.end()) return true;
    auto [price, fresh] = context.mining_costs.try_emplace(c.block);
    if (fresh) price->second = break_cost(c.block, options);
    const auto [ticks, setup] = price->second;
    if (!std::isfinite(ticks) || ticks <= 0.f) return false;
    // floating costs more even with our head above water, dont charge the slot change five times
    const float cost = (ticks*(water_side ? 5.f : 1.f)+setup)*options.walk_per_tick*options.walk_cost;
    if (!std::isfinite(cost) || cost >= options.hazard_cost) return false;
    breaks.push_back(pos);
    extra += cost + (options.prefer_walking ? options.break_base_cost : 0.f);
    return true;
}
bool Syntropy_path::evaluate_stand(search_context& context, const BlockPos& from, const BlockPos& dest,
                                  step_kind base_type, const search_options& options, move_candidate& out) {
    out = move_candidate{};
    if (std::find(options.blocked_cells.begin(), options.blocked_cells.end(), dest) != options.blocked_cells.end()) return false;
    float extra = 0.f;
    std::vector<BlockPos> breaks;
    const BlockPos ground_pos(dest.x, dest.y-1, dest.z);
    const auto& ground = context.at(ground_pos);
    if (!ground.known) return false;
    const auto& body = context.at(dest);
    if (!body.known || (!body.water && !options.allow_place && !ground.support)) return false;
    const auto& previous = context.at(from.add(0, -1, 0));
    const bool from_water = options.allow_swim && context.surface(from);
    const auto water_side = from_water && options.prefer_walking ? std::optional<BlockPos>{from} : std::nullopt;
    const bool swimming = body.water;
    if ((from_water || swimming) && std::any_of(options.failed_crossings.begin(), options.failed_crossings.end(),
        [&](const water_crossing& c) {
            return c.blocks(from, dest, !from_water && swimming);
        })) return false;
    if (swimming && (!options.allow_swim || (!context.surface(dest) && !(from_water && options.allow_break && options.prefer_walking)))) return false;
    if (context.at(dest.add(0, 1, 0)).water || (swimming && !context.safe_water(dest))) return false;
    const float from_y = from_water ? from.y+swim_feet_offset : (previous.support ? from.y-1.f+previous.shape.top : float(from.y));
    const float dest_y = swimming ? dest.y+swim_feet_offset : (ground.support ? ground_pos.y+ground.shape.top : float(dest.y));
    const float rise = dest_y - from_y;
    const float max_drop = swimming && ground.water ? max_water_entry_drop : 1.01f;
    if (rise > 1.01f || rise < -max_drop) return false;
    if (swimming && rise < -1.01f && !has_bank(context, dest, options, true)) return false;
    const float crest = std::max(from_y, dest_y) + (rise > .6f ? .20f : 0.f);
    // check headroom at both ends of a climb and when leaving a ledge
    auto check_column = [&](const BlockPos& node, float floor_y) {
        const float top = crest + 1.8f;
        for (int y = node.y; y+0.f < top-.001f; ++y) {
            if (!can_occupy(context, {node.x, y, node.z}, options, floor_y, top, breaks, extra, water_side)) return false;
        }
        return true;
    };
    if (!check_column(dest, dest_y) || (crest>from_y+.001f && !check_column(from, from_y))) return false;
    bool place = false;
    if (from_water && swimming && !context.surface(dest) && breaks.empty()) return false;
    if (!swimming) {
        if (ground.hazard) return false;
        if (!ground.support) {
            if (!options.allow_place || ground.protected_block ||
                std::find(options.protected_place_cells.begin(), options.protected_place_cells.end(), ground_pos) != options.protected_place_cells.end() ||
                !is_replaceable(context.region, ground_pos, ground.block)) return false;

            bool anchored = false;
            static constexpr int sides[5][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}};
            for (const auto& d : sides) {
                const auto& support = context.at(BlockPos(ground_pos.x+d[0], ground_pos.y+d[1], ground_pos.z+d[2]));
                if (support.support && !support.protected_block) anchored = true;
            }
            if (!anchored) return false;
            place = true;
            extra += options.place_cost;
        }
    }
    float cost = options.walk_cost;
    if (base_type == step_kind::diagonal) cost = options.diagonal_cost;
    else if (base_type == step_kind::jump_up) cost = options.jump_cost;
    else if (base_type == step_kind::step_down) cost = options.step_down_cost;
    if (swimming) {
        const float length = base_type == step_kind::diagonal ? 1.41421356f : 1.f;
        const float pace = options.walk_per_tick/std::max(.03f, options.swim_per_tick);
        cost += length*(std::max(0.f, pace-1.f)+(context.at(dest).flowing ? 2.f : .25f));
        if (!from_water) cost += 1.f;
        if (from_water && rise > .25f) cost += 2.f;
        if (from_water && options.current_at && std::abs(from.y-options.current_at->y) <= 1) {
            const int distance = std::max(std::abs(from.x-options.current_at->x), std::abs(from.z-options.current_at->z));
            if (distance < 6) {
                const float flow = (dest.x-from.x)*options.water_drift.x+(dest.z-from.z)*options.water_drift.y;
                const float weight = (6-distance)/6.f;
                const float against = -flow/length;
                if (distance <= 1 && against >= options.swim_per_tick) return false;
                cost += weight*length*std::clamp(against*55.f, -1.f, 12.f);
            }
        }
        cost = std::max(cost, length*options.walk_cost);
    } else if (from_water) {
        cost += 1.5f;
    }
    out.feet = dest;
    out.to_break = std::move(breaks);
    out.has_place = place;
    out.to_place = ground_pos;
    out.type = swimming ? step_kind::swim : base_type;
    if (!out.to_break.empty()) out.type = step_kind::break_traverse;
    if (place) out.type = step_kind::bridge;
    out.cost = cost + extra;
    out.valid = true;
    return true;
}
bool Syntropy_path::has_bank(search_context& context, const BlockPos& surface, const search_options& options, bool nearby) {
    // a one way drop needs a checked exit, even when the goal is in the pool
    static constexpr int sides[][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    std::array<BlockPos, 32> queue{surface};
    std::size_t count = 1;
    for (std::size_t i = 0; i < count; ++i) {
        const auto top = queue[i];
        for (const auto& side : sides) {
            const auto next = top.add(side[0], 0, side[1]);
            if (context.at(next).water) {
                if (!nearby || count == queue.size() || std::find(queue.begin(), queue.begin()+count, next) != queue.begin()+count ||
                    !context.surface(next) || !context.safe_water(next) ||
                    context.unsafe_bank(next, options)) continue;
                move_candidate swim;
                if (evaluate_stand(context, top, next, step_kind::walk, options, swim) && swim.type == step_kind::swim)
                    queue[count++] = next;
                continue;
            }
            for (int dy : {1, 0}) {
                const auto bank = next.add(0, dy, 0);
                if ((dy && !options.allow_step_up) || !context.at(bank.add(0, -1, 0)).support ||
                    !context.at(bank).passable || !context.at(bank.add(0, 1, 0)).passable ||
                    context.unsafe_bank(bank, options)) continue;
                move_candidate walk;
                if (evaluate_stand(context, top, bank, dy ? step_kind::jump_up : step_kind::walk, options, walk) &&
                    !walk.has_place && walk.to_break.empty()) return true;
            }
        }
    }
    return false;
}

bool Syntropy_path::evaluate_climb(search_context& context, const BlockPos& from, const BlockPos& entry,
                                   const search_options& options, move_candidate& out) {
    if (!options.allow_swim || !options.allow_water_climb || !options.allow_step_up || entry.y != from.y ||
        std::abs(entry.x-from.x)+std::abs(entry.z-from.z) != 1 || !context.at(entry).water ||
        !context.at(entry.add(0, 1, 0)).water) return false;
    const bool wet = context.surface(from);
    if (wet && !context.safe_water(from)) return false;
    if (!wet) {
        const auto& floor = context.at(from.add(0, -1, 0));
        if (!floor.support || floor.shape.top < .999f || !context.at(from).passable ||
            !context.at(from.add(0, 1, 0)).passable) return false;
    }
    if (wet && options.current_at && std::abs(from.y-options.current_at->y) <= 1 &&
        std::max(std::abs(from.x-options.current_at->x), std::abs(from.z-options.current_at->z)) <= 1 &&
        (entry.x-from.x)*options.water_drift.x+(entry.z-from.z)*options.water_drift.y <= -options.swim_per_tick) return false;
    // one edge ends in air, never publish an underwater waypoint
    auto top = entry;
    int flowing = 0;
    float risk = 0.f;
    for (;;) {
        if (top.y-entry.y > max_water_climb || !context.safe_water(top) ||
            std::find(options.blocked_cells.begin(), options.blocked_cells.end(), top) != options.blocked_cells.end()) return false;
        if (!options.mobs.empty()) {
            risk = std::max(risk, context.risk(top, options));
            if (risk >= .6f) {
                context.blocked_by_mob = true;
                return false;
            }
        }
        flowing += context.at(top).flowing;
        const auto next = top.add(0, 1, 0);
        if (!context.at(next).water) break;
        top = next;
    }
    if (!context.surface(top) || std::any_of(options.failed_crossings.begin(), options.failed_crossings.end(),
        [&](const water_crossing& c) {return c.blocks(from, top, !wet) || c.blocks(from, entry, !wet);})) return false;
    if (!has_bank(context, top, options, false)) return false;
    out = {};
    out.feet = top;
    out.type = step_kind::swim_up;
    const float rise = float(top.y-entry.y);
    out.cost = 4.f+rise*std::max(options.jump_cost, options.walk_per_tick*12.f)+flowing+8.f*risk;
    out.valid = true;
    return true;
}

bool Syntropy_path::valid_water_climb(BlockSource* region, const BlockPos& from, const BlockPos& to,
                                      const mob_avoidance::mob_contacts& mobs, int dimension) {
    if (!region) return false;
    std::array<std::byte, 16384> scratch;
    std::pmr::monotonic_buffer_resource memory(scratch.data(), scratch.size());
    search_context cells(region, false, 144, &memory);
    cells.dimension = dimension;
    cells.player_y = from.y;
    search_options options;
    options.allow_swim = options.allow_water_climb = true;
    options.allow_break = options.allow_place = false;
    options.mobs = mobs;
    move_candidate move;
    return evaluate_climb(cells, from, {to.x, from.y, to.z}, options, move) && move.feet == to;
}

void Syntropy_path::append_neighbors(search_context& context, const BlockPos& current,
                                    const search_options& options, std::vector<move_candidate>& out) {
    out.clear();
    out.reserve(24);
    static constexpr int cardinal[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto& d : cardinal) {
        const BlockPos flat(current.x+d[0], current.y, current.z+d[1]);
        move_candidate move;
        if (evaluate_stand(context, current, flat, step_kind::walk, options, move)) out.push_back(std::move(move));
        if (options.allow_water_climb && context.at(flat).water && evaluate_climb(context, current, flat, options, move))
            out.push_back(std::move(move));
        if (options.allow_step_up && (context.at(flat).support || (options.allow_swim && context.at(flat).water))) {
            if (evaluate_stand(context, current, BlockPos(flat.x, flat.y+1, flat.z), step_kind::jump_up, options, move)) out.push_back(std::move(move));
        }
        const auto down = flat.add(0, -1, 0);
        const auto& floor = context.at(down);
        if (options.allow_step_down && (floor.passable || floor.water || floor.shaped ||
            (options.allow_break && !floor.hard && !floor.hazard)) &&
            evaluate_stand(context, current, down, step_kind::step_down, options, move)) out.push_back(std::move(move));
        // a bank one block above water is two nodes above the swimming feet
        const auto entry = flat.add(0, -2, 0);
        if (options.allow_step_down && options.allow_swim && floor.passable && context.at(entry).water && context.at(entry.add(0, -1, 0)).water &&
            evaluate_stand(context, current, entry, step_kind::step_down, options, move)) out.push_back(std::move(move));
        if (options.allow_water_drop && options.allow_swim && options.allow_step_down && floor.open_air && context.at(entry).open_air) {
            const auto pool = context.water_landing(current, d[0], d[1]);
            if (pool && context.safe_water(*pool) && has_bank(context, *pool, options, true) &&
                std::find(options.blocked_cells.begin(), options.blocked_cells.end(), *pool) == options.blocked_cells.end() &&
                std::none_of(options.failed_crossings.begin(), options.failed_crossings.end(), [&](const water_crossing& c) {
                    return c.blocks(current, *pool, true);
                })) {
                move_candidate drop;
                drop.feet = *pool;
                drop.type = step_kind::water_drop;
                drop.valid = true;
                drop.cost = 14.f + (current.y-pool->y)*.45f;
                out.push_back(std::move(drop));
            }
        }
        if (options.max_jump_gap > 0 && floor.passable) {
            for (int gap = 1; gap <= std::min(options.max_jump_gap, 2); ++gap) {
                const auto landing = current.add(d[0]*(gap+1), 0, d[1]*(gap+1));
                if (std::find(options.blocked_cells.begin(), options.blocked_cells.end(), landing) != options.blocked_cells.end() ||
                    !context.gap_clear(current, landing)) continue;
                move_candidate jump;
                jump.feet = landing;
                jump.type = step_kind::gap_jump;
                jump.valid = true;
                jump.cost = (gap+1)*options.walk_cost + options.jump_cost;
                out.push_back(std::move(jump));
            }
        }
    }
    if (!options.allow_diagonal) return;
    static constexpr int diagonal[4][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    if (context.at(current).water) {
        if (options.allow_swim) for (const auto& d : diagonal) {
            const auto dest = current.add(d[0], 0, d[1]);
            if (!open_water_diagonal(current, dest, [&](const BlockPos& p) {return context.surface(p) && context.safe_water(p);})) continue;
            move_candidate move;
            if (evaluate_stand(context, current, dest, step_kind::diagonal, options, move)) out.push_back(std::move(move));
        }
        return;
    }
    if (options.safe_hard_obstacle_diagonals && context.hard_near(current)) return;
    for (const auto& d : diagonal) {
        const BlockPos dest(current.x+d[0], current.y, current.z+d[1]);
        if (options.safe_hard_obstacle_diagonals && context.hard_near(dest)) continue;
        bool clear = true;
        for (int y = 0; y <= 1; ++y) {
            if (!context.at(BlockPos(current.x+d[0], current.y+y, current.z)).passable ||
                !context.at(BlockPos(current.x, current.y+y, current.z+d[1])).passable) clear = false;
        }
        if (!clear || context.at(dest).water) continue;
        move_candidate move;
        if (evaluate_stand(context, current, dest, step_kind::diagonal, options, move)) out.push_back(std::move(move));
    }
}
bool Syntropy_path::validate_edge(search_context& context, const BlockPos& from, const path_step& step,
                                  const search_options& options) {
    const auto& dest = step.feet;
    const int dx = dest.x-from.x, dy = dest.y-from.y, dz = dest.z-from.z;
    const int distance = std::abs(dx)+std::abs(dz);
    move_candidate move;
    if (step.type == step_kind::swim_up) {
        if (!evaluate_climb(context, from, {dest.x, from.y, dest.z}, options, move) || move.feet != dest) return false;
    } else if (step.type == step_kind::gap_jump) {
        if (dy != 0 || (dx && dz) || distance < 2 || distance > std::min(options.max_jump_gap, 2)+1 ||
            !context.at(from.add(dx/distance, -1, dz/distance)).passable ||
            std::find(options.blocked_cells.begin(), options.blocked_cells.end(), dest) != options.blocked_cells.end() ||
            !context.gap_clear(from, dest)) return false;
        move.feet = dest;
        move.type = step_kind::gap_jump;
        move.cost = distance*options.walk_cost+options.jump_cost;
    } else if (step.type == step_kind::water_drop) {
        if (!options.allow_water_drop || !options.allow_swim || !options.allow_step_down || (dx && dz) || distance != 2 ||
            !context.at(from.add(dx/2, -2, dz/2)).open_air || context.water_landing(from, dx/2, dz/2) != dest ||
            !context.safe_water(dest) || !has_bank(context, dest, options, true) ||
            std::find(options.blocked_cells.begin(), options.blocked_cells.end(), dest) != options.blocked_cells.end() ||
            std::any_of(options.failed_crossings.begin(), options.failed_crossings.end(), [&](const water_crossing& c) {
                return c.blocks(from, dest, true);
            })) return false;
        move.feet = dest;
        move.type = step_kind::water_drop;
        move.cost = 14.f+(from.y-dest.y)*.45f;
    } else {
        auto type = step_kind::walk;
        if (std::abs(dx) == 1 && std::abs(dz) == 1 && dy == 0) {
            if (!options.allow_diagonal) return false;
            if (context.at(from).water) {
                if (!options.allow_swim || !open_water_diagonal(from, dest, [&](const BlockPos& p) {return context.surface(p) && context.safe_water(p);})) return false;
            } else {
                if (options.safe_hard_obstacle_diagonals && (context.hard_near(from) || context.hard_near(dest))) return false;
                for (int y = 0; y <= 1; ++y)
                    if (!context.at(from.add(dx, y, 0)).passable || !context.at(from.add(0, y, dz)).passable) return false;
                if (context.at(dest).water) return false;
            }
            type = step_kind::diagonal;
        } else if (distance == 1) {
            if (dy == 1) {
                const auto& lip = context.at(dest.add(0, -1, 0));
                if (!options.allow_step_up || (!lip.support && !(options.allow_swim && lip.water))) return false;
                type = step_kind::jump_up;
            } else if (dy == -1) {
                if (!options.allow_step_down) return false;
                type = step_kind::step_down;
            } else if (dy == -2) {
                if (!options.allow_step_down || !options.allow_swim || !context.at(dest).water || !context.at(dest.add(0, -1, 0)).water) return false;
                type = step_kind::step_down;
            } else if (dy != 0) return false;
        } else return false;
        if (!evaluate_stand(context, from, dest, type, options, move)) return false;
    }
    return move.type == step.type && move.has_place == step.has_place && (!move.has_place || move.to_place == step.to_place) &&
        move.to_break == step.to_break && move.cost > 0.f && std::isfinite(move.cost) && move.cost <= step.step_cost+.0001f;
}

bool Syntropy_path::has_side_exit(BlockSource* region, const BlockPos& junction, const std::deque<BlockPos>& trail,
                               const search_options& options) {
    search_options walk = options;
    walk.allow_break = walk.allow_place = walk.allow_water_drop = walk.allow_water_climb = false;
    search_context cells(region, walk.walk_on_shulkers, 96);
    cells.dimension = walk.dimension;
    cells.player_y = junction.y;
    std::vector<move_candidate> exits, next;
    append_neighbors(cells, junction, walk, exits);
    auto unvisited = [&](const BlockPos& p) { return std::find(trail.begin(), trail.end(), p) == trail.end(); };
    for (const auto& exit : exits) {
        if (!unvisited(exit.feet)) continue;
        append_neighbors(cells, exit.feet, walk, next);
        for (const auto& n : next) {
            // the next row in a wide tunnel still belongs to the same passage
            const bool alongside = std::any_of(trail.begin(), trail.end(), [&](const BlockPos& p) {
                return std::abs(n.feet.x-p.x) <= 1 && std::abs(n.feet.y-p.y) <= 1 && std::abs(n.feet.z-p.z) <= 1;
            });
            if (!alongside) return true;
        }
    }
    return false;
}

Syntropy_path::search_result Syntropy_path::probe_passage(BlockSource* region, const BlockPos& start,
                                               const path_goal& goal, const search_options& options) {
    search_result best;
    if (!region || !options.allow_break || !options.tool_speed) return best;
    search_context cells(region, options.walk_on_shulkers, 128);
    cells.dimension = options.dimension;
    cells.player_y = start.y;
    bool roof = false;
    for (int y = 2; y <= 5; ++y) roof = roof || cells.at(start.add(0, y, 0)).solid;
    if (!roof || !cells.at(start.add(0, -1, 0)).support) return best;

    const double gx = double(goal.target.x)-start.x, gz = double(goal.target.z)-start.z;
    const double distance = std::hypot(gx, gz);
    if (distance <= 2.) return best;
    double best_score = 0.;
    constexpr int directions[][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto& dir : directions) {
        const double forward = (dir[0]*gx+dir[1]*gz)/distance;
        if (forward <= 0.) continue;
        const int rise = options.allow_step_up && goal.target.y>start.y+1 ? 1 : 0;
        for (int dy = 0; dy <= rise; ++dy) {
            std::vector<path_step> steps(1);
            steps.front().feet = start;
            std::vector<BlockPos> faces;
            float cost = 0.f;
            for (int length = 1; length <= 3; ++length) {
                const auto from = steps.back().feet, dest = from.add(dir[0], dy, dir[1]);
                move_candidate move;
                if (!evaluate_stand(cells, from, dest, dy ? step_kind::jump_up : step_kind::walk, options, move) ||
                    move.has_place || move.to_break.empty()) break;
                if (!options.mobs.empty() && cells.risk(dest, options) >= .6f) break;
                bool equipped = true;
                for (const auto& pos : move.to_break) {
                    if (options.tool_speed(cells.at(pos).block) <= 0.f) {
                        equipped = false;
                        break;
                    }
                    if (std::find(faces.begin(), faces.end(), pos) == faces.end()) faces.push_back(pos);
                }
                if (!equipped || faces.size() > 6) break;
                path_step step;
                step.feet = dest;
                step.type = move.type;
                step.step_cost = move.cost;
                step.to_break = std::move(move.to_break);
                cost += step.step_cost;
                steps.push_back(std::move(step));
                const double score = length*(forward+.40*dy)/(1.+cost*.025);
                if (score>best_score) {
                    best_score = score;
                    best.steps = steps;
                    best.total_cost = cost;
                    best.found = best.partial = true;
                }
            }
        }
    }
    return best;
}

Syntropy_path::search_result Syntropy_path::retreat_from_mobs(BlockSource* region, const BlockPos& start, const path_goal& goal, search_options options) {
    search_result best;
    if (!region || options.mobs.empty()) return best;
    options.allow_break = options.allow_place = options.allow_water_drop = options.allow_water_climb = false;
    options.max_jump_gap = 0;
    // an exit can start with several sideways steps, dont require an immediate risk drop
    constexpr int max_depth = 10;
    constexpr std::size_t max_nodes = 192;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(2500);
    search_context cells(region, options.walk_on_shulkers, 512);
    cells.dimension = options.dimension;
    cells.player_y = start.y;
    const float initial = cells.risk(start, options);
    const auto margin = [&](const BlockPos& p) {
        float nearest = std::numeric_limits<float>::max();
        for (const auto& mob : options.mobs) {
            const auto centre = mob_avoidance::centre(p);
            nearest = std::min(nearest, std::hypot(centre.x-mob.feet.x, centre.y-mob.feet.y,
                centre.z-mob.feet.z)-mob.radius);
        }
        return nearest;
    };
    const float starting_margin = margin(start);
    const float starting_distance = heuristic(goal, start);
    struct escape_node {
        BlockPos feet;
        int parent, depth;
        step_kind type;
        float cost, risk, peak;
    };
    std::vector<escape_node> nodes;
    nodes.reserve(max_nodes);
    nodes.push_back({start, -1, 0, step_kind::start, 0.f, initial, initial});
    std::unordered_map<BlockPos, int, pos_hash> visited;
    visited.reserve(max_nodes);
    visited.emplace(start, 0);
    std::vector<move_candidate> moves;
    int chosen = -1;
    float best_score = .15f;
    for (std::size_t i = 0; i < nodes.size() && nodes.size() < max_nodes; ++i) {
        if (i && std::chrono::steady_clock::now() >= deadline) break;
        const auto current = nodes[i];
        if (current.depth >= max_depth) continue;
        append_neighbors(cells, current.feet, options, moves);
        for (const auto& move : moves) {
            if (nodes.size() >= max_nodes) break;
            if (move.has_place || !move.to_break.empty() || visited.contains(move.feet) ||
                std::any_of(options.failed_steps.begin(), options.failed_steps.end(), [&](const auto& failed) {
                    return failed.first == current.feet && failed.second == move.feet;
                }) ||
                std::abs(move.feet.x-start.x) > max_depth || std::abs(move.feet.z-start.z) > max_depth ||
                std::abs(move.feet.y-start.y) > 4) continue;
            const float risk = cells.risk(move.feet, options);
            // a retreat must not charge closer to a dangerous mob to find a shortcut
            if (risk > initial+.05f || (risk >= 1.f && risk > current.risk+.015f)) continue;
            const int next = int(nodes.size());
            nodes.push_back({move.feet, int(i), current.depth+1, move.type, move.cost, risk,
                std::max(current.peak, risk)});
            visited.emplace(move.feet, next);
            const float gain = margin(move.feet)-starting_margin;
            const float goal_gain = starting_distance-heuristic(goal, move.feet);
            const float score = 9.f*(initial-risk) + .7f*gain - .13f*(current.depth+1) -
                4.f*std::max(0.f, nodes.back().peak-initial) + std::clamp(.035f*goal_gain, -.35f, .35f);
            if (score > best_score) {
                best_score = score;
                chosen = next;
            }
            if (risk < .35f && gain > 1.0f) break;
        }
        if (chosen >= 0 && nodes[chosen].risk < .35f && margin(nodes[chosen].feet)-starting_margin > 1.f) break;
    }
    if (chosen < 0) return best;
    for (int i = chosen; i >= 0; i = nodes[i].parent) {
        const auto& n = nodes[i];
        path_step step;
        step.feet = n.feet;
        step.type = n.type;
        step.step_cost = n.cost;
        best.total_cost += n.cost;
        best.steps.push_back(std::move(step));
    }
    std::reverse(best.steps.begin(), best.steps.end());
    best.found = best.partial = true;
    best.expanded_nodes = int(nodes.size());
    best.block_reads = cells.reads;
    return best;
}

bool Syntropy_path::join_continuation(std::vector<path_step>& path, std::size_t first, const std::vector<path_step>& next) {
    if (next.empty() || first >= path.size()) return false;
    std::unordered_map<BlockPos, std::size_t, pos_hash> pending;
    for (auto i = first; i<path.size(); ++i) pending.try_emplace(path[i].feet, i);
    // join at the last shared node so a new continuation doesnt send us around a loop
    for (auto i = next.size(); i-- > 0; ) {
        auto it = pending.find(next[i].feet);
        if (it == pending.end()) continue;
        path.resize(it->second+1);
        path.insert(path.end(), next.begin()+i+1, next.end());
        return true;
    }
    return false;
}

bool Syntropy_path::continues_beyond(search_context& cells, const BlockPos& origin, const BlockPos& edge,
                                   const path_goal& goal, const search_options& options) {
    const auto span = [&](const BlockPos& p) { return std::max(std::abs(p.x-origin.x), std::abs(p.z-origin.z)); };
    const int boundary = span(edge);
    std::vector<BlockPos> todo{edge}, seen{edge};
    std::vector<move_candidate> exits;
    while (!todo.empty()) {
        const auto p = todo.back();
        todo.pop_back();
        if (std::max({std::abs(p.x-edge.x), std::abs(p.z-edge.z), std::abs(p.y-edge.y)}) >= 6 ||
            reached(goal, p, cells.region, options.walk_on_shulkers) || cells.unloaded_neighbor(p, p.add(1, 0, 1)) ||
            cells.unloaded_neighbor(p, p.add(-1, 0, -1))) return true;
        append_neighbors(cells, p, options, exits);
        for (const auto& e : exits) {
            if (!e.to_break.empty() || e.has_place) continue;
            if (span(e.feet)<boundary || std::find(seen.begin(), seen.end(), e.feet) != seen.end()) continue;
            todo.push_back(e.feet);
            seen.push_back(e.feet);
            if (seen.size() >= 28) return true;
        }
    }
    return false;
}

struct Syntropy_path::path_search::search_data {
    struct frontier_entry {
        int node = -1, sector = 0;
        double rank = 0.;
        std::optional<BlockPos> unloaded;
    };
    BlockPos start;
    path_goal goal;
    search_options options;
    std::vector<BlockPos> alternate_ends;
    BlockPos join_min{}, join_max{};
    int radius, height, width, root = 0, best = 0, finish = -1;
    int lowest_y, highest_y;
    bool survey, distant_frontier, open_endpoint, finished = false;
    int frontier = -1;
    bool node_limit_reached = false, compare_frontiers = false, blocked_by_mob = false, missing = false;
    std::unordered_map<BlockPos, unsigned, pos_hash> visits;
    std::unordered_multimap<BlockPos, BlockPos, pos_hash> failed;
    search_context::Cache terrain;
    BlockSource* terrain_source = nullptr;
    std::optional<BlockPos> frontier_unloaded;
    std::vector<frontier_entry> frontiers;
    std::array<int, 6> partials{-1, -1, -1, -1, -1, -1};
    std::array<double, 6> partial_ranks;
    double start_remaining = 0., frontier_bound = std::numeric_limits<double>::infinity();
    double cardinal = 0., diagonal = 0., upward = 0., downward = 0.;
    int expanded = 0, reads = 0, peak_open = 0, reopened = 0, pruned = 0;
    float elapsed_ms = 0.f;
    search_stop reason = search_stop::searching, pending_reason = search_stop::searching;
    std::vector<int> validation;
    std::size_t validation_at = 0;
    // walking nodes dont need their own action vector or a second copy of their coordinates
    std::vector<node_record> nodes;
    std::vector<edge_actions> actions;
    // only allocation storage survives a slice, every native pointer is discarded with its context
    std::array<std::byte, 64*1024> scratch;
    std::unordered_map<int, int> lookup;
    std::vector<open_entry> open;

    int index(int x, int y, int z) const { return ((y+height)*width+(z+radius))*width+x+radius; }
    BlockPos position(int node) const {
        const int i = nodes[node].cell;
        return start.add(i%width-radius, i/(width*width)-height, (i/width)%width-radius);
    }
    const std::vector<BlockPos>& cuts(int node) const {
        static const std::vector<BlockPos> empty;
        return nodes[node].action >= 0 ? actions[nodes[node].action].to_break : empty;
    }
    bool places(int node) const { return nodes[node].action >= 0 && actions[nodes[node].action].has_place; }
    path_step step(int node) const {
        const auto& record = nodes[node];
        path_step value;
        value.feet = position(node);
        value.type = record.type;
        value.step_cost = record.step_cost;
        if (record.action >= 0) {
            const auto& action = actions[record.action];
            value.to_break = action.to_break;
            value.has_place = action.has_place;
            value.to_place = action.to_place;
        } else if (record.type != step_kind::start && record.type != step_kind::gap_jump && record.type != step_kind::water_drop) {
            value.to_place = value.feet.add(0, -1, 0);
        }
        return value;
    }
    double horizontal(double x, double z) const {
        return cardinal*std::max(x, z)+(diagonal-cardinal)*std::min(x, z);
    }
    double distance_box(const BlockPos& p, double xlo, double xhi, double ylo, double yhi, double zlo, double zhi) const {
        const double x = std::max({xlo-p.x, p.x-xhi, 0.});
        const double z = std::max({zlo-p.z, p.z-zhi, 0.});
        const double vertical = upward*std::max(0., ylo-p.y)+downward*std::max(0., p.y-yhi);
        return std::max(horizontal(x, z), vertical);
    }
    double goal_estimate(const BlockPos& p) const {
        if (goal.type == goal_kind::dry_bank) return 0.;
        if (goal.type == goal_kind::directional_axis) {
            const double progress = (double(p.x)-goal.axis_x)*goal.dir_x+(double(p.z)-goal.axis_z)*goal.dir_z;
            const double axis = std::max(std::abs(goal.dir_x), std::abs(goal.dir_z));
            const double cross = std::abs(goal.dir_x)+std::abs(goal.dir_z);
            const double unit = axis>0. ? std::min(cardinal/axis, diagonal/cross) : 0.;
            return std::max(0., goal.forward_distance-progress)*unit;
        }
        const double x = std::abs(double(p.x)-goal.target.x), z = std::abs(double(p.z)-goal.target.z);
        if (goal.type == goal_kind::coordinates || goal.type == goal_kind::xz) return horizontal(x, z);
        double reach = 0., eye = 0.;
        if (goal.type == goal_kind::near) reach = std::max(0.f, goal.near_radius);
        if (goal.type == goal_kind::work || goal.type == goal_kind::interact) {
            // any reachable face lies inside this box, even on a partial floor block
            reach = std::max(1.f, goal.near_radius)+1.;
            eye = 2.;
        }
        return distance_box(p, goal.target.x-reach, goal.target.x+reach,
            goal.target.y-reach-eye, goal.target.y+reach+eye, goal.target.z-reach, goal.target.z+reach);
    }
    double estimate(const BlockPos& p) const {
        const double direct = goal_estimate(p);
        if (alternate_ends.empty()) return direct;
        // joining is optional, the original goal still accepts its own valid heights and reach
        return std::min(direct, distance_box(p, join_min.x, join_max.x, join_min.y, join_max.y, join_min.z, join_max.z));
    }
    double remaining(const BlockPos& p) const {
        if (goal.type == goal_kind::coordinates || goal.type == goal_kind::xz)
            return std::hypot(double(p.x)-goal.target.x, double(p.z)-goal.target.z);
        return estimate(p);
    }
    bool can_float_back(search_context& context, int node) const {
        // a long lake can extend beyond the window, keep a way back to the last bank
        for (int i = 0; i <= radius*2 && node != root; ++i) {
            const auto p = position(node);
            if (!context.at(p).water) return true;
            if (nodes[node].type != step_kind::swim || context.at(p).flowing || !context.surface(p)) return false;
            node = nodes[node].parent;
            if (node < 0) return false;
            const auto prev = position(node);
            if (p.y != prev.y && context.at(prev).water) return false;
            move_candidate back;
            const auto type = prev.y > p.y ? step_kind::jump_up :
                (p.x != prev.x && p.z != prev.z ? step_kind::diagonal : step_kind::walk);
            if (!evaluate_stand(context, p, prev, type, options, back) || back.has_place || !back.to_break.empty()) return false;
        }
        return node == root;
    }
    bool fresh_frontier(const BlockPos& p) const {
        return std::none_of(options.spent_frontiers.begin(), options.spent_frontiers.end(), [&](const BlockPos& old) {
            const int dx = std::abs(p.x-old.x), dz = std::abs(p.z-old.z);
            return dx < 4 && dz < 4 && dx*dx+dz*dz < 16 && std::abs(p.y-old.y) <= 2;
        });
    }
    static bool before(const open_entry& a, const open_entry& b) {
        return a.f < b.f || (a.f == b.f && (a.g > b.g || (a.g == b.g && a.index < b.index)));
    }
    void exchange(std::size_t a, std::size_t b) {
        std::swap(open[a], open[b]);
        nodes[open[a].index].queue = int(a);
        nodes[open[b].index].queue = int(b);
    }
    void sift_down(std::size_t at) {
        while (at*2+1 < open.size()) {
            auto child = at*2+1;
            if (child+1 < open.size() && before(open[child+1], open[child])) ++child;
            if (!before(open[child], open[at])) break;
            exchange(at, child);
            at = child;
        }
    }
    void queue(int node, double rank) {
        auto& record = nodes[node];
        // float sums along equally short diagonals drift a little on long runs
        if (distant_frontier && survey) rank = std::round(rank*1024.)/1024.;
        std::size_t at;
        if (record.queue < 0) {
            at = open.size();
            record.queue = int(at);
            open.push_back({rank, record.g, node});
            peak_open = std::max(peak_open, int(open.size()));
        } else {
            at = std::size_t(record.queue);
            const auto old = open[at];
            open[at] = {rank, record.g, node};
            if (before(old, open[at])) {
                sift_down(at);
                return;
            }
        }
        // a better g moves one existing entry instead of leaving stale copies in the heap
        while (at > 0) {
            const auto parent = (at-1)/2;
            if (!before(open[at], open[parent])) break;
            exchange(at, parent);
            at = parent;
        }
    }
    open_entry pop() {
        const auto first = open.front();
        nodes[first.index].queue = -1;
        if (open.size() == 1) { open.pop_back(); return first; }
        open.front() = open.back();
        open.pop_back();
        nodes[open.front().index].queue = 0;
        sift_down(0);
        return first;
    }
    void consider_partial(int node) {
        const auto p = position(node);
        const int span = std::max({std::abs(p.x-start.x), std::abs(p.y-start.y), std::abs(p.z-start.z)});
        const double left = remaining(p);
        const int useful_span = goal.type == goal_kind::coordinates || goal.type == goal_kind::xz ? std::min(8, radius/2) : 1;
        if (node == root || span < useful_span || left >= start_remaining-.001 ||
            (open_endpoint && !cuts(node).empty()) || visits.contains(p) || !fresh_frontier(p)) return;
        static constexpr double weights[] = {1., 1.4, 2., 3., 5., 8.};
        const double lower = estimate(p);
        // keep several cost and progress tradeoffs, a cheap nearby node isnt always a useful endpoint
        for (std::size_t i = 0; i < partials.size(); ++i) {
            const double rank = nodes[node].g+weights[i]*lower;
            if (rank > partial_ranks[i]+.0001 || (std::abs(rank-partial_ranks[i]) <= .0001 && partials[i] >= 0 &&
                left >= remaining(position(partials[i])))) continue;
            partials[i] = node;
            partial_ranks[i] = rank;
        }
        best = root;
        const double useful = std::min(8., std::max(2., start_remaining*.08));
        for (int candidate : partials) {
            if (candidate < 0 || start_remaining-remaining(position(candidate)) < useful) continue;
            best = candidate;
            break;
        }
        if (best == root) best = partials.back();
    }
    void consider_frontier(int node, const std::optional<BlockPos>& stream, double water_penalty) {
        const auto p = position(node);
        const int dx = p.x-start.x, dz = p.z-start.z;
        const int sector = (dx >= 0 ? 0 : 4)+(dz >= 0 ? 0 : 2)+(std::abs(dz)>std::abs(dx) ? 1 : 0);
        const double gain = start_remaining-remaining(p);
        // a nearby chunk behind us can be cheaper than making any real progress
        const double span = std::max(std::abs(dx), std::abs(dz));
        const double sideways = std::max(0., std::min(span*.5, start_remaining)-std::max(0., gain));
        const double rank = nodes[node].g+estimate(p)+water_penalty+std::clamp(4.-gain, 0., 8.)+2.5*sideways;
        auto current = std::find_if(frontiers.begin(), frontiers.end(), [&](const frontier_entry& f) {return f.node == node;});
        if (current == frontiers.end()) {
            int count = 0;
            auto worst = frontiers.end();
            for (auto i = frontiers.begin(); i != frontiers.end(); ++i) if (i->sector == sector) {
                ++count;
                if (worst == frontiers.end() || i->rank > worst->rank) worst = i;
            }
            if (count >= 3) {
                if (rank >= worst->rank) return;
                current = worst;
            } else {
                frontiers.push_back({});
                current = frontiers.end()-1;
            }
        }
        *current = {node, sector, rank, stream};
        const auto selected = std::min_element(frontiers.begin(), frontiers.end(), [&](const frontier_entry& a, const frontier_entry& b) {
            return a.rank < b.rank || (a.rank == b.rank && remaining(position(a.node)) < remaining(position(b.node)));
        });
        frontier = selected->node;
        frontier_unloaded = selected->unloaded;
        frontier_bound = selected->rank;
    }
    int endpoint() const { return finish >= 0 ? finish : (frontier >= 0 ? frontier : best); }
    void stop(search_stop why) {
        pending_reason = why;
        validation.clear();
        int node = endpoint();
        while (node >= 0 && std::size_t(node) < nodes.size() && validation.size() < nodes.size()) {
            validation.push_back(node);
            if (node == root) break;
            node = nodes[node].parent;
        }
        if (validation.empty() || validation.back() != root) { invalidate(); return; }
        std::reverse(validation.begin(), validation.end());
        validation_at = 1;
        if (validation.size() <= 1) { finished = true; reason = why; }
    }
    void invalidate() {
        finished = true;
        reason = search_stop::terrain_changed;
        finish = frontier = -1;
        best = root;
        validation.clear();
    }
    search_data(BlockPos origin, const path_goal& target, const search_options& settings, bool early_frontier)
        : start(origin), goal(target), options(settings), radius(std::clamp(settings.search_radius, 4, max_radius)),
          height(std::clamp(settings.vertical_range, 1, max_vertical_range)), width(radius*2+1),
          lowest_y(settings.dimension == 1 || settings.dimension == 2 ? 0 : -64),
          highest_y(settings.dimension == 1 ? 128 : (settings.dimension == 2 ? 256 : 320)),
          survey(early_frontier && target.type == goal_kind::coordinates),
          distant_frontier(early_frontier && (std::abs(double(target.target.x)-start.x)>radius ||
                                            std::abs(double(target.target.z)-start.z)>radius)),
          open_endpoint(early_frontier && settings.allow_break) {
        options.node_limit = std::clamp(options.node_limit, 128, max_search_nodes);
        options.max_nodes = std::clamp(options.max_nodes, 128, options.node_limit);
        if (std::isnan(options.cost_limit)) options.cost_limit = std::numeric_limits<float>::infinity();
        const auto positive = [](float v) {return std::isfinite(v) && v > 0.f ? double(v) : 0.;};
        cardinal = positive(options.walk_cost);
        upward = options.allow_step_up ? positive(options.jump_cost) : 0.;
        downward = options.allow_step_down ? positive(options.step_down_cost)/(options.allow_swim ? 2. : 1.) : 0.;
        if (options.allow_step_up) cardinal = std::min(cardinal, upward);
        if (options.allow_step_down) cardinal = std::min(cardinal, positive(options.step_down_cost));
        if (options.max_jump_gap > 0)
            cardinal = std::min(cardinal, positive(options.walk_cost)+positive(options.jump_cost)/(std::min(options.max_jump_gap, 2)+1));
        if (options.allow_water_drop && options.allow_swim && options.allow_step_down) {
            cardinal = std::min(cardinal, (14.+8.*.45)/2.);
            downward = std::min(downward, .45+14./max_water_drop);
        }
        // these bounds include cheap descents and custom movement costs, not just a flat octile grid
        diagonal = options.allow_diagonal ? std::min(positive(options.diagonal_cost), 2.*cardinal) : 2.*cardinal;
        cardinal = std::min(cardinal, diagonal);
        diagonal = std::min(diagonal, 2.*cardinal);
        start_remaining = remaining(start);
        partial_ranks.fill(std::numeric_limits<double>::infinity());
        for (const auto& pos : options.recent_footsteps) ++visits[pos];
        for (const auto& [from, to] : options.failed_steps) failed.emplace(from, to);
        const auto reserve = std::min(options.max_nodes, 4096);
        nodes.reserve(reserve);
        lookup.reserve(reserve);
        open.reserve(reserve);
        nodes.emplace_back();
        auto& first = nodes.back();
        first.cell = index(0, 0, 0);
        first.g = 0.f;
        lookup.emplace(first.cell, root);
        queue(root, estimate(start));
    }
};

const char* Syntropy_path::stop_name(search_stop reason) {
    switch (reason) {
    case search_stop::searching: return "searching";
    case search_stop::goal: return "goal";
    case search_stop::frontier: return "frontier";
    case search_stop::exhausted: return "exhausted";
    case search_stop::expansion_limit: return "expansion limit";
    case search_stop::node_limit: return "node limit";
    case search_stop::cost_limit: return "cost limit";
    case search_stop::terrain_changed: return "terrain changed";
    }
    return "unknown";
}
Syntropy_path::path_search::path_search(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier,
                             std::vector<BlockPos> alternate_ends)
    : data(std::make_unique<search_data>(start, goal, options, stop_at_frontier)) {
    data->join_min = data->join_max = goal.target;
    for (const auto& p : alternate_ends) {
        auto& lo = data->join_min;
        auto& hi = data->join_max;
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    data->alternate_ends = std::move(alternate_ends);
    data->open.front().f = data->estimate(start);
}
Syntropy_path::path_search::~path_search() = default;
Syntropy_path::path_search::path_search(path_search&&) noexcept = default;
int Syntropy_path::path_search::expanded_nodes() const { return data->expanded; }
const BlockPos& Syntropy_path::path_search::origin() const { return data->start; }
Syntropy_path::search_statistics Syntropy_path::path_search::statistics() const {
    const auto& d = *data;
    search_statistics stats;
    stats.expanded_nodes = d.expanded;
    stats.discovered_nodes = int(d.nodes.size());
    stats.open_nodes = int(d.open.size());
    stats.peak_open_nodes = d.peak_open;
    stats.reopened_nodes = d.reopened;
    stats.frontier_candidates = int(d.frontiers.size());
    stats.pruned_nodes = d.pruned;
    stats.block_reads = d.reads;
    stats.search_ms = d.elapsed_ms;
    stats.reason = d.reason;
    return stats;
}
void Syntropy_path::path_search::restart_at(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier) {
    auto next = std::make_unique<search_data>(start, goal, options, stop_at_frontier);
    if (data->options.dimension == options.dimension && data->options.walk_on_shulkers == options.walk_on_shulkers) {
        next->terrain = std::move(data->terrain);
        next->terrain_source = data->terrain_source;
    }
    data = std::move(next);
}

void Syntropy_path::path_search::revalidate() {
    auto& d = *data;
    if (!d.finished || d.reason == search_stop::terrain_changed || d.validation.size() <= 1) return;
    // a finished candidate can wait while its prefix is walked, check it again before using it
    d.finished = false;
    d.reason = search_stop::searching;
    d.validation_at = 1;
}
bool Syntropy_path::path_search::extend_budget() {
    auto& d = *data;
    if (!d.finished || d.reason != search_stop::expansion_limit || d.finish >= 0 || d.open.empty() ||
        d.options.max_nodes >= d.options.node_limit) return false;
    d.options.max_nodes = std::min(2*d.options.max_nodes, d.options.node_limit);
    d.finished = false;
    d.reason = d.pending_reason = search_stop::searching;
    d.validation.clear();
    return true;
}
bool Syntropy_path::path_search::matches(const BlockPos& start, const path_goal& goal) const {
    const auto& g = data->goal;
    return data->start == start && g.type == goal.type && g.target == goal.target && g.near_radius == goal.near_radius &&
        g.dir_x == goal.dir_x && g.dir_z == goal.dir_z && g.axis_x == goal.axis_x && g.axis_z == goal.axis_z &&
        g.forward_distance == goal.forward_distance && g.axis_penalty == goal.axis_penalty;
}

bool Syntropy_path::path_search::advance(BlockSource* region, int slice_nodes, float slice_ms) {
    auto& d = *data;
    if (d.finished) return true;
    if (!region || (d.terrain_source && d.terrain_source != region && d.expanded > 0)) { d.invalidate(); return true; }
    const auto began = std::chrono::steady_clock::now();
    const int allowance = std::max(1, slice_nodes);
    int work = 0;
    const auto timed_out = [&] {
        return work > 0 && slice_ms > 0.f &&
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count() >= slice_ms;
    };
    {
        std::pmr::monotonic_buffer_resource memory(d.scratch.data(), d.scratch.size());
        search_context context(region, d.options.walk_on_shulkers, 2048, &memory);
        if (d.terrain_source != region) {
            d.terrain = {};
            d.terrain_source = region;
        }
        context.cache = &d.terrain;
        context.dimension = d.options.dimension;
        context.player_y = d.start.y;
        std::vector<move_candidate> neighbors;
        while (d.pending_reason == search_stop::searching && !d.open.empty() &&
               d.expanded < d.options.max_nodes && work < allowance && !timed_out()) {
            const auto entry = d.open.front();
            if (entry.f > double(d.options.cost_limit)+.0001) { d.stop(search_stop::cost_limit); break; }
            if (d.compare_frontiers && d.frontier >= 0) {
                // a clean exit at the lower bound needs no extra ring of more expensive nodes
                const double gain = d.start_remaining-d.remaining(d.position(d.frontier));
                const double margin = gain >= 8. ? -.001 : 8.*std::max(.25, d.cardinal);
                if (entry.f >= d.frontier_bound+margin) {
                    d.stop(search_stop::frontier);
                    break;
                }
            }
            d.pop();
            auto& record = d.nodes[entry.index];
            record.closed = true;
            ++d.expanded;
            ++work;
            const auto current = d.position(entry.index);
            if (reached(d.goal, current, region, d.options.walk_on_shulkers) ||
                std::find(d.alternate_ends.begin(), d.alternate_ends.end(), current) != d.alternate_ends.end()) {
                d.finish = entry.index;
                d.stop(search_stop::goal);
                break;
            }
            append_neighbors(context, current, d.options, neighbors);
            const auto& here = context.at(current);
            if (!here.water || !d.survey) d.consider_partial(entry.index);
            if (d.survey && entry.index != d.root && (!d.open_endpoint || d.cuts(entry.index).empty()) &&
                !d.visits.contains(current) && d.fresh_frontier(current)) {
                const int span = std::max(std::abs(current.x-d.start.x), std::abs(current.z-d.start.z));
                const auto stream = context.unloaded_neighbor(current, d.goal.target);
                const bool leads_out = span >= d.radius-1 && std::any_of(neighbors.begin(), neighbors.end(), [&](const move_candidate& n) {
                    return n.to_break.empty() && !n.has_place && std::max(std::abs(n.feet.x-d.start.x), std::abs(n.feet.z-d.start.z)) > span;
                });
                if (stream || leads_out) {
                    const bool safe = !here.water || (context.surface(current) && context.safe_water(current) &&
                        (has_bank(context, current, d.options, false) || d.can_float_back(context, entry.index)));
                    if (safe && (stream || continues_beyond(context, d.start, current, d.goal, d.options))) {
                        d.consider_frontier(entry.index, stream, here.flowing ? 7. : (here.water ? 3. : 0.));
                        if (d.distant_frontier || (stream && !context.observed(d.goal.target))) d.compare_frontiers = true;
                    }
                }
            }
            const auto [first_failure, end_failure] = d.failed.equal_range(current);
            for (const auto& move : neighbors) {
                if (std::any_of(first_failure, end_failure, [&](const auto& edge) {return edge.second == move.feet;})) continue;
                const int x = move.feet.x-d.start.x, y = move.feet.y-d.start.y, z = move.feet.z-d.start.z;
                if (std::abs(x)>d.radius || std::abs(z)>d.radius || std::abs(y)>d.height ||
                    move.feet.y<d.lowest_y || move.feet.y>d.highest_y || !std::isfinite(move.cost) ||
                    move.cost <= 0.f || move.cost >= d.options.hazard_cost) continue;
                const int cell = d.index(x, y, z);
                const float lateral = d.goal.type == goal_kind::directional_axis
                    ? std::abs(float(-(move.feet.x-d.goal.axis_x)*d.goal.dir_z+(move.feet.z-d.goal.axis_z)*d.goal.dir_x))*
                        std::max(0.f, d.options.lateral_step_penalty) : 0.f;
                float cost = move.cost+lateral;
                if (const auto old = d.visits.find(move.feet); old != d.visits.end())
                    cost += old->second == 1 ? .45f : std::min(32.f, 8.f*float(old->second-1));
                if (!d.options.mobs.empty()) {
                    const float here = context.risk(current, d.options), there = context.risk(move.feet, d.options);
                    const bool long_step = move.type == step_kind::gap_jump || move.type == step_kind::water_drop;
                    if (mob_avoidance::unsafe_step(here, there) || (!move.to_break.empty() && std::max(here, there) >= .6f) ||
                        (long_step && context.risk(current.add((move.feet.x-current.x)/2, 0, (move.feet.z-current.z)/2), d.options) >= 1.f)) {
                        d.blocked_by_mob = true;
                        continue;
                    }
                    cost += 5.f*there*there;
                }
                const float tentative = entry.g+cost;
                auto candidate = d.lookup.find(cell);
                if (candidate != d.lookup.end() && tentative+.0001f >= d.nodes[candidate->second].g) continue;
                const double rank = tentative+d.estimate(move.feet);
                if (rank > double(d.options.cost_limit)+.0001) { ++d.pruned; continue; }
                int next;
                if (candidate == d.lookup.end()) {
                    if (d.nodes.size() >= std::size_t(d.options.node_limit)) {
                        d.node_limit_reached = true;
                        continue;
                    }
                    next = int(d.nodes.size());
                    d.lookup.emplace(cell, next);
                    d.nodes.emplace_back();
                    d.nodes.back().cell = cell;
                } else next = candidate->second;
                auto& n = d.nodes[next];
                if (n.closed) ++d.reopened;
                n.g = tentative;
                n.parent = entry.index;
                n.closed = false;
                n.type = move.type;
                n.step_cost = cost;
                if (n.action >= 0 || move.has_place || !move.to_break.empty()) {
                    if (n.action < 0) { n.action = int(d.actions.size()); d.actions.emplace_back(); }
                    auto& action = d.actions[n.action];
                    action.to_break = move.to_break;
                    action.has_place = move.has_place;
                    action.to_place = move.to_place;
                }
                d.queue(next, rank);
            }
        }
        if (d.pending_reason == search_stop::searching) {
            if (d.open.empty()) d.stop(d.node_limit_reached ? search_stop::node_limit :
                (std::isfinite(d.options.cost_limit) && d.pruned > 0 ? search_stop::cost_limit : search_stop::exhausted));
            else if (d.expanded >= d.options.max_nodes)
                d.stop(d.options.max_nodes >= d.options.node_limit ? search_stop::node_limit : search_stop::expansion_limit);
        }
        // queue reuse doesnt prove old edges are still there, check the chosen chain on fresh terrain
        if (d.pending_reason != search_stop::searching && !d.finished) {
            context.cells.clear();
            context.hard_neighbors.clear();
            context.dry_cuts.clear();
            context.chunks.clear();
            while (d.validation_at < d.validation.size() && work < allowance && !timed_out()) {
                const int from = d.validation[d.validation_at-1], to = d.validation[d.validation_at];
                const auto step = d.step(to);
                ++work;
                // recheck the chosen edge using the same movement rules
                if (!validate_edge(context, d.position(from), step, d.options)) { d.invalidate(); break; }
                ++d.validation_at;
            }
            if (!d.finished && d.validation_at == d.validation.size()) {
                d.finished = true;
                d.reason = d.pending_reason;
            }
        }
        d.missing |= context.missing;
        d.blocked_by_mob |= context.blocked_by_mob;
        d.reads += context.reads;
    }
    d.elapsed_ms += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count();
    return d.finished;
}

Syntropy_path::search_result Syntropy_path::path_search::result() const {
    const auto& d = *data;
    search_result route;
    route.stats = statistics();
    route.expanded_nodes = d.expanded;
    route.block_reads = d.reads;
    route.search_ms = d.elapsed_ms;
    route.blocked_by_mob = d.blocked_by_mob;
    route.missing_terrain = d.missing;
    route.budget_exceeded = d.node_limit_reached || !d.finished || d.reason == search_stop::expansion_limit || d.reason == search_stop::node_limit;
    if (d.reason == search_stop::terrain_changed || (d.pending_reason != search_stop::searching && !d.finished)) return route;
    const int end = d.endpoint();
    route.frontier = d.finish < 0 && d.frontier >= 0;
    if (route.frontier) route.unloaded_edge = d.frontier_unloaded;
    if (end < 0 || (end == d.root && d.finish < 0)) return route;
    int i = end;
    while (i != d.root && i >= 0 && std::size_t(i)<d.nodes.size() && route.steps.size()<d.nodes.size()) {
        route.steps.push_back(d.step(i));
        i = d.nodes[i].parent;
    }
    if (i != d.root) { route.steps.clear(); return route; }
    route.steps.push_back(d.step(d.root));
    std::reverse(route.steps.begin(), route.steps.end());
    route.found = true;
    route.reached_goal = d.finish >= 0;
    route.partial = !route.reached_goal;
    route.total_cost = 0.f;
    for (const auto& step : route.steps) route.total_cost += step.step_cost;
    return route;
}

Syntropy_path::search_result Syntropy_path::path_search::executable_prefix(const BlockPos& from) const {
    const auto& d = *data;
    if (!d.survey || (d.best == d.root && d.frontier < 0 && d.finish < 0) || d.reason == search_stop::terrain_changed ||
        (d.pending_reason != search_stop::searching && !d.finished)) return {};
    std::vector<int> chain;
    int node = d.endpoint();
    while (node >= 0 && std::size_t(node) < d.nodes.size() && chain.size() < d.nodes.size()) {
        chain.push_back(node);
        if (node == d.root) break;
        node = d.nodes[node].parent;
    }
    if (chain.empty() || chain.back() != d.root) return {};
    std::reverse(chain.begin(), chain.end());
    const auto anchor = std::find_if(chain.begin(), chain.end(), [&](int i) {return d.position(i) == from;});
    if (anchor == chain.end()) return {};
    const auto first = std::size_t(anchor-chain.begin());
    auto end = first+1;
    while (end < chain.size() && end-first <= 16) {
        const int i = chain[end];
        const auto type = d.nodes[i].type;
        const auto feet = d.position(i);
        // an unfinished comparison never commits the player to digging or building
        if (d.places(i) || !d.cuts(i).empty() || d.visits.contains(feet) || !d.fresh_frontier(feet) ||
            (type != step_kind::walk && type != step_kind::diagonal && type != step_kind::step_down &&
             type != step_kind::jump_up)) break;
        ++end;
    }
    const auto& goal = d.goal.target;
    const auto horizontal = [&](const BlockPos& p) {return std::hypot(double(goal.x)-p.x, double(goal.z)-p.z);};
    const auto horizontal_gain = [&](const BlockPos& p) {return horizontal(from)-horizontal(p) >= 4.;};
    const auto tail = d.position(chain.back());
    const bool reaches_xz = end == chain.size() && horizontal(from) > 0. && horizontal(tail) == 0.;
    if (!reaches_xz) {
        if (end-first < 8) return {};
        const auto ahead = d.position(chain[end-1]);
        const bool frontier = d.finish < 0 && d.frontier >= 0;
        if (!frontier && !horizontal_gain(ahead) && !horizontal_gain(tail) &&
            d.remaining(from)-d.remaining(ahead) < 3. && d.remaining(from)-d.remaining(tail) < 6.) return {};
        end -= 4;
    }
    search_result route;
    route.stats = statistics();
    route.expanded_nodes = d.expanded;
    route.block_reads = d.reads;
    route.search_ms = d.elapsed_ms;
    route.blocked_by_mob = d.blocked_by_mob;
    route.missing_terrain = d.missing;
    route.budget_exceeded = d.node_limit_reached || !d.finished || d.reason == search_stop::expansion_limit || d.reason == search_stop::node_limit;
    route.found = route.partial = route.provisional = true;
    // only copy the short section the player can use, the rest stays in the search graph
    route.steps.reserve(end-first);
    for (auto i = first; i < end; ++i) route.steps.push_back(d.step(chain[i]));
    route.steps.front() = path_step{};
    route.steps.front().feet = from;
    for (const auto& step : route.steps) route.total_cost += step.step_cost;
    return route;
}

Syntropy_path::search_result Syntropy_path::calculate(LocalPlayer* player, BlockSource* region,
                                            const path_goal& goal, const search_options& options) const {
    if (!player || !region) return {};
    const auto start = player_node(player, region, options.allow_swim);
    if (reached(goal, start, region, options.walk_on_shulkers)) {
        search_result result;
        path_step first;
        first.feet = start;
        result.steps.push_back(first);
        result.found = result.reached_goal = true;
        return result;
    }
    path_search search(start, goal, options);
    search.advance(region, std::clamp(options.max_nodes, 128, max_search_nodes), std::clamp(options.max_search_ms, 0.f, 50.f));
    return search.result();
}
