#pragma once

#include "../bedrock/sdk/game.h"
#include "mob_avoidance.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class pathfinder {
public:
    enum class goal_kind : uint8_t {
        block = 0,
        near,
        xz,
        directional_axis,
        interact,
        coordinates,
        work,
        dry_bank
    };

    enum class step_kind : uint8_t {
        start = 0,
        walk,
        diagonal,
        jump_up,
        step_down,
        break_traverse,
        bridge,
        swim,
        gap_jump,
        water_drop
    };

    enum class cell_kind : uint8_t {
        free = 0,
        solid_safe,
        breakable,
        placeable,
        hazard,
        unbreakable,
        unknown
    };

    struct path_goal {
        goal_kind type = goal_kind::block;
        BlockPos target{0, 0, 0};
        float near_radius = 1.0f;

        int dir_x = 0;
        int dir_z = 1;
        int axis_x = 0;
        int axis_z = 0;
        int forward_distance = 10;
        float axis_penalty = 3.5f;
    };

    static constexpr int max_radius = 192;
    static constexpr int max_search_nodes = 262144;
    struct water_crossing {
        BlockPos to{};
        int dx = 0, dz = 0;
        bool avoid_entry = false;
        bool nearby(const BlockPos& p) const;
        bool blocks(const BlockPos& from, const BlockPos& dest, bool entering = false) const;
    };
    struct search_options {
        int search_radius = 12;
        int vertical_range = 3;
        int max_nodes = 3500;
        bool allow_diagonal = true;
        bool allow_step_up = true;
        bool allow_step_down = true;
        bool allow_break = true;
        bool allow_place = true;
        bool avoid_fluids = true;
        bool allow_swim = false;
        bool allow_water_drop = false;
        int max_jump_gap = 0;  // missing floor cells the player can clear at the requested speed
        bool prefer_walking = false;
        float max_search_ms = 4.f;
        std::vector<BlockPos> blocked_cells;
        std::vector<std::pair<BlockPos, BlockPos>> failed_steps;
        std::vector<BlockPos> spent_frontiers;
        std::deque<BlockPos> recent_footsteps;
        std::vector<water_crossing> failed_crossings;
        std::optional<BlockPos> current_at;
        Vec2<float> water_drift{};
        mob_avoidance::mob_contacts mobs;
        int dimension = -1;

        std::vector<BlockPos> protected_break_cells;
        std::vector<BlockPos> protected_place_cells;
        bool constrain_break = false;
        BlockPos break_min{0, 0, 0}, break_max{0, 0, 0};
        bool walk_on_shulkers = false;
        bool allow_container_break = false;
        bool safe_hard_obstacle_diagonals = true;

        float walk_cost = 1.0f;
        float diagonal_cost = 1.41421356f;
        float jump_cost = 1.85f;
        float step_down_cost = 1.25f;
        float place_cost = 3.0f;
        float break_base_cost = 2.0f;
        float (*tool_speed)(Block*) = nullptr;
        float hazard_cost = 1000000.0f;
        float lateral_step_penalty = 0.20f;
    };

    struct path_step {
        BlockPos feet{0, 0, 0};
        step_kind type = step_kind::start;
        float step_cost = 0.f;
        std::vector<BlockPos> to_break;
        bool has_place = false;
        BlockPos to_place{0, 0, 0};
    };

    struct search_result {
        bool found = false;
        bool reached_goal = false;
        bool partial = false;
        bool frontier = false;
        bool provisional = false;
        bool height_blocked = false;
        bool blocked_by_mob = false;
        std::optional<BlockPos> unloaded_edge;
        int expanded_nodes = 0;
        int block_reads = 0;
        float search_ms = 0.f;
        bool budget_exceeded = false;
        float total_cost = 0.f;
        std::vector<path_step> steps;

        void clear() {
            found = false;
            reached_goal = false;
            partial = false;
            frontier = provisional = height_blocked = false;
            blocked_by_mob = false;
            unloaded_edge.reset();
            expanded_nodes = 0;
            block_reads = 0;
            search_ms = 0.f;
            budget_exceeded = false;
            total_cost = 0.f;
            steps.clear();
        }
    };

    // check terrain each slice and reuse the queue, materials and chunk evidence
    class path_search {
        struct search_data;
        std::unique_ptr<search_data> data;
    public:
        path_search(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier = false,
               std::vector<BlockPos> alternate_ends = {});
        ~path_search();
        path_search(path_search&&) noexcept;
        bool advance(BlockSource* region, int slice_nodes, float slice_ms);
        bool extend_budget();
        void restart_at(BlockPos start, const path_goal& goal, const search_options& options, bool stop_at_frontier);
        search_result result() const;
        search_result executable_prefix(const BlockPos& from) const;
        int expanded_nodes() const;
        bool matches(const BlockPos& start, const path_goal& goal) const;
        const BlockPos& origin() const;
    };

    static path_goal make_block_goal(const BlockPos& pos);
    static path_goal make_near_goal(const BlockPos& pos, float radius);
    static path_goal make_interact_goal(const BlockPos& pos, float reach);
    static path_goal make_xz_goal(int x, int z);
    static path_goal make_directional_goal(const BlockPos& start_feet, int dir_x, int dir_z,
                                    int forward_distance, float axis_penalty = 3.5f);

    search_result calculate(LocalPlayer* player, BlockSource* region, const path_goal& goal,
                     const search_options& options) const;

    static std::string normalized_block_name(Block* block);
    static bool is_air_like(Block* block);
    static bool is_fluid(Block* block);
    static bool is_water(Block* block);
    static bool is_container(Block* block);
    static bool is_protected(Block* block);
    static bool can_safely_break(BlockSource* region, const BlockPos& pos, bool allow_container_break = false,
                               std::optional<BlockPos> water_side = {});
    static bool is_body_passable(Block* block, bool allow_water = false);
    static bool is_safe_support(Block* block, bool walk_on_shulkers = false);
    static bool is_shulker(Block* block);
    static bool can_interact(BlockSource* region, const Vec3<float>& eye, const BlockPos& target, float reach);
    static Vec3<float> face_point(const BlockPos& block, uint8_t face);
    static std::optional<uint8_t> mining_face(BlockSource* region, const Vec3<float>& eye, const BlockPos& block, float reach);
    static bool reached(const path_goal& goal, const BlockPos& feet, BlockSource* region, bool walk_on_shulkers = false);
    static bool is_dangerous(Block* block);
    static bool is_unbreakable(Block* block);
    static bool isSolid(Block* block);
    static bool is_replaceable(BlockSource* region, const BlockPos& pos, Block* block);
    struct block_shape { float bottom, top; bool supports; };
    static block_shape shape_at(BlockSource* region, BlockPos pos, Block* block, bool walk_on_shulkers = false);
    static float standing_y(BlockSource* region, const BlockPos& node);
    static BlockPos player_node(LocalPlayer* player, BlockSource* region, bool swim = false);
    static bool clear_span(BlockSource* region, const BlockPos& pos, float bottom, float top, bool swim = false);
    static int player_feet_y(LocalPlayer* player);
    static constexpr float swim_feet_offset = .40f;
    static constexpr float max_water_entry_drop = 2.f - swim_feet_offset + .02f;
    static bool has_footing(BlockSource* region, double x, double z, int floor_block_y, float feet_y, bool walk_on_shulkers);
    static std::optional<BlockPos> water_contact(LocalPlayer* player, BlockSource* region);
    static bool surface_water(BlockSource* region, const BlockPos& node);
    // block -1 belongs to chunk -1, so floor the quotient west and north of zero
    [[nodiscard]] static constexpr int chunk_of(int n) noexcept { return n / 16 - (n % 16 < 0); }
    static bool chunk_has_terrain(BlockSource* region, const BlockPos& probe, int player_y, int dimension, int* reads = nullptr);
    static bool safe_swim_diagonal(BlockSource* region, const BlockPos& from, const BlockPos& to);
    static constexpr int max_water_drop = 32;
    static bool valid_water_drop(BlockSource* region, const BlockPos& from, const BlockPos& to);
    static bool has_side_exit(BlockSource* region, const BlockPos& junction, const std::deque<BlockPos>& trail,
                            const search_options& options);
    static search_result probe_passage(BlockSource* region, const BlockPos& start, const path_goal& goal, const search_options& options);
    static search_result retreat_from_mobs(BlockSource* region, const BlockPos& start, const path_goal& goal, search_options options);
    static bool join_continuation(std::vector<path_step>& path, std::size_t first, const std::vector<path_step>& next);
    static bool gap_clear(BlockSource* region, const BlockPos& from, const BlockPos& to, bool walk_on_shulkers);
    static int jumpable_gap(float travel_speed, bool sprint);

private:
    struct search_context;
    struct move_candidate {
        BlockPos feet{0, 0, 0};
        step_kind type = step_kind::walk;
        float cost = 0.f;
        std::vector<BlockPos> to_break;
        bool has_place = false;
        BlockPos to_place{0, 0, 0};
        bool valid = false;
    };

    static float heuristic(const path_goal& goal, const BlockPos& pos);
    static float break_cost(Block* block, const search_options& options);
    static bool can_occupy(search_context& context, const BlockPos& pos,
                          const search_options& options, float bottom, float top, std::vector<BlockPos>& to_break,
                          float& extra_cost, const std::optional<BlockPos>& water_side);
    static bool evaluate_stand(search_context& context,
                              const BlockPos& from_feet, const BlockPos& dest_feet,
                              step_kind base_type, const search_options& options,
                              move_candidate& out);
    static void append_neighbors(search_context& context,
                                const BlockPos& current, const search_options& options,
                                std::vector<move_candidate>& out);
    static bool continues_beyond(search_context& cells, const BlockPos& origin, const BlockPos& edge,
                                const path_goal& goal, const search_options& options);
};
