#pragma once

#include "syntropy_miner.h"
#include "syntropy_path.h"
#include "selection.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

class Syntropy_navigation {
    Syntropy_navigation() = default;
public:
    enum class navigation_status { idle, running, reached, blocked, failed, paused };
    // the owner keeps its work rules even when a new route is needed
    struct navigation_request {
        Syntropy_path::path_goal goal;
        float speed = 0.80f;
        bool break_blocks = false;
        bool place_blocks = false;
        bool swim = false;
        bool sprint = true;
        bool smooth_waypoint_execution = false;
        bool background_input = false;
        int reserved_slot = -1;
        std::vector<BlockPos> protected_break_blocks;
        std::vector<BlockPos> protected_place_blocks;
        bool walk_on_shulkers = false;
        bool allow_container_break = false;
    };
    bool request_navigation(const void* owner, const navigation_request& request);

    bool reserve_navigation(const void* owner, const navigation_request& request);
    bool update_navigation(const void* owner, const navigation_request& request);

    bool suspend_navigation(const void* owner);
    void cancel_navigation(const void* owner);
    bool owns_navigation(const void* owner) { return owner && external_owner == owner && is_running(); }
    navigation_status status() const;

    static bool queue_command(const std::string& message);
    static bool intercept_selection_command(const std::string& message);
    void on_selection_client_update();
    bool command_task_active() const { return selection_running || goto_running; }
    static Syntropy_navigation* get();
    bool is_running() const { return active.load(); }
    void shutdown();
    void on_save_config(void* conf);
    void on_load_config(void* conf);
    void on_normal_tick(LocalPlayer* local_player);
    bool follows_camera() const { return face_movement && is_running(); }
    std::optional<Vec2<float>> camera_target(LocalPlayer* player) const;
    void on_send_packet(Packet* packet, bool& cancel);
    void on_receive_packet(Packet* packet, bool& cancel);
    void on_level_render();

private:
    std::atomic_bool active{false}, goto_running{false};
    bool goto_parkour = false, goto_water_drop = false;
    BlockPos goto_requested{};
    void finish_go_to(LocalPlayer* player, bool reached);
    void clear_route_history();
    void begin_route();
    void stop_route(LocalPlayer* player = Game::getLocalPlayer());
    template <class Visitor> void visit_settings(Visitor visit);
    std::mutex selection_command_mutex;
    struct queued_command { std::string text; std::uintptr_t world; int dimension; };
    std::deque<queued_command> selection_commands;
    std::optional<selection::position> selection1, selection2;
    std::optional<selection::bounds> selection_render_box;
    std::optional<BlockPos> selection_render_target;
    std::optional<BlockPos> checkpoint;
    static BlockPos world_pos(selection::position pos) { return {pos.x, pos.y, pos.z}; }
    void start_goto(LocalPlayer* player, selection::position destination);
    void goto_command(const std::vector<std::string>& words, LocalPlayer* player);
    void camera_command(const std::vector<std::string>& words);
    void checkpoint_command(const std::vector<std::string>& words, LocalPlayer* player);
    void visual_command(const std::vector<std::string>& words);
    void render_command(const std::vector<std::string>& words);
    std::uintptr_t selection_world = 0;
    int selection_dimension = -1;
    std::atomic_bool selection_running{false};
    bool selection_paused = false, selection_executing = false;
    bool selection_fill = false, selection_verify = false, selection_layer_audit = false;
    selection::visit_order selection_mode = selection::visit_order::layers;
    std::size_t selection_layer = 0, selection_layer_size = 1;
    std::optional<selection::position> last_order_position;
    bool strict_layers() const { return !selection_fill && selection_mode == selection::visit_order::layers; }
    int current_layer_y() const { return selection_box.max.y - int(selection_layer); }
    selection::bounds selection_box{};
    std::string selection_block, selection_status = "no selection";
    std::vector<selection::cell_state> selection_cells;
    std::vector<std::size_t> selection_order;
    std::size_t selection_cursor = 0, selection_target = 0, selection_done = 0, selection_pass_done = 0;
    int selection_target_ticks = 0, selection_stable = 0, selection_pass = 0;
    unsigned int selection_audit_sweeps = 0, selection_repair_passes = 0;
    std::uint64_t selection_scan_reads = 0, selection_reopened = 0, selection_peak_micros = 0;
    bool selection_has_target = false;
    bool selection_repositioning = false;
    void approach_work(const BlockPos& target);
    bool can_work_here(LocalPlayer* player, BlockSource* region, const BlockPos& target) const;
    void execute_command(const std::string& message, LocalPlayer* player);
    void begin_selection(LocalPlayer* player, const selection::clear_options& options,
                         bool fill, const std::string& requested);
    bool tick_selection(LocalPlayer* player, BlockSource* region);
    void finish_selection(const std::string& message);
    void selection_action_blocked(LocalPlayer* player);
    bool selection_place(LocalPlayer* player, BlockSource* region, const BlockPos& pos);
    void set_selection_cell(std::size_t index, selection::cell_state value);
    std::string selection_diagnostics() const;
    enum class route_state : int {
        idle = 0,
        planning,
        preview,
        moving,
        mining,
        placing,
        waiting,
        resyncing,
        no_path,
        no_block,
        stuck,
        reached,
        paused,
        failed
    };

    Syntropy_path::search_result current_path;
    Syntropy_path::path_goal current_goal;

    mutable std::mutex render_mutex;
    struct render_node {
        BlockPos feet;
        Syntropy_path::step_kind type;
        bool has_break = false, has_place = false;
    };
    std::vector<render_node> render_steps;
    std::vector<float> render_distances; // signed distance along the path, zero at the last node
    // advance the fade cursor even while a replacement route is being planned
    std::atomic<std::size_t> render_active{1};

    const void* external_owner = nullptr;
    bool external_suspended = false;
    navigation_request external_request;
    bool moving_enabled() const { return is_running(); }
    bool task_background_input() const { return external_owner && external_request.background_input; }
    bool breaking_enabled() const { return external_request.break_blocks; }
    bool placing_enabled() const { return external_request.place_blocks; }
    bool selection_contains(const BlockPos& p) const {
        const auto& [low, high] = selection_box;
        return (!strict_layers() || p.y == current_layer_y()) &&
               p.x >= low.x && p.x <= high.x &&
               p.y >= low.y && p.y <= high.y &&
               p.z >= low.z && p.z <= high.z;
    }
    bool external_break_protected(const BlockPos& pos) const {
        return external_owner && std::find(external_request.protected_break_blocks.begin(), external_request.protected_break_blocks.end(), pos) != external_request.protected_break_blocks.end();
    }
    bool external_place_protected(const BlockPos& pos) const {
        return external_owner && std::find(external_request.protected_place_blocks.begin(), external_request.protected_place_blocks.end(), pos) != external_request.protected_place_blocks.end();
    }
    bool swimming_enabled() const { return external_request.swim; }
    bool sprinting_enabled() const { return external_request.sprint; }
    bool sprint_intent = false;
    void set_path_sprinting(LocalPlayer* player, bool active);
    bool goal_reached(LocalPlayer* player, BlockSource* region) const;
    void recover(LocalPlayer* player, const BlockPos& blocked);
    void reset_action(LocalPlayer* player);
    void aim_at(LocalPlayer* player, const BlockPos& pos);

    // the master switch hides every overlay without changing the saved route style
    bool render_enabled = true, render_path = true;
    bool neon = true, arrows = true, glow = true, fade_visited = true, destination_pin = true;
    struct passed_segment { BlockPos from, to; double time; float distance; };
    std::deque<passed_segment> passed_segments;
    BlockPos fading_goal{};
    double goal_ended = -1.;
    int visual_dimension = -1;
    void advance_render_position(std::size_t index);
    void draw_tail(double now);
    bool allow_swim = true;
    bool allow_parkour = true;
    bool allow_water_drop = false;
    int search_chunks = 6, goto_chunks = 6;
    int goto_node_limit = 524288;
    bool leaving_ledge = false;
    int drop_ticks = 0;
    void follow_water_drop(LocalPlayer* player, const BlockPos& from, const BlockPos& pool);
    bool jump_input_owned = false;
    enum class jump_phase { align, await_lift, airborne };
    jump_phase gap_phase = jump_phase::align;
    int gap_ticks = 0;
    std::optional<BlockPos> swim_contact;
    std::optional<Vec2<float>> last_water_position;
    Vec2<float> water_drift{}, water_travel{};
    bool coasting_in_water = false;
    bool swim_input_owned = false, surfacing = false;
    int swim_stall_ticks = 0, breath_recovery = 0, submerged_ticks = 0;
    std::uint64_t last_water_warning = 0, last_cut_warning = 0;
    void follow_water_climb(LocalPlayer* player, BlockSource* region);
    float best_swim_height = 0.f, swim_target_y = 0.f;
    std::optional<BlockPos> swim_exit;
    float best_exit_distance = 0.f;
    std::optional<Syntropy_path::path_search> route_search, swim_join;
    std::optional<Syntropy_path::search_result> route_to_join;
    std::optional<Syntropy_path::path_search> walking_search;
    std::optional<Syntropy_path::search_result> mining_candidate;
    Syntropy_path::path_goal mining_goal;
    Syntropy_path::search_statistics last_search_stats{}, last_walk_stats{};
    std::string route_decision = "not planned";
    bool following_prefix = false;
    std::optional<std::chrono::steady_clock::time_point> search_deadline;
    float search_time_left();
    void prepare_recalculation(const BlockPos& here);
    enum class travel_pass { travel, returning, to_bank };
    travel_pass goto_pass = travel_pass::travel;
    std::vector<Syntropy_path::water_crossing> failed_crossings;
    struct crossing_progress {
        BlockPos from, to;
        float best_remaining;
        int quiet = 0, ticks = 0;
    };
    std::optional<crossing_progress> swim_progress;
    std::optional<Vec2<float>> resync_water_motion;
    bool tried_bank = false;
    bool watch_crossing(LocalPlayer* player, BlockSource* region);
    void leave_crossing(LocalPlayer* player, const BlockPos& from, const BlockPos& to);
    std::deque<BlockPos> walked;
    std::deque<BlockPos> recent_footsteps, exhausted_ends;
    struct failed_step { BlockPos from, to; std::array<std::string, 3> terrain; std::uint64_t until; };
    std::deque<failed_step> failed_steps;
    struct failed_cut {
        BlockPos pos;
        std::string block;
        inventory_util::stack_snapshot tool;
        int slot;
        std::uint64_t until;
    };
    std::deque<failed_cut> failed_cuts;
    std::uint64_t navigation_ticks = 0;
    std::array<int, 36> inventory_ids{};
    int inventory_slot = -1;
    std::uint64_t inventory_check = 0;
    bool check_tools(LocalPlayer* player);
    void retry_step(LocalPlayer* player);
    int pending_tool_slot = -1;
    inventory_util::stack_snapshot pending_tool{};
    int jump_delay = 0;
    int terrain_retries = 0;
    int stalled_replans = 0;
    std::optional<BlockPos> retry_origin;
    void remember_failed_cut(const BlockPos& pos);
    struct closed_branch { BlockPos entry, tip; int dx, dz; };
    std::deque<closed_branch> closed_branches;
    std::optional<std::size_t> return_index;
    bool tried_return = false;
    std::deque<BlockPos> probes;
    std::optional<BlockPos> last_obstruction;
    void remember_footing(LocalPlayer* player, BlockSource* region);
    bool plan_return(BlockSource* region, bool require_fork);
    void record_return();
    Syntropy_path::search_options go_to_options(bool allow_mining, bool avoid_closed_branches = true) const;
    bool useful_open_route(const Syntropy_path::search_result& path, const Syntropy_path::path_goal& goal) const;
    std::optional<Syntropy_path::path_search> continuation_search;
    std::optional<BlockPos> checked_frontier;
    std::size_t inspect_at = 0;
    bool path_changed_ahead(BlockSource* region);
    void extend_open_route(BlockSource* region);
    bool follow_flat_run(LocalPlayer* player, BlockSource* region);
    bool follow_flat_turn(LocalPlayer* player, BlockSource* region);
    void tick_route(LocalPlayer* player, BlockSource* region);
    bool travelling_in_water(LocalPlayer* player) const;
    mob_avoidance::mob_contacts nearby_mobs;
    int ticks_to_mob_scan = 0;
    bool evading_mob = false, mob_read_warning = false, mob_escape_blocked_warning = false;
    int mob_escape_retry_ticks = 0;
    bool handle_mobs(LocalPlayer* player, BlockSource* region, bool underwater);
    void set_swim_input(LocalPlayer* player, bool ascend);
    void steer_swim(LocalPlayer* player, float dx, float dz, float limit, bool brake, float pitch = 0.f);
    void maintain_swim(LocalPlayer* player, BlockSource* region);
    void wait_for_plan(LocalPlayer* player, BlockSource* region);
    std::optional<Syntropy_path::search_result> search_route(LocalPlayer* player, BlockSource* region,
                                                    const Syntropy_path::path_goal& goal, bool allow_mining);
    std::optional<Syntropy_path::search_result> compare_walking_route(BlockSource* region,
        const Syntropy_path::path_goal& goal, Syntropy_path::search_result route, float remaining_ms);

    Syntropy_path::search_options planning_options() const;
    void set_jump_input(LocalPlayer* player, bool pressed);
    void follow_gap(LocalPlayer* player, const BlockPos& from, const BlockPos& to);
    bool surface_before_planning(LocalPlayer* player, BlockSource* region);
    bool sprint = true;
    int search_budget_ms = 4;
    int search_node_limit = 524288;
    int retry_delay = 0;
    int failure_count = 0;
    int recovery_count = 0;
    int recovery_age = 0;
    int active_dimension = -1;
    BlockSource* active_region = nullptr;
    std::vector<BlockPos> recovery_blocks;
    std::size_t centered_index = static_cast<std::size_t>(-1);
    bool action_aim = false;
    Vec2<float> action_rotation{0.f, 0.f};
    int action_ticks = 0;
    int action_attempts = 0;
    int confirm_ticks = 0;
    int tool_slot = -1;
    int mining_item_id = 0;
    bool awaiting_tool = false;
    int tool_source_slot = -1;
    inventory_util::stack_snapshot tool_swap_source{}, tool_swap_destination{};
    bool place_active = false;
    inventory_util::hotbar_handoff place_hand;
    BlockPos place_target{0, 0, 0};
    int swap_wait = 0;
    std::atomic<int> render_state{0};
    bool allow_diagonal = true;
    bool allow_step_up = true;
    bool allow_step_down = true;
    int search_radius = 8;
    int max_nodes = 900;
    int recalc_ticks = 20;
    bool center_turns = true;
    bool safe_bedrock_turns = true;
    bool face_movement = false;
    bool analog_strafe = false;
    bool invert_strafe = false;
    int turn_pause_ticks = 2;
    int center_timeout_ticks = 20;
    float move_speed = 0.82f;
    int render_alpha = 46;
    bool rubberband_guard = true;
    int resync_pause_ticks = 10;
    int resync_retry_limit = 4;
    std::atomic<unsigned int> pending_move_corrections{0};
    Vec3<float> last_sampled_position{0.f, 0.f, 0.f};
    bool sampled_position = false;
    bool resyncing = false;
    int correction_burst = 0;
    int correction_window_ticks = 0;
    int no_progress_ticks = 0;
    int resync_elapsed_ticks = 0;
    int resync_stable_ticks = 0;
    int resync_incident_count = 0;
    int resync_incident_window_ticks = 0;

    route_state state = route_state::idle;
    int tick_counter = 0;
    std::size_t path_index = 1;
    int original_slot = -1;
    int stuck_ticks = 0;
    int centering_ticks = 0;
    float last_waypoint_distance = 9999.f;
    bool force_recalc = false;
    int pivot_pause_left = 0;

    bool movement_intent_active = false;
    float intent_world_x = 0.f;
    float intent_world_z = 0.f;
    float intent_yaw = 0.f;
    float intent_pitch = 0.f;
    float intent_magnitude = 0.f;

    BlockPos mine_target{0, 0, 0};
    std::uint8_t mine_face = 1;
    bool mine_active = false;
    Syntropy_miner miner;

    void publish_render_path();
    bool recalculate(LocalPlayer* player, BlockSource* region);
    void stop_horizontal(LocalPlayer* player);
    bool step_still_needs_break(BlockSource* region, const BlockPos& pos) const;
    bool step_still_valid(BlockSource* region, std::size_t index) const;
    bool is_direction_change(std::size_t index) const;
    bool can_smooth_waypoint_turn(LocalPlayer* player, BlockSource* region, std::size_t index) const;
    bool should_center_before_step(LocalPlayer* player, std::size_t index) const;
    bool center_on_planned_cell(LocalPlayer* player, const BlockPos& cell);
    void set_movement_intent(float world_x, float world_z, float magnitude, float pitch = 0.f);
    void clear_movement_intent();
    void reset_rubberband_tracking();
    void begin_rubberband_resync(LocalPlayer* player);
    bool tick_rubberband_guard(LocalPlayer* player);
    bool segment_body_clear(LocalPlayer* player, BlockSource* region, const Syntropy_path::path_step& step, bool dry_turn = false) const;
    bool handle_break(LocalPlayer* player, BlockSource* region, const BlockPos& pos);
    bool ensure_obsidian(LocalPlayer* player, int& out_slot);
    bool handle_place(LocalPlayer* player, BlockSource* region, const BlockPos& pos);
    void restore_slot(LocalPlayer* player);

    uint8_t face_toward_player(LocalPlayer* player, const BlockPos& pos) const;
    void render_step(const render_node& step, bool active) const;
};
