#include "pathfinder.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>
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
        bool operator<(const open_entry& other) const {
            if (f == other.f) return g == other.g ? index>other.index : g<other.g;
            return f > other.f;
        }
    };
    struct node_record {
        float g = inf;
        int parent = -1;
        bool closed = false;
        bool excavated = false;
        pathfinder::path_step edge{};
    };
    bool contains_word(const std::string& name, const char* word) {
        return name.find(word) != std::string::npos;
    }
    bool swimmable_water(const std::string& name) {
        return name == "water" || name == "flowing_water" || name == "kelp" ||
               name == "kelp_plant" || name == "seagrass" || name == "tall_seagrass";
    }
    bool has_partial_shape(const std::string& n) {
        return n.find("slab") != std::string::npos || n == "carpet" || n.ends_with("_carpet") ||
            n == "lantern" || n.ends_with("_lantern") || n == "snow_layer" || n == "farmland" ||
            n == "dirt_path" || n == "grass_path" || n == "soul_sand" || n == "honey_block";
    }
    template<typename Lookup>
    bool safe_mining_neighbors(const BlockPos& pos, Lookup lookup, const std::optional<BlockPos>& water_side) {
        static constexpr int offsets[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto& d : offsets) {
            const auto neighbor = pos.add(d[0], d[1], d[2]);
            Block* block = lookup(neighbor);
            const auto n = pathfinder::normalized_block_name(block);
            if (n.empty() || n == "unknown" || n.starts_with("info_update")) return false;
            if (pathfinder::is_fluid(block)) {
                if (!water_side || d[1] > 0 || !pathfinder::is_water(block)) return false;
                const int side = std::abs(neighbor.x-water_side->x)+std::abs(neighbor.z-water_side->z);
                // the opening at foot level can fill before the second hit finishes
                const bool connected_below = d[1] < 0 && side == 1 && neighbor.y == water_side->y &&
                    pathfinder::is_water(lookup(*water_side));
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

bool pathfinder::chunk_has_terrain(BlockSource* region, const BlockPos& probe, int player_y, int dimension, int* reads) {
    if (!region) return false;
    const int bottom = dimension == 0 ? -64 : 0;
    const int top = dimension == 1 ? 127 : (dimension == 2 ? 255 : 319);
    const int x = chunk_of(probe.x) * 16 + 8;
    const int z = chunk_of(probe.z) * 16 + 8;
    // Bedrock can return air before a chunk arrives.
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

bool pathfinder::water_crossing::nearby(const BlockPos& p) const {
    return std::abs(p.x-to.x) <= 8 && std::abs(p.z-to.z) <= 8 && std::abs(p.y-to.y) <= 3;
}

bool pathfinder::water_crossing::blocks(const BlockPos& from, const BlockPos& dest, bool entering) const {
    if (std::abs(dest.y-to.y) > 2) return false;
    const int x = dest.x-to.x, z = dest.z-to.z;
    if (std::abs(x) > 4 || std::abs(z) > 4) return false;
    if (entering && avoid_entry && std::max(std::abs(x), std::abs(z)) <= 2) return true;
    // The opposite bank can still be a valid approach.
    const int forward = (dest.x - from.x) * dx + (dest.z - from.z) * dz;
    if (forward <= 0) return false;
    const int along = x * dx + z * dz;
    const int across = x * dz - z * dx;
    const int squared_length = dx * dx + dz * dz;
    return along * along <= squared_length && across * across <= 4 * squared_length;
}

struct pathfinder::search_context {
    struct Cell {
        Block* block = nullptr;
        bool known = false, passable = false, water = false, hazard = true;
        bool solid = false, support = false, hard = false, protected_block = false;
        bool open_air = false, pool_water = false, air_like = false, flowing = false;
        bool shaped = false;
        block_shape shape{0.f, 1.f, false};
    };
    // Only material properties carry over to the next search slice.
    struct Cache {
        std::unordered_map<std::string, Cell> materials[2];
        std::unordered_map<BlockPos, BlockPos, pos_hash> witnesses;
    };
    Cache* cache = nullptr;
    BlockSource* region;
    int reads = 0;
    std::unordered_map<BlockPos, Cell, pos_hash> cells;
    std::unordered_map<Block*, Cell> types;
    std::unordered_map<BlockPos, bool, pos_hash> hard_neighbors;
    std::unordered_map<Block*, float> mining_costs;
    std::unordered_map<BlockPos, bool, pos_hash> dry_cuts;
    std::unordered_map<BlockPos, bool, pos_hash> chunks;
    std::unordered_map<BlockPos, float, pos_hash> danger;
    Cell unknown;
    int dimension = -1, player_y = 0;
    bool walk_on_shulkers;
    search_context(BlockSource* source, bool allow_shulkers, std::size_t reserve = 2048)
        : region(source), walk_on_shulkers(allow_shulkers) {
        cells.reserve(reserve);
    }
    static BlockPos chunk_key(const BlockPos& p) { return {chunk_of(p.x), 0, chunk_of(p.z)}; }
    float risk(const BlockPos& p, const search_options& options) {
        auto [it, inserted] = danger.try_emplace(p, 0.f);
        if (inserted) it->second = mob_avoidance::risk(region, options.mobs, mob_avoidance::centre(p));
        return it->second;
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
        if (dimension < 0) return {};
        const auto key = chunk_key(p);
        const auto x = p.add(target.x>p.x ? 1 : -1, 0, 0);
        if (target.x != p.x && chunk_key(x) != key && !observed(x)) return x;
        const auto z = p.add(0, 0, target.z>p.z ? 1 : -1);
        if (target.z != p.z && chunk_key(z) != key && !observed(z)) return z;
        return {};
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
                cell.passable = is_body_passable(block);
                cell.water = is_water(block);
                cell.hazard = is_dangerous(block);
                cell.solid = solid;
                cell.support = is_safe_support(block, walk_on_shulkers);
                cell.hard = is_unbreakable(block);
                cell.protected_block = is_protected(block);
                cell.shaped = has_partial_shape(name);
                cell.open_air = name == "air" || name == "cave_air";
                cell.pool_water = name == "water";
                cell.air_like = is_air_like(block);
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
        if (!cell.known) return unknown;
        if (dimension >= 0) {
            if (!cell.air_like) {
                const auto key = chunk_key(pos);
                chunks[key] = true;
                if (cache) cache->witnesses.try_emplace(key, pos);
            } else if (!observed(pos)) return unknown;
        }
        // Blocks with the same name can have different floor heights.
        cell.shape = cell.shaped ? shape_at(region, pos, block, walk_on_shulkers)
                                 : block_shape{0.f, cell.passable ? 0.f : 1.f, cell.support};
        cell.support = cell.shape.supports;
        return cells.emplace(pos, cell).first->second;
    }
    bool surface(const BlockPos& node) {
        if (!at(node).water || !at(node.add(0, 1, 0)).passable) return false;
        const auto& ceiling = at(node.add(0, 2, 0));
        return ceiling.passable || (ceiling.known && !ceiling.hazard && ceiling.shape.bottom >= swim_feet_offset + 1.8f - 2.f);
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

pathfinder::path_goal pathfinder::make_block_goal(const BlockPos& pos) {
    path_goal goal;
    goal.target = pos;
    return goal;
}
pathfinder::path_goal pathfinder::make_near_goal(const BlockPos& pos, float radius) {
    path_goal goal = make_block_goal(pos);
    goal.type = goal_kind::near;
    goal.near_radius = std::max(0.f, radius);
    return goal;
}
pathfinder::path_goal pathfinder::make_interact_goal(const BlockPos& pos, float reach) {
    path_goal goal = make_near_goal(pos, std::clamp(reach, 1.3f, 4.25f));
    goal.type = goal_kind::interact;
    return goal;
}
pathfinder::path_goal pathfinder::make_xz_goal(int x, int z) {
    path_goal goal = make_block_goal(BlockPos(x, 0, z));
    goal.type = goal_kind::xz;
    return goal;
}
pathfinder::path_goal pathfinder::make_directional_goal(const BlockPos& start, int x, int z,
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
std::string pathfinder::normalized_block_name(Block* block) {
    if (!block || !block->blockLegacy) return {};
    std::string name = block->blockLegacy->mName;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}
bool pathfinder::is_air_like(Block* block) {
    const auto n = normalized_block_name(block);
    return n == "air" || n == "cave_air" || n == "void_air" || n == "structure_void";
}
bool pathfinder::is_water(Block* block) {
    return swimmable_water(normalized_block_name(block));
}
bool pathfinder::is_fluid(Block* block) {
    const auto n = normalized_block_name(block);
    return swimmable_water(n) || n == "bubble_column" || n == "lava" || n == "flowing_lava";
}
bool pathfinder::is_dangerous(Block* block) {
    const auto n = normalized_block_name(block);
    return n.empty() || n == "unknown" || n == "info_update" || is_fluid(block) || n == "fire" || n == "soul_fire" || n == "magma" ||
        n == "magma_block" || n == "cactus" || n == "sweet_berry_bush" || n == "powder_snow" ||
        n == "campfire" || n == "soul_campfire" || n == "wither_rose" || n == "pointed_dripstone";
}
bool pathfinder::is_unbreakable(Block* block) {
    const auto n = normalized_block_name(block);
    return n == "bedrock" || n == "invisible_bedrock" || n == "barrier" || n == "border_block" ||
        n == "end_portal_frame" || n == "end_portal" || n == "end_gateway" || n == "portal" || n == "nether_portal";
}
bool pathfinder::is_container(Block* block) {
    const auto n = normalized_block_name(block);
    return n == "chest" || n == "trapped_chest" || n == "ender_chest" || n == "barrel" ||
        contains_word(n, "shulker_box");
}
bool pathfinder::is_protected(Block* block) {
    const auto n = normalized_block_name(block);
    return is_container(block) || is_unbreakable(block) || n == "hopper" || n == "dispenser" ||
        n == "dropper" || contains_word(n, "furnace") || contains_word(n, "smoker") ||
        n == "brewing_stand" || contains_word(n, "spawner") || contains_word(n, "command_block") ||
        contains_word(n, "anvil");
}
bool pathfinder::can_safely_break(BlockSource* region, const BlockPos& pos, bool allow_container_break,
                                  std::optional<BlockPos> water_side) {
    if (!region) return false;
    Block* block = region->getBlock(pos);
    if (!block || !block->blockLegacy || is_dangerous(block)) return false;
    if (is_protected(block) && !(allow_container_break && is_container(block))) return false;
    return safe_mining_neighbors(pos, [&](const BlockPos& p) {return region->getBlock(p);}, water_side);
}
bool pathfinder::isSolid(Block* block) {
    return block && block->blockLegacy && block->blockLegacy->isSolid();
}
bool pathfinder::is_body_passable(Block* block, bool allow_water) {
    if (allow_water && is_water(block)) return true;
    if (!block || !block->blockLegacy || is_dangerous(block)) return false;
    if (is_air_like(block)) return true;

    const auto n = normalized_block_name(block);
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
bool pathfinder::is_shulker(Block* block) {
    const auto name = normalized_block_name(block);
    return name == "shulker_box" || name.ends_with("_shulker_box");
}
bool pathfinder::is_safe_support(Block* block, bool walk_on_shulkers) {
    if (walk_on_shulkers && is_shulker(block)) return true;
    if (is_dangerous(block) || is_body_passable(block)) return false;
    const auto n = normalized_block_name(block);
    if (has_partial_shape(n) || n.ends_with("_stairs")) return true;
    if (!isSolid(block)) return false;
    return !is_container(block) &&
        !contains_word(n, "fence") && !contains_word(n, "wall") && !contains_word(n, "pane") &&
        !contains_word(n, "door") && n != "bed" && n != "slime" && n != "slime_block";
}
bool pathfinder::is_replaceable(BlockSource* region, const BlockPos& pos, Block* block) {
    return region && block && block->blockLegacy && block->blockLegacy->canBeBuiltOver(region, pos);
}
pathfinder::block_shape pathfinder::shape_at(BlockSource* region, BlockPos pos, Block* block, bool shulkers) {
    if (is_body_passable(block)) return {0.f, 0.f, false};
    const auto name = normalized_block_name(block);
    if (!region || !block || !block->blockLegacy || is_dangerous(block)) return {0.f, 1.f, false};
    if (!has_partial_shape(name)) return {0.f, 1.f, is_safe_support(block, shulkers)};
    if (name == "carpet" || (name.ends_with("_carpet") && name != "pale_moss_carpet"))
        return {0.f, 1.f / 16.f, true};
    AABB bounds{};
    if (!block->blockLegacy->getOutline(block, region, &pos, &bounds)) return {0.f, 1.f, false};
    float low = bounds.lower.y - pos.y, high = bounds.upper.y - pos.y;
    auto valid = [](float a, float b) {
        return std::isfinite(a) && std::isfinite(b) && a >= -.001f && b <= 1.001f && b > a;
    };
    // outlines can use world or block coordinates
    if (!valid(low, high)) {
        low = bounds.lower.y;
        high = bounds.upper.y;
        if (!valid(low, high)) return {0.f, 1.f, false};
    }
    const bool lantern = name == "lantern" || name.ends_with("_lantern");
    return {std::max(0.f, low), std::min(1.f, high), !lantern || low < .001f};
}

int pathfinder::jumpable_gap(float travel_speed, bool sprint) {
    const float horizontal = .24f * std::clamp(travel_speed, .25f, 1.25f) * (sprint ? 1.30f : 1.f);
    if (sprint && horizontal >= .225f) return 2;
    return horizontal >= .16f ? 1 : 0;
}

bool pathfinder::gap_clear(BlockSource* region, const BlockPos& from, const BlockPos& to, bool shulkers) {
    if (!region) return false;
    search_context cells(region, shulkers, 32);
    return cells.gap_clear(from, to);
}

bool pathfinder::has_footing(BlockSource* region, double x, double z, int floor_block_y, float feet_y, bool shulkers) {
    if (!region) return false;
    // the edge of the player box can touch ground before its center crosses the ledge
    constexpr double radius = .2999;
    for (int bx = int(std::floor(x-radius)); bx <= int(std::floor(x+radius)); ++bx)
        for (int bz = int(std::floor(z-radius)); bz <= int(std::floor(z+radius)); ++bz) {
            const BlockPos below(bx, floor_block_y, bz);
            const auto shape = shape_at(region, below, region->getBlock(below), shulkers);
            if (shape.supports && std::abs(floor_block_y+shape.top-feet_y) < .12f) return true;
        }
    return false;
}

std::optional<BlockPos> pathfinder::water_contact(LocalPlayer* player, BlockSource* region) {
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

bool pathfinder::surface_water(BlockSource* region, const BlockPos& node) {
    return region && is_water(region->getBlock(node)) && is_body_passable(region->getBlock(node.add(0, 1, 0))) &&
           clear_span(region, node.add(0, 2, 0), node.y+swim_feet_offset, node.y+swim_feet_offset+1.8f);
}

bool pathfinder::safe_swim_diagonal(BlockSource* region, const BlockPos& from, const BlockPos& to) {
    return open_water_diagonal(from, to, [&](const BlockPos& p) {return surface_water(region, p);});
}

bool pathfinder::valid_water_drop(BlockSource* region, const BlockPos& from, const BlockPos& to) {
    const int dx = to.x-from.x, dz = to.z-from.z;
    if (!region || (dx && dz) || std::abs(dx)+std::abs(dz) != 2) return false;
    search_context cells(region, false, 160);
    return cells.water_landing(from, dx/2, dz/2) == to;
}

float pathfinder::standing_y(BlockSource* region, const BlockPos& node) {
    if (!region) return float(node.y);
    if (surface_water(region, node)) return node.y + swim_feet_offset;
    const auto floor = node.add(0, -1, 0);
    const auto shape = shape_at(region, floor, region->getBlock(floor), true);
    return shape.supports ? floor.y + shape.top : float(node.y);
}

BlockPos pathfinder::player_node(LocalPlayer* player, BlockSource* region, bool swim) {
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
        if (shape.supports && ((shape.top < .999f && std::abs(fraction - shape.top) < .06f) ||
            (std::abs(fraction - .5f) < .06f && normalized_block_name(support).ends_with("_stairs"))))
            ++node.y;
    }
    return node;
}

bool pathfinder::clear_span(BlockSource* region, const BlockPos& pos, float bottom, float top, bool swim) {
    if (!region || top <= pos.y || bottom >= pos.y + 1.f) return true;
    auto* block = region->getBlock(pos);
    if (is_body_passable(block, swim)) return true;
    const auto shape = shape_at(region, pos, block);
    return top <= pos.y + shape.bottom + .001f || bottom >= pos.y + shape.top - .001f;
}

int pathfinder::player_feet_y(LocalPlayer* player) {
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
            open = pathfinder::is_body_passable(region->getBlock(p), true);
        }
        if (open) continue;
        const float ray_y = eye.y + dy*t;
        if (!pathfinder::clear_span(region, p, ray_y-.001f, ray_y+.001f, true)) return false;
    }
    return false;
}
}

bool pathfinder::can_interact(BlockSource* region, const Vec3<float>& eye, const BlockPos& target, float reach) {
    return visible_point(region, eye, target, {target.x+.5f, target.y+.5f, target.z+.5f}, reach);
}

Vec3<float> pathfinder::face_point(const BlockPos& block, uint8_t face) {
    const auto& n = face_normal[face];
    return {block.x+.5f+n[0]*.48f, block.y+.5f+n[1]*.48f, block.z+.5f+n[2]*.48f};
}

std::optional<uint8_t> pathfinder::mining_face(BlockSource* region, const Vec3<float>& eye, const BlockPos& block, float reach) {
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
float pathfinder::heuristic(const path_goal& goal, const BlockPos& pos) {
    const float dx = std::abs(static_cast<float>(pos.x - goal.target.x));
    const float dy = std::abs(static_cast<float>(pos.y - goal.target.y));
    const float dz = std::abs(static_cast<float>(pos.z - goal.target.z));
    const float octile = std::max(dx, dz) + 0.41421356f * std::min(dx, dz);
    switch (goal.type) {
    case goal_kind::dry_bank: return 0.f;
    case goal_kind::coordinates: return std::max(octile, std::max(0.f, dy-1.f));
    case goal_kind::block: return std::max(octile, dy);
    case goal_kind::xz: return octile;
    case goal_kind::work:
        return std::max(0.f, std::hypot(std::hypot(dx, dz), float(pos.y+1.12f-goal.target.y)) - goal.near_radius - 1.f)*.7f;
    case goal_kind::near: return std::max(0.f, std::sqrt(dx*dx + dy*dy + dz*dz) - goal.near_radius) * 0.8f;
    case goal_kind::interact: return std::max(0.f, std::sqrt(dx*dx + dz*dz) - goal.near_radius);
    case goal_kind::directional_axis: {
        const int x = pos.x - goal.axis_x, z = pos.z - goal.axis_z;
        const float progress = static_cast<float>(x * goal.dir_x + z * goal.dir_z);
        const float lateral = std::abs(static_cast<float>(-x * goal.dir_z + z * goal.dir_x));
        return std::max(0.f, goal.forward_distance - progress) + lateral * goal.axis_penalty + dy * 1.25f;
    }
    }
    return octile;
}
bool pathfinder::reached(const path_goal& goal, const BlockPos& pos, BlockSource* region, bool walk_on_shulkers) {
    switch (goal.type) {
    case goal_kind::dry_bank: {
        const auto floor = pos.add(0, -1, 0);
        if (!region || !shape_at(region, floor, region->getBlock(floor), walk_on_shulkers).supports ||
            is_water(region->getBlock(pos))) return false;
        const auto y = standing_y(region, pos);
        return clear_span(region, pos, y, y+1.8f) && clear_span(region, pos.add(0, 1, 0), y, y+1.8f);
    }
    case goal_kind::coordinates:
        return pos.x == goal.target.x && pos.z == goal.target.z &&
            int(std::floor(standing_y(region, pos)+.001f)) == goal.target.y;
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
    case goal_kind::interact:
        return region && is_body_passable(region->getBlock(pos)) &&
            is_safe_support(region->getBlock(BlockPos(pos.x, pos.y - 1, pos.z)), walk_on_shulkers) &&
            can_interact(region, Vec3<float>(pos.x + 0.5f, pos.y + 1.62f, pos.z + 0.5f), goal.target, std::max(1.f, goal.near_radius - 0.25f));
    case goal_kind::directional_axis:
        return (pos.x - goal.axis_x) * goal.dir_x + (pos.z - goal.axis_z) * goal.dir_z >= goal.forward_distance;
    }
    return false;
}
float pathfinder::break_cost(Block* block, const search_options& options) {
    if (!block || !block->blockLegacy || is_dangerous(block)) return options.hazard_cost;
    if (is_protected(block) && !(options.allow_container_break && is_container(block))) return options.hazard_cost;
    const auto n = normalized_block_name(block);
    float factor = 2.f;
    if (n == "netherrack" || n == "dirt" || n == "sand" || n == "gravel") factor = 0.65f;
    else if (contains_word(n, "leaves") || contains_word(n, "wool")) factor = 0.8f;
    else if (n == "obsidian" || n == "crying_obsidian") factor = 12.f;
    else if (contains_word(n, "deepslate")) factor = 3.5f;
    else if (contains_word(n, "stone") || contains_word(n, "cobble") || contains_word(n, "brick")) factor = 2.4f;
    else if (contains_word(n, "log") || contains_word(n, "wood") || contains_word(n, "planks")) factor = 1.8f;
    return options.break_base_cost * factor;
}
bool pathfinder::can_occupy(search_context& context, const BlockPos& pos, const search_options& options,
                              float bottom, float top, std::vector<BlockPos>& breaks, float& extra,
                              const std::optional<BlockPos>& water_side) {
    if (top <= pos.y + .001f || bottom >= pos.y + 1.f - .001f) return true;
    const auto& c = context.at(pos);
    if (!c.known) return false;
    if (c.passable || top <= pos.y + c.shape.bottom + .001f || bottom >= pos.y + c.shape.top - .001f) return true;
    if (c.water) return options.allow_swim;
    if (options.constrain_break && (pos.x<options.break_min.x || pos.x>options.break_max.x || pos.y<options.break_min.y || pos.y>options.break_max.y || pos.z<options.break_min.z || pos.z>options.break_max.z)) return false;
    if (std::find(options.protected_break_cells.begin(), options.protected_break_cells.end(), pos) != options.protected_break_cells.end()) return false;
    if (c.hazard || c.hard || !options.allow_break) return false;
    if (c.protected_block && !(options.allow_container_break && is_container(c.block))) return false;
    if (!context.safe_cut(pos, water_side)) return false;
    auto [price, fresh] = context.mining_costs.try_emplace(c.block, 0.f);
    if (fresh) {
        price->second = break_cost(c.block, options);
        if (options.tool_speed) price->second = std::max(.8f, price->second*4.f/std::max(1.f, options.tool_speed(c.block)));
        // even a fast tool needs time to equip, aim at each face and confirm the break
        if (options.prefer_walking) price->second += 3.f;
    }
    const float cost = price->second;
    if (cost >= options.hazard_cost) return false;
    if (std::find(breaks.begin(), breaks.end(), pos) == breaks.end()) {
        breaks.push_back(pos);
        extra += cost;
    }
    return true;
}
bool pathfinder::evaluate_stand(search_context& context, const BlockPos& from, const BlockPos& dest,
                                  step_kind base_type, const search_options& options, move_candidate& out) {
    out = move_candidate{};
    if (std::find(options.blocked_cells.begin(), options.blocked_cells.end(), dest) != options.blocked_cells.end()) return false;
    float extra = 0.f;
    std::vector<BlockPos> breaks;
    const BlockPos ground_pos(dest.x, dest.y-1, dest.z);
    const auto& ground = context.at(ground_pos);
    if (!ground.known) return false;
    const auto& previous = context.at(from.add(0, -1, 0));
    const bool from_water = options.allow_swim && context.surface(from);
    const auto water_side = from_water && options.prefer_walking ? std::optional<BlockPos>{from} : std::nullopt;
    const bool swimming = context.at(dest).water;
    if ((from_water || swimming) && std::any_of(options.failed_crossings.begin(), options.failed_crossings.end(),
        [&](const water_crossing& c) {
            return c.blocks(from, dest, !from_water && swimming);
        })) return false;
    if (swimming && (!options.allow_swim || (!context.surface(dest) && !(from_water && options.allow_break && options.prefer_walking)))) return false;
    if (context.at(dest.add(0, 1, 0)).water) return false;
    const float from_y = from_water ? from.y+swim_feet_offset : (previous.support ? from.y-1.f+previous.shape.top : float(from.y));
    const float dest_y = swimming ? dest.y+swim_feet_offset : (ground.support ? ground_pos.y+ground.shape.top : float(dest.y));
    const float rise = dest_y - from_y;
    const float max_drop = swimming && ground.water ? max_water_entry_drop : 1.01f;
    if (rise > 1.01f || rise < -max_drop) return false;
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
        cost += length*(context.at(dest).flowing ? 5.f : 2.f);
        if (from_water && rise > .25f) cost += 2.f;
        if (from_water && options.current_at && std::abs(from.y-options.current_at->y) <= 1) {
            const int distance = std::max(std::abs(from.x-options.current_at->x), std::abs(from.z-options.current_at->z));
            if (distance < 6) {
                const float flow = (dest.x-from.x)*options.water_drift.x+(dest.z-from.z)*options.water_drift.y;
                const float weight = (6-distance)/6.f;
                cost += weight*length*std::clamp(-flow*55.f/length, -1.5f, 12.f);
            }
        }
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
void pathfinder::append_neighbors(search_context& context, const BlockPos& current,
                                    const search_options& options, std::vector<move_candidate>& out) {
    out.clear();
    out.reserve(24);
    static constexpr int cardinal[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto& d : cardinal) {
        const BlockPos flat(current.x+d[0], current.y, current.z+d[1]);
        move_candidate move;
        if (evaluate_stand(context, current, flat, step_kind::walk, options, move)) out.push_back(std::move(move));
        if (options.allow_step_up && (context.at(flat).support || (options.allow_swim && context.at(flat).water))) {
            if (evaluate_stand(context, current, BlockPos(flat.x, flat.y+1, flat.z), step_kind::jump_up, options, move)) out.push_back(std::move(move));
        }
        if (options.allow_step_down && evaluate_stand(context, current, BlockPos(flat.x, flat.y-1, flat.z), step_kind::step_down, options, move)) out.push_back(std::move(move));
        // a bank one block above water is two nodes above the swimming feet
        const auto entry = flat.add(0, -2, 0);
        if (options.allow_step_down && options.allow_swim && context.at(entry).water && context.at(entry.add(0, -1, 0)).water &&
            evaluate_stand(context, current, entry, step_kind::step_down, options, move)) out.push_back(std::move(move));
        if (options.allow_water_drop && options.allow_swim && options.allow_step_down && context.at(entry).open_air) {
            const auto pool = context.water_landing(current, d[0], d[1]);
            if (pool && std::find(options.blocked_cells.begin(), options.blocked_cells.end(), *pool) == options.blocked_cells.end() &&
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
        if (options.max_jump_gap > 0 && context.at(flat.add(0, -1, 0)).passable) {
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
            if (!open_water_diagonal(current, dest, [&](const BlockPos& p) {return context.surface(p);})) continue;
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
bool pathfinder::has_side_exit(BlockSource* region, const BlockPos& junction, const std::deque<BlockPos>& trail,
                               const search_options& options) {
    search_options walk = options;
    walk.allow_break = walk.allow_place = walk.allow_water_drop = false;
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

pathfinder::search_result pathfinder::probe_passage(BlockSource* region, const BlockPos& start,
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

pathfinder::search_result pathfinder::retreat_from_mobs(BlockSource* region, const BlockPos& start, const path_goal& goal, search_options options) {
    search_result best;
    if (!region || options.mobs.empty()) return best;
    options.allow_break = options.allow_place = options.allow_water_drop = false;
    options.max_jump_gap = 0;
    search_context cells(region, options.walk_on_shulkers, 128);
    cells.dimension = options.dimension;
    cells.player_y = start.y;
    const float initial = cells.risk(start, options);
    float best_score = initial;
    float best_distance = std::numeric_limits<float>::max();
    std::vector<move_candidate> first, second;
    append_neighbors(cells, start, options, first);
    for (const auto& a : first) {
        const float risk_a = cells.risk(a.feet, options);
        if (risk_a>initial+.015f) continue;
        append_neighbors(cells, a.feet, options, second);
        // even one step beyond the danger radius helps in a narrow passage
        second.push_back(a);
        for (const auto& b : second) {
            if (b.feet == start) continue;
            const float risk_b = cells.risk(b.feet, options);
            if (risk_b>risk_a+.015f) continue;
            const float score = .35f*risk_a+.65f*risk_b;
            const float dist = heuristic(goal, b.feet);
            if (score >= initial-.025f || score>best_score+.0001f ||
                (std::abs(score-best_score) <= .0001f && dist >= best_distance)) continue;
            best_score = score;
            best_distance = dist;
            path_step root;
            root.feet = start;
            path_step one;
            one.feet = a.feet;
            one.type = a.type;
            one.step_cost = a.cost;
            best.steps = {root, one};
            best.total_cost = a.cost;
            if (b.feet != a.feet) {
                path_step two;
                two.feet = b.feet;
                two.type = b.type;
                two.step_cost = b.cost;
                best.steps.push_back(two);
                best.total_cost += b.cost;
            }
            best.found = true;
        }
    }
    return best;
}

bool pathfinder::join_continuation(std::vector<path_step>& path, std::size_t first, const std::vector<path_step>& next) {
    if (next.empty() || first >= path.size()) return false;
    std::unordered_map<BlockPos, std::size_t, pos_hash> pending;
    for (auto i = first; i<path.size(); ++i) pending.try_emplace(path[i].feet, i);
    // Splicing at the last shared node avoids making the player walk a loop
    // just to join a newer continuation. Keep the prefix already walked.
    for (auto i = next.size(); i-- > 0; ) {
        auto it = pending.find(next[i].feet);
        if (it == pending.end()) continue;
        path.resize(it->second+1);
        path.insert(path.end(), next.begin()+i+1, next.end());
        return true;
    }
    return false;
}

bool pathfinder::continues_beyond(search_context& cells, const BlockPos& origin, const BlockPos& edge,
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

struct pathfinder::path_search::search_data {
    BlockPos start;
    path_goal goal;
    search_options options;
    std::vector<BlockPos> alternate_ends;
    BlockPos join_min{}, join_max{};
    int radius, height, width, root, best, finish = -1;
    bool survey, distant_frontier, open_endpoint, finished = false;
    int frontier = -1, compare_until = -1;
    int height_column = -1;
    bool height_blocked = false;
    std::unordered_map<BlockPos, unsigned, pos_hash> visits;
    std::unordered_multimap<BlockPos, BlockPos, pos_hash> failed;
    bool blocked_by_mob = false;
    search_context::Cache terrain;
    BlockSource* terrain_source = nullptr;
    std::optional<BlockPos> frontier_unloaded;
    double frontier_score = std::numeric_limits<double>::infinity(), first_frontier_rank = 0.;
    double start_remaining, best_score;
    int expanded = 0, reads = 0;
    float elapsed_ms = 0.f;
    std::unordered_map<int, node_record> nodes;
    std::priority_queue<open_entry> open;

    int index(int x, int y, int z) const { return ((y+height)*width+(z+radius))*width+x+radius; }
    BlockPos position(int i) const {
        return start.add(i%width-radius, i/(width*width)-height, (i/width)%width-radius);
    }
    double remaining(const BlockPos& p) const {
        if (goal.type != goal_kind::coordinates) return heuristic(goal, p);
        return std::hypot(std::hypot(double(p.x)-goal.target.x, double(p.z)-goal.target.z), double(p.y)-goal.target.y);
    }
    double estimate(const BlockPos& p) const {
        if (!alternate_ends.empty()) {
            // lower bound on the distance to any connection point in the box
            const int x = std::max({join_min.x-p.x, p.x-join_max.x, 0});
            const int z = std::max({join_min.z-p.z, p.z-join_max.z, 0});
            const int y = std::max({join_min.y-p.y, p.y-join_max.y, 0});
            return std::max(double(y), std::max(x, z)+.41421356237*std::min(x, z));
        }
        if (goal.type != goal_kind::coordinates) return heuristic(goal, p);
        const double x = std::abs(double(p.x)-goal.target.x), z = std::abs(double(p.z)-goal.target.z);
        const double height_cost = options.allow_water_drop && p.y>goal.target.y ? .45 : 1.;
        return std::max(std::max(x, z)+.41421356237*std::min(x, z),
            std::max(0., std::abs(double(p.y)-goal.target.y)-1.)*height_cost);
    }
    bool fresh_frontier(const BlockPos& p) const {
        return std::none_of(options.spent_frontiers.begin(), options.spent_frontiers.end(), [&](const BlockPos& old) {
            const int dx = std::abs(p.x-old.x), dz = std::abs(p.z-old.z);
            return dx < 4 && dz < 4 && dx*dx+dz*dz < 16 && std::abs(p.y-old.y) <= 2;
        });
    }
    void check_height_plane(BlockSource* region, int slice_nodes, float slice_ms) {
        if (height_column < 0) return;
        const auto began = std::chrono::steady_clock::now();
        const int total = width*width, end = std::min(total, height_column+std::clamp(slice_nodes, 1, 2048)*4);
        const bool up = goal.target.y>start.y;
        const int y = up ? start.y : start.y-1;
        Block* last = nullptr;
        // climbing needs support or water at this height, descending needs a gap in bedrock
        for (int n = 0; height_column<end; ++n, ++height_column) {
            if (n && n%64 == 0 && slice_ms > 0.f &&
                std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count() >= slice_ms*.25f) break;
            const int x = start.x+height_column%width-radius, z = start.z+height_column/width-radius;
            auto* block = region->getBlock({x, y, z});
            ++reads;
            if (!block || (block != last && (up ? !is_air_like(block) : normalized_block_name(block) != "bedrock"))) {
                height_column = -1;
                return;
            }
            last = block;
        }
        if (height_column == total) {
            height_blocked = true;
            finished = true;
        }
    }
    search_data(BlockPos origin, const path_goal& target, const search_options& settings, bool early_frontier)
        : start(origin), goal(target), options(settings), radius(std::clamp(settings.search_radius, 4, max_radius)),
          height(std::clamp(settings.vertical_range, 1, max_water_drop+4)), width(radius*2+1), root(index(0, 0, 0)), best(root),
          survey(early_frontier && target.type == goal_kind::coordinates),
          distant_frontier(early_frontier && (std::abs(double(target.target.x)-start.x)>radius ||
                                            std::abs(double(target.target.z)-start.z)>radius)),
          open_endpoint(early_frontier && settings.allow_break), start_remaining(remaining(start)),
          best_score(goal.type == goal_kind::coordinates ? std::numeric_limits<double>::infinity() : start_remaining) {
        if (survey && !settings.allow_place && start.x == goal.target.x && start.z == goal.target.z &&
            std::abs(start.y-goal.target.y) > 1) height_column = 0;
        options.max_nodes = std::clamp(options.max_nodes, 128, max_search_nodes);
        for (const auto& pos : options.recent_footsteps) ++visits[pos];
        for (const auto& [from, to] : options.failed_steps) failed.emplace(from, to);
        nodes.reserve(std::min(options.max_nodes, 4096));
        auto& first = nodes[root];
        first.g = 0.f;
        first.edge.feet = start;
        open.push({estimate(start), 0.f, root});
    }
};

pathfinder::path_search::path_search(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier,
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
}
pathfinder::path_search::~path_search() = default;
pathfinder::path_search::path_search(path_search&&) noexcept = default;
int pathfinder::path_search::expanded_nodes() const { return data->expanded; }
const BlockPos& pathfinder::path_search::origin() const { return data->start; }
void pathfinder::path_search::restart_at(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier) {
    auto next = std::make_unique<search_data>(start, goal, options, stop_at_frontier);
    if (data->options.dimension == options.dimension && data->options.walk_on_shulkers == options.walk_on_shulkers) {
        next->terrain = std::move(data->terrain);
        next->terrain_source = data->terrain_source;
    }
    data = std::move(next);
}

bool pathfinder::path_search::extend_budget() {
    auto& d = *data;
    if (!d.finished || d.finish >= 0 || d.open.empty() || d.expanded<d.options.max_nodes ||
        d.options.max_nodes >= max_search_nodes) return false;
    d.options.max_nodes = std::min(2*d.options.max_nodes, max_search_nodes);
    d.finished = false;
    return true;
}
bool pathfinder::path_search::matches(const BlockPos& start, const path_goal& goal) const {
    const auto& g = data->goal;
    return data->start == start && g.type == goal.type && g.target == goal.target && g.near_radius == goal.near_radius &&
        g.dir_x == goal.dir_x && g.dir_z == goal.dir_z && g.axis_x == goal.axis_x && g.axis_z == goal.axis_z &&
        g.forward_distance == goal.forward_distance && g.axis_penalty == goal.axis_penalty;
}

bool pathfinder::path_search::advance(BlockSource* region, int slice_nodes, float slice_ms) {
    auto& d = *data;
    if (!region || d.finished) return true;
    const auto began = std::chrono::steady_clock::now();
    d.check_height_plane(region, slice_nodes, slice_ms);
    if (d.height_blocked) {
        d.elapsed_ms += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count();
        return true;
    }
    const int end = std::min(d.options.max_nodes, d.expanded+std::max(1, slice_nodes));
    int popped = 0;
    search_context context(region, d.options.walk_on_shulkers);
    if (d.terrain_source != region) {
        d.terrain = {};
        d.terrain_source = region;
    }
    context.cache = &d.terrain;
    context.dimension = d.options.dimension;
    context.player_y = d.start.y;
    std::vector<move_candidate> neighbors;
    while (!d.open.empty() && d.expanded<end) {
        if (slice_ms > 0.f && popped > 0 && popped%8 == 0 &&
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count() >= slice_ms) break;
        const auto entry = d.open.top();
        d.open.pop();
        ++popped;
        auto& record = d.nodes.at(entry.index);
        if (record.closed || entry.g>record.g+.0001f) continue;
        record.closed = true;
        ++d.expanded;
        const auto current = d.position(entry.index);
        if (reached(d.goal, current, region, d.options.walk_on_shulkers) ||
            std::find(d.alternate_ends.begin(), d.alternate_ends.end(), current) != d.alternate_ends.end()) {
            d.finish = entry.index;
            d.finished = true;
            break;
        }
        if (d.compare_until >= 0 && (d.expanded >= d.compare_until || entry.f>d.first_frontier_rank+12.)) {
            d.finished = true;
            break;
        }
        append_neighbors(context, current, d.options, neighbors);
        // a partial dig needs an exit into open space unless it reaches the goal itself
        const bool excavated = record.excavated;
        if (d.goal.type == goal_kind::coordinates && entry.index != d.root &&
            (!d.open_endpoint || record.edge.to_break.empty()) && !d.visits.contains(current) && d.fresh_frontier(current)) {
            const double left = d.remaining(current);
            const int dx = current.x-d.start.x, dz = current.z-d.start.z;
            const double score = left+.65*std::max(0., entry.g-std::hypot(double(dx), double(dz)));
            const bool gains_height = excavated && left < d.start_remaining+3. &&
                std::abs(current.y-d.goal.target.y)+2 < std::abs(d.start.y-d.goal.target.y);
            if ((left<d.start_remaining-1.e-8 || gains_height) && score<d.best_score) {
                d.best_score = score;
                d.best = entry.index;
            }
            if (d.survey && (left <= d.start_remaining-.5 ||
                (d.distant_frontier && left<d.start_remaining+.45*d.radius))) {
                const int span = std::max(std::abs(dx), std::abs(dz));
                const auto stream = left <= d.start_remaining-.5 ? context.unloaded_neighbor(current, d.goal.target) : std::nullopt;
                const bool leads_out = span >= d.radius-1 && std::any_of(neighbors.begin(), neighbors.end(), [&](const move_candidate& n) {
                    return std::max(std::abs(n.feet.x-d.start.x), std::abs(n.feet.z-d.start.z))>span;
                });
                if (stream || leads_out) {
                    const auto& cell = context.at(current);
                    const double rank = left-d.start_remaining+.8*entry.g+(cell.flowing ? 7. : (cell.water ? 3. : 0.));
                    if (rank<d.frontier_score && (stream ||
                        continues_beyond(context, d.start, current, d.goal, d.options))) {
                        d.frontier = entry.index;
                        d.frontier_score = rank;
                        d.frontier_unloaded = stream;
                        if (d.compare_until < 0 && (d.distant_frontier || (stream && !context.observed(d.goal.target)))) {
                            d.first_frontier_rank = entry.f;
                            d.compare_until = d.expanded+std::clamp(3*d.radius, 96, 512);
                        }
                    }
                }
            }
        }
        const auto [first_failure, end_failure] = d.failed.equal_range(current);
        for (const auto& move:neighbors) {
            if (std::any_of(first_failure, end_failure, [&](const auto& edge) {return edge.second == move.feet;})) continue;
            const int x = move.feet.x-d.start.x, y = move.feet.y-d.start.y, z = move.feet.z-d.start.z;
            if (std::abs(x)>d.radius || std::abs(z)>d.radius || std::abs(y)>d.height ||
                move.cost <= 0.f || move.cost >= d.options.hazard_cost) continue;
            const int next = d.index(x, y, z);
            const float lateral = d.goal.type == goal_kind::directional_axis
                ? std::abs(float(-(move.feet.x-d.goal.axis_x)*d.goal.dir_z+(move.feet.z-d.goal.axis_z)*d.goal.dir_x))*d.options.lateral_step_penalty : 0.f;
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
            // use the slope the search just found if terrain changed during the scan
            if (d.height_column >= 0 && ((y > 0 && d.goal.target.y>d.start.y) || (y < 0 && d.goal.target.y<d.start.y)))
                d.height_column = -1;
            const float tentative = entry.g+cost;
            auto& n = d.nodes[next];
            if (tentative+.0001f >= n.g) continue;
            n.g = tentative;
            n.parent = entry.index;
            n.closed = false;
            n.excavated = excavated || !move.to_break.empty();
            n.edge.feet = move.feet;
            n.edge.type = move.type;
            n.edge.step_cost = cost;
            n.edge.to_break = move.to_break;
            n.edge.has_place = move.has_place;
            n.edge.to_place = move.to_place;
            d.open.push({tentative+d.estimate(move.feet), tentative, next});
            if (d.goal.type != goal_kind::coordinates) {
                const double score = d.remaining(move.feet)+tentative*.08;
                if (score<d.best_score-1.e-8) {
                    d.best_score = score;
                    d.best = next;
                }
            }
        }
    }
    d.reads += context.reads;
    d.elapsed_ms += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count();
    d.finished = d.finished || d.open.empty() || d.expanded >= d.options.max_nodes;
    return d.finished;
}

pathfinder::search_result pathfinder::path_search::result() const {
    const auto& d = *data;
    search_result route;
    route.expanded_nodes = d.expanded;
    route.block_reads = d.reads;
    route.search_ms = d.elapsed_ms;
    route.blocked_by_mob = d.blocked_by_mob;
    route.height_blocked = d.height_blocked;
    if (route.height_blocked) return route;
    route.budget_exceeded = !d.finished || (d.expanded >= d.options.max_nodes && d.finish < 0 && !d.open.empty());
    const int end = d.finish >= 0 ? d.finish : (d.frontier >= 0 ? d.frontier : d.best);
    route.frontier = d.finish < 0 && d.frontier >= 0;
    if (route.frontier) route.unloaded_edge = d.frontier_unloaded;
    if (end == d.root && d.finish < 0) return route;
    int i = end;
    while (i != d.root && i >= 0 && route.steps.size()<d.nodes.size()) {
        const auto& node = d.nodes.at(i);
        route.steps.push_back(node.edge);
        i = node.parent;
    }
    if (i != d.root) {
        route.steps.clear();
        return route;
    }
    route.steps.push_back(d.nodes.at(d.root).edge);
    std::reverse(route.steps.begin(), route.steps.end());
    route.found = true;
    route.reached_goal = d.finish >= 0;
    route.partial = !route.reached_goal;
    route.total_cost = d.nodes.at(end).g;
    return route;
}

pathfinder::search_result pathfinder::path_search::executable_prefix(const BlockPos& from) const {
    const auto& d = *data;
    if (!d.survey || d.best == d.root) return {};
    auto route = result();
    const auto first = std::find_if(route.steps.begin(), route.steps.end(), [&](const path_step& s) {return s.feet == from;});
    if (first == route.steps.end()) return {};
    auto end = first+1;
    auto last_cut = first;
    while (end != route.steps.end() && end-first <= 16) {
        const auto type = end->type;
        if (end->has_place || d.visits.contains(end->feet) || !d.fresh_frontier(end->feet)) break;
        if (type == step_kind::break_traverse) {
            // a short cut is worth digging when the open passage behind it is known
            if (d.expanded < 512 || last_cut != first || end->to_break.size() > 2) break;
            last_cut = end;
        } else if (type != step_kind::walk && type != step_kind::diagonal && type != step_kind::step_down &&
                   type != step_kind::jump_up && type != step_kind::swim) break;
        ++end;
    }
    // keep a few verified steps ahead, including when moving around an obstacle
    if (last_cut != first && end-last_cut < 7) end = last_cut;
    const auto& goal = d.goal.target;
    const auto horizontal = [&](const BlockPos& p) {
        return std::hypot(double(goal.x)-p.x, double(goal.z)-p.z);
    };
    const auto horizontal_gain = [&](const BlockPos& p) {
        return std::abs(goal.y-p.y) <= std::abs(goal.y-from.y) && horizontal(from)-horizontal(p) >= 4.;
    };
    const bool reaches_xz = end == route.steps.end() && horizontal(from) > 0. && horizontal(route.steps.back().feet) == 0.;
    if (!reaches_xz) {
        if (end-first < 8) return {};
        const auto& ahead = (end-1)->feet;
        if (!horizontal_gain(ahead) && !horizontal_gain(route.steps.back().feet) &&
            d.remaining(from)-d.remaining(ahead) < 3. && d.remaining(from)-d.remaining(route.steps.back().feet) < 6.) return {};
        route.steps.erase(end-4, route.steps.end());
    }
    route.steps.erase(route.steps.begin(), first);
    route.steps.front() = path_step{};
    route.steps.front().feet = from;
    route.frontier = route.reached_goal = false;
    route.unloaded_edge.reset();
    route.partial = route.provisional = true;
    route.total_cost = 0.f;
    for (const auto& step:route.steps) route.total_cost += step.step_cost;
    return route;
}

pathfinder::search_result pathfinder::calculate(LocalPlayer* player, BlockSource* region,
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
