#include "syntropy_navigation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace {
    constexpr std::size_t input_sprint_down = 4;
    constexpr std::size_t input_up = 10;
    constexpr std::size_t input_down = 11;
    constexpr std::size_t input_left = 12;
    constexpr std::size_t input_right = 13;
    constexpr std::size_t input_up_left = 14;
    constexpr std::size_t input_up_right = 15;
}

Syntropy_navigation* Syntropy_navigation::get() {
    static Syntropy_navigation service;
    return &service;
}

bool Syntropy_navigation::request_navigation(const void* owner, const navigation_request& request) {
    if (!owner || (selection_running && owner != this) || (external_owner && external_owner != owner)) return false;
    if (is_running()) stop_route();
    external_owner = owner;
    external_suspended = false;
    external_request = request;
    begin_route();
    return true;
}

bool Syntropy_navigation::suspend_navigation(const void* owner) {
    if (!owns_navigation(owner)) return false;
    if (external_suspended) return true;
    external_suspended = true;
    reset_rubberband_tracking();
    auto* player = Game::getLocalPlayer();
    stop_horizontal(player);
    reset_action(player);
    clear_movement_intent();
    current_path.clear();
    state = route_state::paused;
    publish_render_path();
    return true;
}

bool Syntropy_navigation::reserve_navigation(const void* owner, const navigation_request& request) {
    if (!owns_navigation(owner) && !request_navigation(owner, request)) return false;
    return suspend_navigation(owner);
}

bool Syntropy_navigation::update_navigation(const void* owner, const navigation_request& request) {
    if (!owns_navigation(owner)) return false;
    const auto& a = external_request.goal;
    const auto& b = request.goal;
    const bool same_goal = a.type == b.type && a.target == b.target && a.near_radius == b.near_radius &&
        a.dir_x == b.dir_x && a.dir_z == b.dir_z && a.axis_x == b.axis_x && a.axis_z == b.axis_z &&
        a.forward_distance == b.forward_distance && a.axis_penalty == b.axis_penalty;
    const bool same_policy = external_request.speed == request.speed && external_request.break_blocks == request.break_blocks &&
        external_request.place_blocks == request.place_blocks && external_request.swim == request.swim &&
        external_request.sprint == request.sprint && external_request.smooth_waypoint_execution == request.smooth_waypoint_execution &&
        external_request.background_input == request.background_input && external_request.reserved_slot == request.reserved_slot &&
        external_request.walk_on_shulkers == request.walk_on_shulkers &&
        external_request.allow_container_break == request.allow_container_break &&
        external_request.protected_break_blocks == request.protected_break_blocks &&
        external_request.protected_place_blocks == request.protected_place_blocks;
    if (!external_suspended && same_goal && same_policy) return true;
    auto* player = Game::getLocalPlayer();
    stop_horizontal(player);
    reset_action(player);
    reset_rubberband_tracking();
    external_request = request;
    external_suspended = false;
    current_goal = request.goal;
    following_prefix = false;
    route_search.reset();
    walking_search.reset();
    mining_candidate.reset();
    continuation_search.reset();
    route_to_join.reset();
    swim_join.reset();
    current_path.clear();
    evading_mob = mob_escape_blocked_warning = false;
    mob_escape_retry_ticks = 0;
    path_index = 1;
    tick_counter = 999;
    stuck_ticks = centering_ticks = retry_delay = failure_count = recovery_count = recovery_age = 0;
    recovery_blocks.clear();
    last_waypoint_distance = 9999.f;
    force_recalc = true;
    centered_index = static_cast<std::size_t>(-1);
    pivot_pause_left = 0;
    state = route_state::planning;
    publish_render_path();
    return true;
}

void Syntropy_navigation::cancel_navigation(const void* owner) {
    if (owner && external_owner == owner) stop_route();
}

Syntropy_navigation::navigation_status Syntropy_navigation::status() const {
    if (!external_owner) return navigation_status::idle;
    if (state == route_state::reached) return navigation_status::reached;
    if (state == route_state::failed) return navigation_status::failed;
    if (state == route_state::no_path || state == route_state::no_block || state == route_state::stuck) return navigation_status::blocked;
    if (state == route_state::paused) return navigation_status::paused;
    return navigation_status::running;
}

void Syntropy_navigation::clear_route_history() {
    following_prefix = false;
    failed_steps.clear();
    failed_cuts.clear();
    nearby_mobs.clear();
    evading_mob = mob_escape_blocked_warning = false;
    mob_escape_retry_ticks = ticks_to_mob_scan = 0;
    inspect_at = 0;
    failed_crossings.clear();
    swim_progress.reset();
    tried_bank = false;
    route_to_join.reset();
    swim_join.reset();
    route_search.reset();
    walking_search.reset();
    mining_candidate.reset();
    continuation_search.reset();
    checked_frontier.reset();
    walked.clear();
    closed_branches.clear();
    recent_footsteps.clear();
    exhausted_ends.clear();
    return_index.reset();
    last_obstruction.reset();
    goto_pass = travel_pass::travel;
    tried_return = false;
    probes.clear();
    leaving_ledge = false;
    drop_ticks = 0;
    swim_contact.reset();
    swim_exit.reset();
    surfacing = false;
}

void Syntropy_navigation::begin_route() {
    clear_route_history();
    last_search_stats = last_walk_stats = {};
    route_decision = "not planned";
    search_deadline.reset();
    navigation_ticks = inventory_check = last_water_warning = last_cut_warning = 0;
    inventory_slot = pending_tool_slot = -1;
    jump_delay = terrain_retries = stalled_replans = 0;
    retry_origin.reset();
    breath_recovery = submerged_ticks = 0;
    last_water_position.reset();
    water_drift = {};
    water_travel = {};
    coasting_in_water = false;
    swim_stall_ticks = 0;
    gap_phase = jump_phase::align;
    gap_ticks = 0;
    active = true;
    {
        std::lock_guard<std::mutex> lock(render_mutex);
        passed_segments.clear();
        goal_ended = -1.;
    }
    current_path.clear();
    path_index = 1;
    tick_counter = 999;
    original_slot = -1;
    mine_active = place_active = action_aim = false;
    awaiting_tool = false;
    stuck_ticks = centering_ticks = retry_delay = failure_count = recovery_count = recovery_age = 0;
    action_ticks = action_attempts = confirm_ticks = swap_wait = 0;
    recovery_blocks.clear();
    last_waypoint_distance = 9999.f;
    force_recalc = true;
    centered_index = static_cast<std::size_t>(-1);
    pivot_pause_left = 0;
    clear_movement_intent();
    reset_rubberband_tracking();
    resync_incident_window_ticks = resync_incident_count = 0;
    active_region = nullptr;
    active_dimension = -1;
    state = route_state::planning;
    current_goal = external_request.goal;
    publish_render_path();
}

void Syntropy_navigation::stop_route(LocalPlayer* player) {
    clear_route_history();
    if (selection_running) {
        selection_running = false;
        selection_status = "job canceled because Syntropy stopped";
    }
    if (moving_enabled()) stop_horizontal(player);
    reset_action(player);
    current_path.clear();
    recovery_blocks.clear();
    external_owner = nullptr;
    external_suspended = false;
    path_index = 1;
    clear_movement_intent();
    reset_rubberband_tracking();
    resync_incident_window_ticks = resync_incident_count = 0;
    active = false;
    goto_running = false;
    state = route_state::idle;
    active_dimension = -1;
    active_region = nullptr;
    publish_render_path();
}

void Syntropy_navigation::reset_rubberband_tracking() {
    pending_move_corrections.store(0, std::memory_order_release);
    sampled_position = false;
    resync_water_motion.reset();
    correction_burst = correction_window_ticks = no_progress_ticks = 0;
    resyncing = false;
    resync_elapsed_ticks = resync_stable_ticks = 0;
}

void Syntropy_navigation::begin_rubberband_resync(LocalPlayer* player) {
    stop_horizontal(player);
    route_search.reset();
    walking_search.reset();
    mining_candidate.reset();
    continuation_search.reset();
    checked_frontier.reset();
    swim_join.reset();
    route_to_join.reset();
    swim_progress.reset();
    last_water_position.reset();
    water_drift = {};
    water_travel = {};
    coasting_in_water = false;
    resync_water_motion.reset();
    reset_action(player);
    current_path.clear();
    path_index = 1;
    centered_index = static_cast<std::size_t>(-1);
    pivot_pause_left = centering_ticks = stuck_ticks = 0;
    last_waypoint_distance = 9999.f;
    force_recalc = true;
    retry_delay = 0;
    correction_window_ticks = correction_burst = no_progress_ticks = 0;
    resyncing = true;
    resync_elapsed_ticks = resync_stable_ticks = 0;
    if (resync_incident_window_ticks <= 0) resync_incident_count = 0;
    resync_incident_window_ticks = 200; // reset the retry count between correction bursts
    ++resync_incident_count;
    route_decision = "server correction, waiting for stable movement";
    state = resync_incident_count >= std::clamp(resync_retry_limit, 2, 8) ? route_state::failed : route_state::resyncing;
    if (state == route_state::failed) resyncing = false;
    publish_render_path();
}

bool Syntropy_navigation::tick_rubberband_guard(LocalPlayer* player) {
    if (!player || !rubberband_guard || !moving_enabled() || selection_running) {
        pending_move_corrections.store(0, std::memory_order_release);
        sampled_position = false;
        correction_burst = correction_window_ticks = no_progress_ticks = 0;
        resyncing = false;
        return false;
    }

    const Vec3<float> pos = player->getPos();
    const unsigned int packets = pending_move_corrections.exchange(0, std::memory_order_acq_rel);
    const float dx = sampled_position ? pos.x - last_sampled_position.x : 0.f;
    const float dz = sampled_position ? pos.z - last_sampled_position.z : 0.f;
    const float horizontal_motion = std::sqrt(dx * dx + dz * dz);
    const bool requested_move = movement_intent_active && intent_magnitude >= 0.20f && !mine_active && !place_active;

    if (resync_incident_window_ticks > 0 && --resync_incident_window_ticks == 0) resync_incident_count = 0;

    if (resyncing) {
        bool settled = horizontal_motion < .08f;
        if (swim_contact) {
            // floats lose precision far out, allow for that before calling the water motion a correction
            const float coord = std::max(std::abs(pos.x), std::abs(pos.z));
            const float spacing = std::nextafter(coord, std::numeric_limits<float>::infinity()) - coord;
            const bool steady = resync_water_motion && horizontal_motion < .40f &&
                std::hypot(dx-resync_water_motion->x, dz-resync_water_motion->y) < .055f+std::min(.12f, 2.f*spacing);
            settled = (settled || steady) && std::abs(pos.y-last_sampled_position.y) < .55f;
            if (packets) resync_water_motion.reset();
            else resync_water_motion = Vec2<float>{dx, dz};
            const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : pos.y;
            set_swim_input(player, feet<swim_contact->y+Syntropy_path::swim_feet_offset);
        } else {
            resync_water_motion.reset();
            stop_horizontal(player);
        }
        resync_stable_ticks = sampled_position && settled && !packets ? resync_stable_ticks+1 : 0;
        last_sampled_position = pos;
        sampled_position = true;
        ++resync_elapsed_ticks;
        if (resync_elapsed_ticks >= std::clamp(resync_pause_ticks, 4, 30) && resync_stable_ticks >= 4) {
            if (swim_contact && resync_water_motion) water_drift = *resync_water_motion;
            resyncing = false;
            resync_elapsed_ticks = resync_stable_ticks = 0;
            correction_burst = correction_window_ticks = no_progress_ticks = 0;
            force_recalc = true; // start the next search at the corrected position
            state = route_state::planning;
            return true;
        }
        if (resync_elapsed_ticks >= std::max(55, resync_pause_ticks + 30)) {
            resyncing = false;
            state = route_state::failed;
        } else {
            state = route_state::resyncing;
        }
        return true;
    }

    if (correction_window_ticks > 0 && --correction_window_ticks == 0) correction_burst = 0;
    if (packets > 0 && (requested_move || swim_contact)) {
        correction_window_ticks = 12;
        correction_burst = std::min(8, correction_burst + static_cast<int>(std::min(packets, 8u)));
    }

    // a teleport can cross several cells in one tick
    bool suspicious = sampled_position && requested_move && horizontal_motion > 7.0f;
    if (swim_contact && sampled_position) {
        const float vertical = std::abs(pos.y-last_sampled_position.y);
        suspicious = suspicious || horizontal_motion > 7.f || vertical > 7.f || correction_burst >= 3 ||
            (packets && (horizontal_motion > .40f || vertical > .55f));
    }
    if (sampled_position && requested_move && player->onGround() && !swim_contact && !player->isInWater()) {
        // stairs are slow too, moving against our input is a better correction signal
        const float forward_progress = dx * intent_world_x + dz * intent_world_z;
        const bool recent_correction = packets > 0 || correction_window_ticks > 0;
        const float backwards_threshold = recent_correction ? 0.30f : 0.90f;
        if (forward_progress < -backwards_threshold && horizontal_motion < 12.f) suspicious = true;

        // several corrections can arrive before the next visible position update
        if (correction_burst >= 3) suspicious = true;

        if (forward_progress < 0.015f && horizontal_motion < 0.35f) ++no_progress_ticks;
        else no_progress_ticks = 0;
        if (no_progress_ticks >= 19 && goto_running && !recent_correction && !suspicious && path_index<current_path.steps.size()) {
            // a blocked step needs a new route, keep the resync retries for server corrections
            const auto blocked = current_path.steps[path_index].feet;
            no_progress_ticks = 0;
            route_decision = "no forward movement, checking the obstruction";
            recover(player, blocked);
            return true;
        }
        if (no_progress_ticks >= (recent_correction ? 8 : 19)) suspicious = true;
    } else {
        no_progress_ticks = 0;
    }

    last_sampled_position = pos;
    sampled_position = true;
    if (suspicious) {
        begin_rubberband_resync(player);
        return true;
    }
    return false;
}

void Syntropy_navigation::on_receive_packet(Packet* packet, bool& cancel) {
    (void)cancel;
    if (rubberband_guard && packet && packet->getId() == PacketID::CorrectPlayerMovePrediction)
        pending_move_corrections.fetch_add(1, std::memory_order_relaxed);
}

void Syntropy_navigation::on_normal_tick(LocalPlayer* player) {
    if (!is_running()) return;
    ++navigation_ticks;
    if (jump_delay) --jump_delay;
    if (!failed_crossings.empty()) std::erase_if(failed_crossings, [&](const auto& c) {return navigation_ticks >= c.until;});
    while (!failed_steps.empty() && navigation_ticks >= failed_steps.front().until) failed_steps.pop_front();
    while (!failed_cuts.empty() && navigation_ticks >= failed_cuts.front().until) failed_cuts.pop_front();
    search_deadline.reset();
    struct status_publisher { Syntropy_navigation* self; ~status_publisher() {
        self->render_state.store(static_cast<int>(self->state), std::memory_order_relaxed);
    } } publisher{this};
    if (!player || !Game::clientInstance || !player->stateVector) {
        clear_movement_intent();
        state = route_state::waiting;
        return;
    }
    BlockSource* region = Game::clientInstance->getRegion();
    if (!region) {
        stop_horizontal(player);
        state = route_state::waiting;
        return;
    }
    if (!player->isAlive() && command_task_active()) {
        if (goto_running) finish_go_to(player, false);
        else finish_selection("selection stopped when the player died");
        return;
    }
    auto* dimension = player->getDimensionTypeComponent();
    if (!dimension) {
        stop_horizontal(player);
        state = route_state::waiting;
        return;
    }
    if ((active_dimension != -1 && active_dimension != dimension->type) || (active_region && active_region != region)) {
        stop_horizontal(player);
        reset_action(player);
        state = route_state::failed;
        if (goto_running) finish_go_to(player, false);
        else if (selection_running) finish_selection("selection canceled on world change");
        return;
    }
    active_dimension = dimension->type;
    active_region = region;
    if (state == route_state::failed) {
        if (goto_running) finish_go_to(player, false);
        else if (selection_running && selection_repositioning && selection_has_target) {
            stop_horizontal(player);
            reset_action(player);
            set_selection_cell(selection_target, selection::cell_state::deferred);
            selection_has_target = selection_repositioning = false;
            state = route_state::planning;
            current_path.clear();
            publish_render_path();
        } else if (selection_running) finish_selection("job incomplete, movement failed");
        else stop_horizontal(player);
        return;
    }
    if (external_owner && external_suspended) {
        clear_movement_intent();
        reset_rubberband_tracking();
        state = route_state::paused;
        return;
    }
    if (!Game::canUseMoveKeys() && !selection_running && !mine_active && !task_background_input()) {
        if (moving_enabled()) stop_horizontal(player);
        reset_rubberband_tracking();
        reset_action(player);
        state = route_state::paused;
        return;
    }
    swim_contact = goto_running && swimming_enabled() ? Syntropy_path::water_contact(player, region) : std::nullopt;
    if (swim_contact) {
        const auto p = player->getPos();
        water_travel = {};
        if (last_water_position && !resyncing && pending_move_corrections.load(std::memory_order_acquire) == 0) {
            const float dx = p.x-last_water_position->x, dz = p.z-last_water_position->y;
            const bool regular = std::hypot(dx, dz) < .55f;
            if (regular) water_travel = {dx, dz};
            if (regular && !coasting_in_water) {
                // estimate the current from the motion left over after our input
                const float requested = movement_intent_active ? intent_magnitude*.216f : 0.f;
                const float rx = dx-intent_world_x*requested, rz = dz-intent_world_z*requested;
                water_drift.x += .25f*(rx-water_drift.x);
                water_drift.y += .25f*(rz-water_drift.y);
            }
        }
        last_water_position = Vec2<float>{p.x, p.z};
    } else {
        last_water_position.reset();
        water_drift = {};
        water_travel = {};
    }
    coasting_in_water = false;
    if (state != route_state::failed && tick_rubberband_guard(player)) return;
    // the sdk has no air counter, reserve a dry interval between dives
    bool underwater = false;
    if (swim_contact) {
        const auto eye = player->getEyePos();
        underwater = std::abs(eye.x) <= 30000000.f && std::abs(eye.z) <= 30000000.f && eye.y >= -65.f &&
            eye.y <= 322.f && Syntropy_path::is_water(region->getBlock(eye.floor().CastTo<int>()));
    }
    if (underwater) {
        submerged_ticks = std::min(300, submerged_ticks+1);
        breath_recovery = 60;
    } else {
        if (breath_recovery) --breath_recovery;
        if (!breath_recovery) submerged_ticks = 0;
    }
    if (goto_running && handle_mobs(player, region, underwater)) {
        if (swim_contact) {
            swim_target_y = swim_contact->y+Syntropy_path::swim_feet_offset;
            maintain_swim(player, region);
        }
        return;
    }
    if (leaving_ledge && swim_contact && path_index<current_path.steps.size()) {
        const auto landing = current_path.steps[path_index].feet;
        if (std::abs(landing.x-swim_contact->x) <= 1 && std::abs(landing.z-swim_contact->z) <= 1 &&
            std::abs(landing.y-swim_contact->y) <= 3) {
            ++path_index;
            advance_render_position(path_index);
            leaving_ledge = false;
            drop_ticks = 0;
            force_recalc = true;
        }
    }
    if (!swim_contact) set_swim_input(player, false);
    const bool recovering_surface = swim_contact && surface_before_planning(player, region);
    if (recovering_surface) swim_progress.reset();
    else if (watch_crossing(player, region)) {
        if (goto_running && swim_contact) maintain_swim(player, region);
        return;
    }
    if (!recovering_surface) {
        if (surfacing) {
            if (current_path.found && path_index<current_path.steps.size()) {
                const auto next = current_path.steps[path_index].feet;
                const auto p = player->getPos();
                if (std::hypot(p.x-next.x-.5f, p.z-next.z-.5f) > 2.5f) force_recalc = true;
            }
            surfacing = false;
            swim_stall_ticks = 0;
            swim_exit.reset();
        }
        tick_route(player, region);
    }
    if (goto_running && swim_contact && state != route_state::failed) maintain_swim(player, region);
    else set_swim_input(player, false);
}

void Syntropy_navigation::tick_route(LocalPlayer* player, BlockSource* region) {
    if (selection_running && tick_selection(player, region)) return;
    if (!is_running()) return;
    if (!evading_mob && goal_reached(player, region)) {
        stop_horizontal(player);
        reset_action(player);
        current_path.clear();
        state = route_state::reached;
        publish_render_path();
        if (goto_running) finish_go_to(player, true);
        return;
    }
    if (goto_running) {
        if (retry_origin && (player->onGround() || swim_contact)) {
            const auto here = Syntropy_path::player_node(player, region, swimming_enabled());
            if (std::abs(here.x-retry_origin->x) > 4 || std::abs(here.z-retry_origin->z) > 4 ||
                std::abs(here.y-retry_origin->y) > 3) {
                retry_origin.reset();
                stalled_replans = 0;
            }
        }
        if (goto_pass == travel_pass::to_bank && player->onGround()) {
            auto bank = current_goal;
            bank.type = Syntropy_path::goal_kind::dry_bank;
            if (Syntropy_path::reached(bank, Syntropy_path::player_node(player, region), region, external_request.walk_on_shulkers)) {
                goto_pass = travel_pass::travel;
                tried_bank = false;
                current_path.clear();
                force_recalc = true;
            }
        }
        if (return_index && *return_index >= walked.size()) {
            return_index.reset();
            goto_pass = travel_pass::travel;
            force_recalc = true;
        }
        if (return_index && (player->onGround() || swim_contact) &&
            Syntropy_path::player_node(player, region, swimming_enabled()) == walked[*return_index]) {
            const auto& j = walked[*return_index];
            const auto p = player->getPos();
            if (std::hypot(p.x-j.x-.5f, p.z-j.z-.5f) < .30f) {
                record_return();
                current_path.clear();
                force_recalc = true;
            }
        }
        remember_footing(player, region);
    }
    if (recovery_age > 0 && --recovery_age == 0) recovery_blocks.clear();
    if (goto_running && !evading_mob && !mine_active && !place_active && !leaving_ledge &&
        gap_phase == jump_phase::align && (player->onGround() || (swim_contact && !surfacing)) && check_tools(player)) {
        force_recalc = true;
        retry_delay = failure_count = terrain_retries = 0;
        current_path.clear();
        route_decision = "tools changed, comparing routes again";
        publish_render_path();
    }
    if (retry_delay > 0 && goto_running && force_recalc && current_path.unloaded_edge &&
        path_index >= current_path.steps.size() && retry_delay%4 == 0) {
        if (Syntropy_path::chunk_has_terrain(region, *current_path.unloaded_edge, Syntropy_path::player_feet_y(player), active_dimension))
            retry_delay = 0;
    }
    if (retry_delay > 0) {
        --retry_delay;
        if (moving_enabled()) wait_for_plan(player, region);
        return;
    }
    ++tick_counter;
    if (!current_path.found || force_recalc) {
        if (force_recalc) {
            prepare_recalculation(Syntropy_path::player_node(player, region, swimming_enabled()));
        }
        force_recalc = false;
        recalculate(player, region);
    }
    if (!current_path.found) {
        if (moving_enabled()) wait_for_plan(player, region);
        return;
    }

    if (current_path.steps.size() == 1) {
        if (center_on_planned_cell(player, current_path.steps.front().feet)) {
            if (goal_reached(player, region)) state = route_state::reached;
            else recover(player, current_path.steps.front().feet);
        }
        return;
    }
    if (path_index == 0 || path_index >= current_path.steps.size()) {
        stop_horizontal(player);
        force_recalc = true;
        return;
    }
    if (goto_running && !evading_mob && !mine_active && !place_active && !leaving_ledge && gap_phase == jump_phase::align) {
        if (path_changed_ahead(region)) {
            route_decision = "terrain changed ahead";
            retry_step(player);
            current_path.clear();
            force_recalc = true;
            inspect_at = 0;
            stop_horizontal(player);
            publish_render_path();
            return;
        }
        extend_open_route(region);
        if (path_index >= current_path.steps.size()) {
            force_recalc = true;
            stop_horizontal(player);
            return;
        }
    }
    if (!step_still_valid(region, path_index)) {
        route_decision = "next step changed";
        const auto blocked = current_path.steps[path_index].feet;
        recover(player, blocked);
        return;
    }
    if (goto_running && follow_flat_run(player, region)) return;
    const auto& step = current_path.steps[path_index];
    if (step.type == Syntropy_path::step_kind::swim_up) {
        const auto from = current_path.steps[path_index-1].feet;
        if (breath_recovery && Syntropy_path::player_node(player, region, true) == from) {
            stop_horizontal(player);
            state = route_state::waiting;
            route_decision = "catching breath before the climb";
            return;
        }
        follow_water_climb(player, region);
        return;
    }
    if (step.type == Syntropy_path::step_kind::water_drop) {
        follow_water_drop(player, current_path.steps[path_index-1].feet, step.feet);
        return;
    }
    if (step.type == Syntropy_path::step_kind::gap_jump) {
        follow_gap(player, current_path.steps[path_index-1].feet, step.feet);
        return;
    }
    // losing water contact on a turn must not steer us back to the middle of the pool
    if (goto_running && swim_contact) centered_index = path_index;
    const bool turning = is_direction_change(path_index);
    const bool smooth_turn = turning && (can_smooth_waypoint_turn(player, region, path_index) ||
        (goto_running && !evading_mob && player->onGround() && !swim_contact &&
         (step.type == Syntropy_path::step_kind::walk || step.type == Syntropy_path::step_kind::diagonal) &&
         step.to_break.empty() && !step.has_place && step_still_valid(region, path_index) && segment_body_clear(player, region, step, true)));
    if (center_turns && turning && !smooth_turn && centered_index != path_index &&
        !(travelling_in_water(player))) {
        if (!segment_body_clear(player, region, current_path.steps[path_index-1])) {
            recover(player, step.feet);
            return;
        }
        if (should_center_before_step(player, path_index) && !center_on_planned_cell(player, current_path.steps[path_index-1].feet)) {
            if (++centering_ticks>std::clamp(center_timeout_ticks, 5, 60)) recover(player, step.feet);
            return;
        }
        centered_index = path_index;
        centering_ticks = 0;
        pivot_pause_left = goto_running ? 0 : std::clamp(turn_pause_ticks, 0, 5);
    } else if (smooth_turn) {
        pivot_pause_left = 0;
        centering_ticks = 0;
        centered_index = path_index;
    }
    if (pivot_pause_left > 0) {
        stop_horizontal(player);
        --pivot_pause_left;
        return;
    }
    if (goto_running) {
        const BlockPos* visible = nullptr;
        bool obstruction = false;
        for (const auto& pos:step.to_break) {
            if (!step_still_needs_break(region, pos)) continue;
            obstruction = true;
            if ((!visible || (mine_active && mine_target == pos) || (!mine_active && swim_contact && pos.y>visible->y)) &&
                Syntropy_path::mining_face(region, player->getEyePos(), pos, 4.25f)) visible = &pos;
        }
        if (obstruction) {
            stop_horizontal(player);
            if (!visible || !breaking_enabled()) {
                recover(player, step.feet);
                return;
            }
            handle_break(player, region, *visible);
            return; // check the world again after Bedrock confirms this face
        }
    } else {
        for (const auto& pos:step.to_break) {
            if (!step_still_needs_break(region, pos)) continue;
            stop_horizontal(player);
            if (!breaking_enabled()) {
                recover(player, step.feet);
                return;
            }
            if (!handle_break(player, region, pos)) return;
        }
    }
    if (step.has_place && !Syntropy_path::shape_at(region, step.to_place, region->getBlock(step.to_place)).supports) {
        stop_horizontal(player);
        if (!placing_enabled()) {
            recover(player, step.feet);
            return;
        }
        if (!handle_place(player, region, step.to_place)) return;
    }
    if (mine_active || place_active) reset_action(player);
    action_aim = false;
    restore_slot(player);
    if (!segment_body_clear(player, region, step)) {
        recover(player, step.feet);
        return;
    }
    const auto p = player->getPos();
    const float dx = step.feet.x+0.5f-p.x, dz = step.feet.z+0.5f-p.z;
    const float distance = std::sqrt(dx*dx+dz*dz);
    const float actual_y = player->aabbShape ? player->aabbShape->aabb.lower.y : static_cast<float>(Syntropy_path::player_feet_y(player));
    const float target_y = Syntropy_path::standing_y(region, step.feet);
    const float vertical = std::abs(actual_y-target_y);
    const bool next_turn = path_index+1<current_path.steps.size() && is_direction_change(path_index+1);
    const bool next_smooth_turn = next_turn && can_smooth_waypoint_turn(player, region, path_index+1);
    const float tolerance = ((turning && !smooth_turn) || (next_turn && !next_smooth_turn)) ? 0.14f : 0.22f;
    const bool swim = travelling_in_water(player);
    const bool water_node = step.type == Syntropy_path::step_kind::swim || (swim && Syntropy_path::surface_water(region, step.feet));
    const bool at_height = vertical <= .30f || (water_node && swim && vertical <= .72f);
    bool passed_in_water = false;
    if (goto_running && swim && water_node && at_height && path_index+1<current_path.steps.size()) {
        const auto from = current_path.steps[path_index-1].feet;
        const auto& next = current_path.steps[path_index+1];
        if (from.y == step.feet.y && next.type == Syntropy_path::step_kind::swim && next.feet.y == step.feet.y &&
            step.type == Syntropy_path::step_kind::swim && distance <= .62f) {
            const float x = float(step.feet.x-from.x), z = float(step.feet.z-from.z), span = std::hypot(x, z);
            passed_in_water = span > .1f && (dx*x+dz*z)/span <= .25f && std::abs(dx*z-dz*x)/span <= .42f &&
                step_still_valid(region, path_index+1) && segment_body_clear(player, region, next);
        }
    }
    if ((distance <= tolerance || passed_in_water) && at_height && (player->onGround() || swim)) {
        set_jump_input(player, false);
        ++path_index;
        advance_render_position(path_index);
        centered_index = static_cast<std::size_t>(-1);
        centering_ticks = stuck_ticks = 0;
        last_waypoint_distance = 9999.f;

        bool continuous_safe = false;
        if (path_index<current_path.steps.size()) {
            const auto& next_step = current_path.steps[path_index];
            const bool next_direction_change = is_direction_change(path_index);
            continuous_safe = next_step.feet.y == step.feet.y && next_step.to_break.empty() && !next_step.has_place &&
                step_still_valid(region, path_index) && segment_body_clear(player, region, next_step) &&
                (!next_direction_change || can_smooth_waypoint_turn(player, region, path_index));
        }
        if (goto_running && swim && path_index<current_path.steps.size()) {
            const auto& next = current_path.steps[path_index];
            if (next.type == Syntropy_path::step_kind::swim && step_still_valid(region, path_index) && segment_body_clear(player, region, next)) {
                const float sx = next.feet.x+.5f-p.x, sz = next.feet.z+.5f-p.z;
                const float length = std::hypot(sx, sz);
                if (length > .01f) {
                    steer_swim(player, sx, sz, .12f*std::clamp(external_request.speed, .25f, 1.25f),
                              path_index+1 == current_path.steps.size());
                    continuous_safe = true;
                }
            }
        }
        if (!continuous_safe) stop_horizontal(player);
        if (path_index >= current_path.steps.size()) {
            force_recalc = true;
            if (goto_running && current_path.partial && !current_path.provisional && !return_index && !evading_mob) {
                std::erase(exhausted_ends, step.feet);
                if (exhausted_ends.size() == 64) exhausted_ends.pop_front();
                exhausted_ends.push_back(step.feet);
            }
            // wait at the unloaded edge until the next chunk arrives
            if (current_path.unloaded_edge && !swim) retry_delay = 32;
        }
        state = route_state::moving;
        return;
    }
    const float remaining = distance+vertical;
    if (last_waypoint_distance-remaining < .015f) ++stuck_ticks;
    else {
        stuck_ticks = 0;
        last_waypoint_distance = remaining;
    }
    if (stuck_ticks > 35) {
        recover(player, step.feet);
        return;
    }
    // bedrock queues ground jumps, keep jump held through takeoff
    // start close enough to reach the face while still rising
    const bool step_jump = !swim && target_y>actual_y+.60f && player->onGround() && distance <= .97f;
    const bool rise_in_water = !goto_running && swim && (!water_node || actual_y<target_y+.08f);
    set_jump_input(player, step_jump || rise_in_water);
    if (step_jump && !jump_delay) {
        player->jumpFromGround();
        jump_delay = 7;
    }
    const float speed = external_request.speed;

    const bool sprint_travel = sprinting_enabled() && !swim;
    const float sprint_motion_factor = sprint_travel && !turning && !next_turn ? 1.30f : 1.0f;
    const float max_motion = (swim ? 0.12f : 0.24f)*std::clamp(speed, 0.25f, 1.25f)*sprint_motion_factor;
    if (goto_running && swim) {
        const float pitch = -std::atan2(target_y-actual_y, std::max(.5f, distance))*57.29578f;
        steer_swim(player, dx, dz, max_motion, !water_node || path_index+1 == current_path.steps.size() || next_turn, pitch);
        state = route_state::moving;
        return;
    }
    const float motion = std::min(max_motion, distance*0.55f);
    const float inv = distance > 0.0001f ? 1.f/distance : 0.f;
    set_path_sprinting(player, sprint_travel);
    const float pitch = -std::atan2(target_y-actual_y, std::max(.5f, distance))*57.29578f;
    set_movement_intent(dx*inv, dz*inv, motion/0.216f, pitch);
    // keep the natural jump and buoyancy while swimming
    player->lerpMotion(Vec3<float>(dx*inv*motion, player->stateVector->velocity.y, dz*inv*motion));
    state = route_state::moving;
}

std::optional<Vec2<float>> Syntropy_navigation::camera_target(LocalPlayer* player) const {
    if (!follows_camera() || !player || !Game::canUseMoveKeys() ||
        external_suspended || (selection_running && selection_paused) || resyncing) return {};
    if (Syntropy_miner::current() == &miner) return miner.aim();
    if (mine_active) return player->getEyePos().CalcAngle(Syntropy_path::face_point(mine_target, mine_face));
    if (action_aim) return action_rotation;
    if (surfacing && swim_contact && player->rotation)
        return Vec2<float>{movement_intent_active ? -18.f : -55.f,
                           movement_intent_active ? intent_yaw : player->rotation->presentRot.y};
    if (movement_intent_active) return Vec2<float>{intent_pitch, intent_yaw};
    return {};
}

void Syntropy_navigation::on_send_packet(Packet* packet, bool& cancel) {
    (void)cancel;
    if (!moving_enabled() || (!Game::canUseMoveKeys() && !selection_running && !mine_active && !task_background_input()) || packet == nullptr ||
        packet->getId() != PacketID::PlayerAuthInput)
        return;

    auto* auth = static_cast<PlayerAuthInputPacket*>(packet);

    if (action_aim) {
        auth->rotation = action_rotation;
        auth->headYaw = action_rotation.y;
    }

    if (!movement_intent_active || resyncing || (rubberband_guard && pending_move_corrections.load(std::memory_order_acquire) > 0)) {
        auth->mMove = Vec2<float>(0.f, 0.f);
        auth->mAnalogMoveVector = Vec2<float>(0.f, 0.f);
        auth->mInputData.set(input_sprint_down, false);
        for (std::size_t bit = input_up; bit <= input_up_right; ++bit)
            auth->mInputData.set(bit, false);
        return;
    }

    const float amount = std::clamp(intent_magnitude, 0.f, 1.f);

    auth->mInputData.set(input_sprint_down, sprint_intent);

    if (goto_running || (analog_strafe && command_task_active())) {
        constexpr float deg2_rad = 3.14159265358979323846f / 180.f;
        const float yaw = auth->rotation.y * deg2_rad;
        const float sin_yaw = std::sin(yaw);
        const float cos_yaw = std::cos(yaw);

        float forward = -intent_world_x * sin_yaw + intent_world_z * cos_yaw;
        float strafe = intent_world_x * cos_yaw + intent_world_z * sin_yaw;
        if (invert_strafe) strafe = -strafe;

        forward *= amount;
        strafe *= amount;

        auth->mMove = Vec2<float>(strafe, forward);
        auth->mAnalogMoveVector = Vec2<float>(strafe, forward);

        for (std::size_t bit = input_up; bit <= input_up_right; ++bit)
            auth->mInputData.set(bit, false);
        if (forward > 0.15f) auth->mInputData.set(input_up, true);
        if (forward < -0.15f) auth->mInputData.set(input_down, true);
        if (strafe > 0.15f) auth->mInputData.set(input_left, true);
        if (strafe < -0.15f) auth->mInputData.set(input_right, true);
        if (forward > 0.15f && strafe > 0.15f) auth->mInputData.set(input_up_left, true);
        if (forward > 0.15f && strafe < -0.15f) auth->mInputData.set(input_up_right, true);
        return;
    }

    Vec2<float> rot = auth->rotation;
    rot.y = intent_yaw;
    auth->rotation = rot;
    auth->headYaw = intent_yaw;
    auth->mMove = Vec2<float>(0.f, amount);
    auth->mAnalogMoveVector = Vec2<float>(0.f, amount);

    for (std::size_t bit = input_up; bit <= input_up_right; ++bit)
        auth->mInputData.set(bit, false);
    if (amount > 0.15f)
        auth->mInputData.set(input_up, true);
}

void Syntropy_navigation::shutdown() {
    if (is_running()) stop_route();
    std::lock_guard queue_lock(selection_command_mutex);
    selection_commands.clear();
    selection1.reset();
    selection2.reset();
    selection_world = 0;
    selection_dimension = -1;
    std::lock_guard render_lock(render_mutex);
    selection_render_box.reset();
    selection_render_target.reset();
    checkpoint.reset();
    passed_segments.clear();
    render_steps.clear();
    render_distances.clear();
    render_active.store(0, std::memory_order_relaxed);
    goal_ended = -1.;
}
