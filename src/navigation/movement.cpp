#include "syntropy_navigation.h"
#include <cmath>
#include <limits>

void Syntropy_navigation::set_path_sprinting(LocalPlayer* player, bool active) {
    if (!player) return;
    const bool shouldSprint = active && sprinting_enabled();
    sprint_intent = shouldSprint;

    if (auto* input = player->getMoveInputComponent()) {
        input->mInputState.mSprintDown = shouldSprint;
        input->mRawInputState.mSprintDown = shouldSprint;
        input->sprinting = shouldSprint;
    }
    if (player->getStatusFlag(ActorFlags::Sprinting) != shouldSprint)
        player->setSprinting(shouldSprint);
}

void Syntropy_navigation::set_jump_input(LocalPlayer* player, bool pressed) {
    if (!pressed && !jump_input_owned) return;
    if (auto* input = player ? player->getMoveInputComponent() : nullptr) {
        const bool physical = input->mRawInputState.mJumpDown || input->mRawInputState.mJumpInputCurrentlyDown;
        input->mInputState.mJumpDown = pressed || physical;
        input->mInputState.mJumpInputCurrentlyDown = pressed || physical;
        input->jumping = pressed || physical;
    }
    jump_input_owned = pressed;
}

bool Syntropy_navigation::travelling_in_water(LocalPlayer* player) const {
    return swimming_enabled() && (goto_running ? swim_contact.has_value() : player->isInWater());
}

bool Syntropy_navigation::handle_mobs(LocalPlayer* player, BlockSource* region, bool underwater) {
    // keep the last mob sample between scans so movement still checks the same danger
    constexpr int mob_scan_interval = 2;
    const bool scan = ticks_to_mob_scan == 0;
    mob_avoidance::mob_contacts previous;
    if (scan) {
        previous.swap(nearby_mobs);
        if (!mob_avoidance::sample(player, active_dimension, nearby_mobs) && !mob_read_warning) {
            Game::DisplayClientMessage("mob positions are unavailable this session");
            mob_read_warning = true;
        }
        ticks_to_mob_scan = mob_scan_interval;
    } else {
        --ticks_to_mob_scan;
    }
    // finish the jump before choosing a retreat, theres no safe turn in midair
    if (underwater || leaving_ledge || gap_phase == jump_phase::airborne ||
        (!player->onGround() && !swim_contact)) return false;
    const auto p = player->getPos();
    const Vec3<float> feet{p.x, player->aabbShape ? player->aabbShape->aabb.lower.y : p.y, p.z};
    const float here = mob_avoidance::risk(region, nearby_mobs, feet);
    const bool in_immediate_danger = here >= .85f;
    const bool still_evading = evading_mob && here > .55f;
    if (in_immediate_danger || still_evading) {
        if (evading_mob && !force_recalc && path_index<current_path.steps.size()) {
            const auto dest = mob_avoidance::centre(current_path.steps[path_index].feet);
            const float next = mob_avoidance::risk(region, nearby_mobs, dest);
            if (next <= here+.015f && !mob_avoidance::unsafe_step(here, next)) return false;
        }
        if (mob_escape_retry_ticks && !current_path.found) {
            --mob_escape_retry_ticks;
            stop_horizontal(player);
            state = route_state::waiting;
            return true;
        }
        auto away = Syntropy_path::retreat_from_mobs(region, Syntropy_path::player_node(player, region, swimming_enabled()),
            current_goal, go_to_options(false));
        if (away.found) {
            if (!evading_mob) Game::DisplayClientMessage("mob too close, looking for room");
            reset_action(player);
            route_search.reset();
            walking_search.reset();
            mining_candidate.reset();
            continuation_search.reset();
            checked_frontier.reset();
            return_index.reset();
            goto_pass = travel_pass::travel;
            evading_mob = true;
            mob_escape_retry_ticks = 0;
            mob_escape_blocked_warning = false;
            route_decision = "retreating from nearby mobs";
            current_path = std::move(away);
            path_index = 1;
            force_recalc = false;
            centered_index = static_cast<std::size_t>(-1);
            inspect_at = 0;
            gap_phase = jump_phase::align;
            stuck_ticks = pivot_pause_left = centering_ticks = retry_delay = 0;
            last_waypoint_distance = 9999.f;
            state = route_state::moving;
            publish_render_path();
            return false;
        }
        if (in_immediate_danger) {
            // no safe step rn isnt a failed destination, keep checking for an opening
            if (!mob_escape_blocked_warning) {
                Game::DisplayClientMessage("mob escape blocked, retrying when theres room");
                mob_escape_blocked_warning = true;
            }
            stop_horizontal(player);
            reset_action(player);
            if (current_path.found) {
                current_path.clear();
                publish_render_path();
            }
            evading_mob = true;
            mob_escape_retry_ticks = 2;
            route_decision = "mob escape blocked, waiting for an opening";
            force_recalc = false;
            retry_delay = 0;
            state = route_state::waiting;
            return true;
        }
    }
    bool replan = evading_mob;
    evading_mob = false;
    mob_escape_retry_ticks = 0;
    mob_escape_blocked_warning = false;
    if (scan && !nearby_mobs.empty() && path_index<current_path.steps.size()) {
        float before = here;
        const auto end = std::min(current_path.steps.size(), path_index+16);
        for (auto i = path_index; i<end && !replan; ++i) {
            const auto& step = current_path.steps[i];
            const auto point = mob_avoidance::centre(step.feet);
            const float risk = mob_avoidance::risk(region, nearby_mobs, point);
            replan = mob_avoidance::unsafe_step(before, risk) || (!step.to_break.empty() && std::max(risk, before) >= .6f) ||
                (risk > .55f && risk>mob_avoidance::risk(region, previous, point)+.20f);
            before = risk;
        }
    }
    const bool cleared = scan && !previous.empty() && nearby_mobs.empty() && current_path.blocked_by_mob;
    if (replan || cleared || (scan && (route_search || walking_search) && previous.empty() != nearby_mobs.empty())) {
        reset_action(player);
        current_path.clear();
        force_recalc = true;
        retry_delay = 0;
        route_search.reset();
        walking_search.reset();
        mining_candidate.reset();
        continuation_search.reset();
        checked_frontier.reset();
        inspect_at = 0;
        publish_render_path();
    }
    return false;
}

bool Syntropy_navigation::watch_crossing(LocalPlayer* player, BlockSource* region) {
    if (!goto_running || !current_path.found || path_index == 0 || path_index >= current_path.steps.size() ||
        state != route_state::moving || mine_active || place_active) { swim_progress.reset(); return false; }
    const auto from = current_path.steps[path_index-1].feet;
    const auto& step = current_path.steps[path_index];
    const auto to = step.feet;
    const int length = std::max(std::abs(from.x-to.x), std::abs(from.z-to.z));
    if (length != 1 || step.type == Syntropy_path::step_kind::swim_up || step.type == Syntropy_path::step_kind::gap_jump || step.type == Syntropy_path::step_kind::water_drop ||
        (step.type != Syntropy_path::step_kind::swim && !swim_contact)) {
        swim_progress.reset();
        return false;
    }
    const auto p = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    if (surfacing && feet<swim_target_y-1.f) return false;
    const float dx = float(to.x - from.x);
    const float dz = float(to.z - from.z);
    const float span = std::hypot(dx, dz);
    const float x = p.x - from.x - .5f;
    const float z = p.z - from.z - .5f;
    const float along = (x * dx + z * dz) / span;
    const float across = std::abs(x * dz - z * dx) / span;
    if (swim_contact && step.type == Syntropy_path::step_kind::swim &&
        (across > 1.05f || along>span+.75f) && Syntropy_path::surface_water(region, *swim_contact)) {
        // drifting into another lane doesnt rule out a crossing from the original entry
        current_path.clear();
        swim_progress.reset();
        force_recalc = true;
        retry_delay = 0;
        state = route_state::planning;
        wait_for_plan(player, region);
        publish_render_path();
        return true;
    }
    float remaining = std::max(0.f, span-along);
    if (step.type != Syntropy_path::step_kind::swim)
        remaining += std::clamp(Syntropy_path::standing_y(region, to)-feet, 0.f, 1.5f);
    if (!swim_progress || swim_progress->from != from || swim_progress->to != to)
        swim_progress = crossing_progress{from, to, remaining};
    auto& progress = *swim_progress;
    // bobbing in place isnt progress, measure the distance left to the bank
    if (progress.best_remaining - remaining >= .055f) {
        progress.best_remaining = remaining;
        progress.quiet = 0;
    }
    else ++progress.quiet;
    constexpr int max_crossing_ticks = 100;
    constexpr int max_stalled_ticks = 20;
    if (++progress.ticks < max_crossing_ticks && progress.quiet < max_stalled_ticks) return false;
    leave_crossing(player, from, to);
    return true;
}

void Syntropy_navigation::leave_crossing(LocalPlayer* player, const BlockPos& from, const BlockPos& to) {
    const int dx = to.x-from.x, dz = to.z-from.z;
    const bool entry = active_region && !Syntropy_path::is_water(active_region->getBlock(from));
    const auto same = [&](const auto& c) {return c.to == to && c.dx == dx && c.dz == dz;};
    const bool repeated_entry = entry && std::any_of(failed_crossings.begin(), failed_crossings.end(), same);
    std::erase_if(failed_crossings, same);
    // keep just the recent blocked crossings for the next search
    if (failed_crossings.size() == 48) failed_crossings.erase(failed_crossings.begin());
    failed_crossings.push_back({to, dx, dz, repeated_entry, navigation_ticks+160});
    route_decision = "water crossing stalled, avoiding this direction";
    if (!last_water_warning || navigation_ticks-last_water_warning >= 100) {
        Game::DisplayClientMessage("water crossing blocked, looking for another way");
        last_water_warning = navigation_ticks;
    }
    stop_horizontal(player);
    reset_action(player);
    current_path.clear();
    route_search.reset();
    walking_search.reset();
    mining_candidate.reset();
    continuation_search.reset();
    checked_frontier.reset();
    swim_progress.reset();
    return_index.reset();
    tried_bank = false;
    goto_pass = travel_pass::travel;
    retry_delay = 0;
    force_recalc = false;
    state = route_state::planning;
    retry_step(player);
    publish_render_path();
}

void Syntropy_navigation::set_swim_input(LocalPlayer* player, bool ascend) {
    if (!ascend && !swim_input_owned) return;
    if (auto* input = player ? player->getMoveInputComponent() : nullptr) {
        const bool raw = input->mRawInputState.mAscend;
        input->mInputState.mAscend = ascend || raw;
        input->mWantUp = ascend || raw || input->mRawInputState.mJumpDown || input->mRawInputState.mJumpInputCurrentlyDown;
    }
    set_jump_input(player, ascend);
    swim_input_owned = ascend;
}

void Syntropy_navigation::wait_for_plan(LocalPlayer* player, BlockSource* region) {
    if (goto_running && swim_contact && player->stateVector) {
        const auto p = player->getPos();
        const auto wet = *swim_contact;
        const auto v = water_travel;
        bool safe = std::hypot(v.x, v.y) <= .4f && Syntropy_path::surface_water(region, wet);
        for (float x : {-.30f, .30f}) for (float z : {-.30f, .30f}) {
            if (!safe) break;
            const BlockPos next{int(std::floor(p.x+x+2.f*v.x)), wet.y, int(std::floor(p.z+z+2.f*v.y))};
            safe = Syntropy_path::surface_water(region, next) && std::none_of(failed_crossings.begin(), failed_crossings.end(),
                [&](const auto& crossing) {
                    return crossing.blocks(wet, next);
                });
        }
        if (safe) {
            const auto v0 = player->stateVector->velocity;
            coasting_in_water = std::hypot(v0.x, v0.z) > .02f;
            clear_movement_intent();
            set_path_sprinting(player, false);
            return;
        }
        if (Syntropy_path::surface_water(region, wet)) {
            steer_swim(player, wet.x+.5f-p.x, wet.z+.5f-p.z, .12f*std::clamp(external_request.speed, .25f, 1.25f), true);
            return;
        }
    }
    stop_horizontal(player);
}

void Syntropy_navigation::steer_swim(LocalPlayer* player, float dx, float dz, float limit, bool brake, float pitch) {
    const float distance = std::hypot(dx, dz);
    const float ux = distance > .001f ? dx/distance : 0.f, uz = distance > .001f ? dz/distance : 0.f;
    float vx = -water_drift.x, vz = -water_drift.y;
    if (distance > .001f) {
        // cancel the sideways current before spending the rest of the input on forward motion
        const float side_limit = brake ? limit : limit*.94f;
        const float cross = std::clamp(water_drift.x*uz-water_drift.y*ux, -side_limit, side_limit);
        const float available = std::sqrt(std::max(0.f, limit*limit-cross*cross));
        const float flow = water_drift.x*ux+water_drift.y*uz;
        const float forward = brake ? std::clamp(distance*.55f-flow, -available, available) : available;
        vx = ux*forward-uz*cross;
        vz = uz*forward+ux*cross;
    }
    const float length = std::hypot(vx, vz);
    const float scale = length>limit ? limit/length : 1.f;
    set_path_sprinting(player, false);
    set_movement_intent(vx, vz, std::min(length, limit)/.216f, pitch);
    player->lerpMotion({vx*scale, player->stateVector->velocity.y, vz*scale});
}

void Syntropy_navigation::maintain_swim(LocalPlayer* player, BlockSource* region) {
    float target = swim_target_y;
    const auto p = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    if (!surfacing && path_index<current_path.steps.size()) {
        const auto& next = current_path.steps[path_index];
        // keep rising until both feet clear the bank
        if (next.type != Syntropy_path::step_kind::swim && next.type != Syntropy_path::step_kind::swim_up &&
            std::hypot(p.x-next.feet.x-.5f, p.z-next.feet.z-.5f) < 1.35f)
            target = std::max(target, std::min(target+1.f, Syntropy_path::standing_y(region, next.feet)+.09f));
    }
    const auto velocity = player->stateVector->velocity;
    const float error = target-feet;
    const float predicted = error-1.5f*velocity.y;
    const bool ascend = error > .06f || (error>-.08f && predicted>(swim_input_owned ? .008f : .04f));
    set_swim_input(player, ascend);
    // Bedrock can consume jump input between the local tick and water physics
    // keep natural lift and sideways velocity when correcting a sink
    if (ascend) {
        const float lift = std::clamp(error*.40f+.024f, 0.f, .13f);
        if (velocity.y<lift) player->stateVector->velocity.y = lift;
    }
}

bool Syntropy_navigation::surface_before_planning(LocalPlayer* player, BlockSource* region) {
    const auto wet = *swim_contact;
    const auto p = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    const auto column = [&](BlockPos cell)->std::optional<float> {
        // check the next section of deep water again next tick
        for (int i = 0; i < 24; ++i) {
            const auto next = cell.add(0, 1, 0);
            if (!Syntropy_path::is_water(region->getBlock(next))) {
                if (Syntropy_path::surface_water(region, cell)) return cell.y+Syntropy_path::swim_feet_offset;
                return {};
            }
            cell = next;
        }
        return float(cell.y);
    };
    const auto surface = column(wet);
    swim_target_y = surface.value_or(feet-.1f);
    if (surface && feet >= *surface-.48f) return false;
    const bool climbing = path_index > 0 && path_index<current_path.steps.size() &&
        current_path.steps[path_index].type == Syntropy_path::step_kind::swim_up;
    if (climbing && (!surface || submerged_ticks > 150 || swim_stall_ticks >= 28)) {
        const auto from = current_path.steps[path_index-1].feet, top = current_path.steps[path_index].feet;
        leave_crossing(player, from, top);
    }

    const auto clear_swim = [&](float from_x, float from_z, float target_x, float target_z) {
        const float dx = target_x-from_x, dz = target_z-from_z;
        const int samples = std::max(1, int(std::ceil(std::hypot(dx, dz)*4.f)));
        for (int i = 1; i <= samples; ++i) {
            const float x = from_x+dx*i/samples, z = from_z+dz*i/samples;
            for (int bx = int(std::floor(x-.299f)); bx <= int(std::floor(x+.299f)); ++bx)
                for (int bz = int(std::floor(z-.299f)); bz <= int(std::floor(z+.299f)); ++bz)
                    for (int y = int(std::floor(feet+.002f)); y<feet+1.798f; ++y)
                        if (!Syntropy_path::clear_span(region, {bx, y, bz}, feet, feet+1.8f, true)) return false;
        }
        return true;
    };

    const auto can_move_to = [&](float x, float z) {return clear_swim(p.x, p.z, x, z);};
    std::optional<BlockPos> steer;
    if (!surface) {
        // air under a roof can be just around the corner
        static constexpr int directions[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        if (!swim_exit && swim_stall_ticks > 4 && navigation_ticks%4 && !mine_active) {
            stop_horizontal(player);
            swim_target_y = feet;
            ++swim_stall_ticks;
            return true;
        }
        if (swim_exit && std::hypot(swim_exit->x+.5f-p.x, swim_exit->z+.5f-p.z) > .09f &&
            can_move_to(swim_exit->x+.5f, swim_exit->z+.5f)) steer = swim_exit;
        constexpr int radius = 10, width = 2*radius+1;
        std::array<bool, width*width> seen{};
        seen[radius*width+radius] = true;
        struct Visit { BlockPos pos, first; };
        std::vector<Visit> queue{{wet, wet}};
        for (std::size_t i = 0; !steer && i<queue.size() && i < 160; ++i) {
            const auto [cell, first] = queue[i];
            const auto x = i == 0 ? p.x : cell.x+.5f, z = i == 0 ? p.z : cell.z+.5f;
            for (const auto& d:directions) {
                const auto side = cell.add(d[0], 0, d[1]);
                const int dx = side.x-wet.x, dz = side.z-wet.z;
                if (std::abs(dx)>radius || std::abs(dz)>radius) continue;
                const auto index = (dz+radius)*width+(dx+radius);
                if (seen[index] || !Syntropy_path::is_water(region->getBlock(side)) ||
                    !clear_swim(x, z, side.x+.5f, side.z+.5f)) continue;
                seen[index] = true;
                const auto next = i == 0 ? side : first;
                if (column(side)) {
                    steer = next;
                    break;
                }
                queue.push_back({side, next});
            }
        }
        if (steer) swim_target_y = feet+.025f; // hold depth under the roof
        else if (breaking_enabled() && swim_stall_ticks < 60 && submerged_ticks < 100) {
            auto roof = wet.add(0, 1, 0);
            while (roof.y<wet.y+4 && Syntropy_path::is_water(region->getBlock(roof))) ++roof.y;
            auto* block = region->getBlock(roof);
            if (Syntropy_path::isSolid(block) && Syntropy_path::is_air_like(region->getBlock(roof.add(0, 1, 0))) &&
                Syntropy_path::is_air_like(region->getBlock(roof.add(0, 2, 0))) &&
                Syntropy_path::can_safely_break(region, roof, false, wet) &&
                Syntropy_path::mining_face(region, player->getEyePos(), roof, 4.25f)) {
                const auto tool = pending_tool_slot < 0 ? inventory_util::preferred_mining_tool(block)
                    : inventory_util::best_mining_tool(block, 9);
                // budget for both submersion and floating before trying a roof cut
                const float ticks = tool.ticks*(player->onGround() ? 5.f : 25.f)+(tool.slot >= 9 ? 10.f : 6.f);
                if (tool.slot >= 0 && (tool.suited || tool.speed > 1.f) && ticks+submerged_ticks < 120.f) {
                    ++swim_stall_ticks;
                    surfacing = true;
                    swim_exit.reset();
                    swim_target_y = feet;
                    stop_horizontal(player);
                    handle_break(player, region, roof);
                    return true;
                }
            }
        }
    } else {
        // the center can clear the roof before the back of the body does
        // finish moving sideways before rising
        if (swim_exit && std::hypot(swim_exit->x+.5f-p.x, swim_exit->z+.5f-p.z) > .09f &&
            std::hypot(swim_exit->x+.5f-p.x, swim_exit->z+.5f-p.z) < 3.8f &&
            can_move_to(swim_exit->x+.5f, swim_exit->z+.5f)) {
            steer = swim_exit;
        } else if (path_index<current_path.steps.size()) {
            const auto next = current_path.steps[path_index].feet;
            if (std::hypot(next.x+.5f-p.x, next.z+.5f-p.z) < 1.65f && can_move_to(next.x+.5f, next.z+.5f))
                steer = next;
        }
        if (!steer && std::hypot(wet.x+.5f-p.x, wet.z+.5f-p.z) > .12f && can_move_to(wet.x+.5f, wet.z+.5f))
            steer = wet;
    }
    float dx = 0.f, dz = 0.f, dist = 0.f;
    if (steer) {
        // clear the lower doorway before lifting into its ceiling
        if (climbing && surface && (std::abs(p.x-wet.x-.5f) > .19f || std::abs(p.z-wet.z-.5f) > .19f))
            swim_target_y = feet+.025f;
        dx = steer->x+.5f-p.x;
        dz = steer->z+.5f-p.z;
        dist = std::hypot(dx, dz);
    }
    const bool same_exit = steer && swim_exit && swim_exit->x == steer->x && swim_exit->z == steer->z;
    const bool lateral_progress = same_exit && best_exit_distance-dist > .12f;
    if (steer && !same_exit) best_exit_distance = dist;
    if (!surfacing || feet>best_swim_height+.12f || lateral_progress || (steer && !same_exit)) {
        swim_stall_ticks = 0;
        if (!surfacing || feet>best_swim_height+.12f) best_swim_height = feet;
        if (lateral_progress) best_exit_distance = dist;
    } else if (++swim_stall_ticks >= 100) {
        route_decision = "no clear surface, checking nearby air";
        if (!last_water_warning || navigation_ticks-last_water_warning >= 100) {
            Game::DisplayClientMessage("cant reach air here, checking nearby water");
            last_water_warning = navigation_ticks;
        }
        if (swim_stall_ticks >= 220) {
            finish_go_to(player, false);
            return true;
        }
    }
    swim_exit = steer;
    surfacing = true;
    if (mine_active || place_active) reset_action(player);
    steer_swim(player, dx, dz, .095f, true);
    state = route_state::moving;
    return true;
}

void Syntropy_navigation::follow_water_climb(LocalPlayer* player, BlockSource* region) {
    const auto from = current_path.steps[path_index-1].feet;
    const auto& step = current_path.steps[path_index];
    const auto top = step.feet;
    const auto p = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    const float dx = top.x+.5f-p.x, dz = top.z+.5f-p.z;
    const float distance = std::hypot(dx, dz);
    const float height = top.y+Syntropy_path::swim_feet_offset;
    if (swim_contact && distance < .20f && std::abs(feet-height) <= .48f) {
        ++path_index;
        advance_render_position(path_index);
        stuck_ticks = centering_ticks = 0;
        last_waypoint_distance = 9999.f;
        swim_target_y = height;
        force_recalc = path_index >= current_path.steps.size();
        stop_horizontal(player);
        return;
    }
    // surface_before_planning owns the vertical part once the body enters the column
    const bool at_surface = swim_contact && std::abs(feet-height) <= .48f;
    if (distance > 1.6f || (!at_surface && std::abs(feet-from.y) > 1.f) || !segment_body_clear(player, region, step)) {
        leave_crossing(player, from, top);
        return;
    }
    const float remaining = distance+std::max(0.f, height-feet);
    if (remaining < last_waypoint_distance-.025f) {
        last_waypoint_distance = remaining;
        stuck_ticks = 0;
    } else if (++stuck_ticks > 24) {
        leave_crossing(player, from, top);
        return;
    }
    set_jump_input(player, false);
    steer_swim(player, dx, dz, .12f*std::clamp(external_request.speed, .25f, 1.25f), true);
    state = route_state::moving;
}

void Syntropy_navigation::follow_gap(LocalPlayer* player, const BlockPos& from, const BlockPos& to) {
    const float length = float(std::abs(to.x-from.x)+std::abs(to.z-from.z));
    const float ux = (to.x-from.x)/length, uz = (to.z-from.z)/length;
    const auto pos = player->getPos();
    const float foot = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    const float along = (pos.x-(from.x+.5f))*ux+(pos.z-(from.z+.5f))*uz;
    const float side = std::abs((pos.x-(from.x+.5f))*uz-(pos.z-(from.z+.5f))*ux);
    auto drive = [&](float x, float z, float speed) {
        const float dx = x-pos.x, dz = z-pos.z, distance = std::hypot(dx, dz);
        const float motion = std::min(speed, distance*.75f);
        if (distance <= .002f) {
            clear_movement_intent();
            player->lerpMotion({0.f, player->stateVector->velocity.y, 0.f});
            return;
        }
        set_movement_intent(dx/distance, dz/distance, motion/.216f);
        player->lerpMotion({dx*motion/distance, player->stateVector->velocity.y, dz*motion/distance});
    };
    state = route_state::moving;
    if (++gap_ticks > 48 || side > .64f || foot<from.y-.4f || along>length+.65f) {
        recover(player, to);
        return;
    }
    const float takeoff_x = from.x+.5f+ux*.26f, takeoff_z = from.z+.5f+uz*.26f;
    if (gap_phase == jump_phase::align) {
        if (!player->onGround() || along > .44f) {
            recover(player, to);
            return;
        }
        set_path_sprinting(player, sprinting_enabled());
        if (std::hypot(takeoff_x-pos.x, takeoff_z-pos.z) > .085f) {
            drive(takeoff_x, takeoff_z, .16f);
            return;
        }
        gap_phase = jump_phase::await_lift;
        gap_ticks = 0;
        set_jump_input(player, true);
        player->jumpFromGround();
    }
    if (gap_phase == jump_phase::await_lift) {
        if (player->onGround()) {
            if (gap_ticks > 7) {
                recover(player, to);
                return;
            }
            set_jump_input(player, true);
            // use the rest of the launch block while the jump is queued
            drive(from.x+.5f+ux*.40f, from.z+.5f+uz*.40f, .12f);
            return;
        }
        gap_phase = jump_phase::airborne;
        gap_ticks = 0;
        set_jump_input(player, false);
    }
    if (player->onGround()) {
        if (along<length-.80f || std::abs(foot-to.y) > .18f) {
            recover(player, to);
            return;
        }
        if (std::hypot(to.x+.5f-pos.x, to.z+.5f-pos.z) < .17f) {
            ++path_index;
            advance_render_position(path_index);
            stop_horizontal(player);
            centered_index = static_cast<std::size_t>(-1);
            centering_ticks = stuck_ticks = pivot_pause_left = 0;
            last_waypoint_distance = 9999.f;
            force_recalc = path_index >= current_path.steps.size();
            return;
        }
    }
    const float speed = .24f*std::clamp(external_request.speed, .25f, 1.25f)*(sprinting_enabled() ? 1.30f : 1.f);
    drive(to.x+.5f, to.z+.5f, speed);
}

void Syntropy_navigation::follow_water_drop(LocalPlayer* player, const BlockPos& from, const BlockPos& pool) {
    const auto p = player->getPos();
    const float ux = (pool.x-from.x)*.5f, uz = (pool.z-from.z)*.5f;
    const float offset_x = p.x-from.x-.5f, offset_z = p.z-from.z-.5f;
    const float across = offset_x*uz-offset_z*ux;
    const float along = offset_x*ux+offset_z*uz;
    if (player->onGround() && (leaving_ledge || ++drop_ticks > 45 || along<-.8f || std::abs(across) > .65f)) {
        leaving_ledge = false;
        drop_ticks = 0;
        recover(player, pool);
        return;
    }
    if (!player->onGround()) leaving_ledge = true;
    // leave the edge straight and let Bedrock handle the fall and splash
    const bool align = !leaving_ledge && std::abs(across) > .08f;
    const float x = align ? from.x+.5f : pool.x+.5f;
    const float z = align ? from.z+.5f : pool.z+.5f;
    const float dx = x-p.x, dz = z-p.z, distance = std::hypot(dx, dz);
    const float speed = std::min(.19f, distance*.65f);
    const float scale = distance > .001f ? speed/distance : 0.f;
    set_jump_input(player, false);
    set_path_sprinting(player, false);
    if (distance > .01f) set_movement_intent(dx, dz, speed/.216f, 50.f);
    else set_movement_intent(ux, uz, 0.f, 65.f);
    player->lerpMotion({dx*scale, player->stateVector->velocity.y, dz*scale});
    state = route_state::moving;
}

bool Syntropy_navigation::follow_flat_turn(LocalPlayer* player, BlockSource* region) {
    const auto& steps = current_path.steps;
    const auto plain = [](const auto& s) {
        return (s.type == Syntropy_path::step_kind::walk || s.type == Syntropy_path::step_kind::diagonal) &&
            s.to_break.empty() && !s.has_place;
    };
    if (path_index+1 >= steps.size() || !is_direction_change(path_index+1) ||
        !plain(steps[path_index]) || !plain(steps[path_index+1])) return false;
    const auto a = steps[path_index-1].feet, b = steps[path_index].feet, c = steps[path_index+1].feet;
    if (a.y != b.y || b.y != c.y) return false;
    const float ax = float(b.x-a.x), az = float(b.z-a.z), bx = float(c.x-b.x), bz = float(c.z-b.z);
    if (ax*bx+az*bz < 0.f) return false;
    const auto p = player->getPos();
    const float x = p.x-b.x-.5f, z = p.z-b.z-.5f;
    if (std::hypot(x, z) > 1.25f || !step_still_valid(region, path_index+1)) return false;
    const bool can_turn = segment_body_clear(player, region, steps[path_index+1], true);
    if (!can_turn && !segment_body_clear(player, region, steps[path_index], true)) return false;
    const auto target = can_turn ? c : b;
    const float dx = target.x+.5f-p.x, dz = target.z+.5f-p.z;
    const float distance = std::hypot(dx, dz);
    if (distance < .015f) return false;
    // crossing the bisector counts as a turn even when the player cuts the corner
    const float in = std::hypot(ax, az), out = std::hypot(bx, bz);
    const float along = x*(ax/in+bx/out)+z*(az/in+bz/out);
    if (can_turn && along >= -.02f) {
        ++path_index;
        advance_render_position(path_index);
        centered_index = path_index;
        stuck_ticks = centering_ticks = pivot_pause_left = 0;
        last_waypoint_distance = 9999.f;
    } else {
        if (last_waypoint_distance+along < .002f) ++stuck_ticks;
        else {
            stuck_ticks = 0;
            last_waypoint_distance = -along;
        }
        if (stuck_ticks > 35) {
            recover(player, b);
            return true;
        }
    }
    const bool run = sprinting_enabled();
    const float speed = std::min(.24f*std::clamp(external_request.speed, .25f, 1.25f)*(run ? 1.30f : 1.f), distance);
    set_jump_input(player, false);
    set_path_sprinting(player, run);
    set_movement_intent(dx, dz, speed/.216f);
    player->lerpMotion({dx/distance*speed, player->stateVector->velocity.y, dz/distance*speed});
    state = route_state::moving;
    return true;
}

bool Syntropy_navigation::follow_flat_run(LocalPlayer* player, BlockSource* region) {
    using Type = Syntropy_path::step_kind;
    if (!player->onGround() || travelling_in_water(player) || mine_active || place_active ||
        action_aim || pivot_pause_left || path_index+1 >= current_path.steps.size()) return false;
    if (follow_flat_turn(player, region)) return true;
    const auto& steps = current_path.steps;
    const auto from = steps[path_index-1].feet;
    const auto first = steps[path_index].feet;
    const int dx = first.x-from.x, dz = first.z-from.z;
    const auto plain = [](const auto& step) { return step.type == Type::walk || step.type == Type::diagonal; };
    if (!plain(steps[path_index]) || from.y != first.y) return false;
    const auto p = player->getPos();
    const float height = player->aabbShape ? player->aabbShape->aabb.lower.y : float(Syntropy_path::player_feet_y(player));
    const float length = std::hypot(float(dx), float(dz));
    if (length < .99f || std::abs(height-Syntropy_path::standing_y(region, first)) > .10f) return false;
    const float ux = dx/length, uz = dz/length;
    const float x = p.x-from.x-.5f, z = p.z-from.z-.5f;
    const bool leaving_turn = path_index > 1 && is_direction_change(path_index);
    if (std::abs(x*uz-z*ux)>(leaving_turn ? .75f : .38f) || x*ux+z*uz<-.65f) return false;

    auto end = path_index;
    while (end+1<steps.size() && end-path_index < 3) {
        const auto& next = steps[end+1];
        const auto expected = steps[end].feet.add(dx, 0, dz);
        if (!plain(next) || next.feet != expected || std::abs(height-Syntropy_path::standing_y(region, expected)) > .10f ||
            !step_still_valid(region, end+1)) break;
        ++end;
    }
    if (end == path_index || !segment_body_clear(player, region, steps[end], leaving_turn)) return false;
    // look ahead for steering but fade a segment only after crossing it
    while (path_index<end) {
        const auto cell = steps[path_index].feet;
        if ((p.x-cell.x-.5f)*ux+(p.z-cell.z-.5f)*uz < -.025f) break;
        ++path_index;
        advance_render_position(path_index);
        centered_index = static_cast<std::size_t>(-1);
        centering_ticks = stuck_ticks = 0;
        last_waypoint_distance = 9999.f;
    }
    const auto target = steps[end].feet;
    const float tx = target.x+.5f-p.x, tz = target.z+.5f-p.z;
    const float remaining = std::hypot(tx, tz);
    if (remaining < .05f || tx*ux+tz*uz <= 0.f) return false;
    const auto next = steps[path_index].feet;
    const float to_next = (next.x+.5f-p.x)*ux+(next.z+.5f-p.z)*uz;
    if (last_waypoint_distance-to_next < .003f) ++stuck_ticks;
    else {
        stuck_ticks = 0;
        last_waypoint_distance = to_next;
    }
    if (stuck_ticks > 35) {
        recover(player, next);
        return true;
    }
    const bool run = sprinting_enabled();
    const float cruise = .24f*std::clamp(external_request.speed, .25f, 1.25f)*(run ? 1.30f : 1.f);
    const float speed = std::min(cruise, remaining*.55f);
    set_jump_input(player, false);
    set_path_sprinting(player, run);
    set_movement_intent(tx, tz, speed/.216f);
    player->lerpMotion({tx/remaining*speed, player->stateVector->velocity.y, tz/remaining*speed});
    state = route_state::moving;
    return true;
}

void Syntropy_navigation::stop_horizontal(LocalPlayer* player) {
    set_swim_input(player, false);
    set_jump_input(player, false);
    gap_phase = jump_phase::align;
    gap_ticks = 0;

    clear_movement_intent();
    set_path_sprinting(player, false);
    if (player == nullptr) return;
    const float y = player->stateVector != nullptr ? player->stateVector->velocity.y : 0.f;
    player->lerpMotion(Vec3<float>(0.f, y, 0.f));
}

void Syntropy_navigation::clear_movement_intent() {
    movement_intent_active = false;
    intent_world_x = 0.f;
    intent_world_z = 0.f;
    intent_magnitude = 0.f;
}

void Syntropy_navigation::set_movement_intent(float world_x, float world_z, float magnitude, float pitch) {
    const float len = std::hypot(world_x, world_z);
    if (len <= .0001f) {
        clear_movement_intent();
        return;
    }
    intent_world_x = world_x/len;
    intent_world_z = world_z/len;
    intent_magnitude = std::clamp(magnitude, 0.f, 1.f);
    intent_yaw = std::atan2(-intent_world_x, intent_world_z)*(180.f/3.14159265358979323846f);
    intent_pitch = std::clamp(pitch, -70.f, 70.f);
    movement_intent_active = true;
}

bool Syntropy_navigation::segment_body_clear(LocalPlayer* player, BlockSource* region, const Syntropy_path::path_step& step, bool dry_turn) const {
    if (!player || !region) return false;
    const auto source = Syntropy_path::player_node(player, region, swimming_enabled());
    const int feet_y = source.y;
    const float start_y = player->aabbShape ? player->aabbShape->aabb.lower.y : float(feet_y);
    const bool climbing = step.type == Syntropy_path::step_kind::swim_up;
    const float end_y = climbing ? start_y : Syntropy_path::standing_y(region, step.feet);
    if (dry_turn && std::abs(end_y-start_y) > .10f) return false;
    const bool water_entry = step.type == Syntropy_path::step_kind::swim && Syntropy_path::is_water(region->getBlock(step.feet.add(0, -1, 0)));
    if (end_y-start_y > 1.26f || start_y-end_y>(water_entry ? Syntropy_path::max_water_entry_drop+.04f : 1.26f)) return false;
    const float sweep_bottom = std::max(start_y, end_y);
    const auto* shape = player->aabbShape;
    const float height = shape ? shape->aabb.upper.y-shape->aabb.lower.y : 1.8f;
    if (!std::isfinite(height) || height > 3.f) return false;
    const float sweep_top = sweep_bottom + std::max(1.8f, height);
    const auto p = player->getPos();
    // touching a face is fine, only the open interior counts as overlap
    constexpr double radius = 0.2999;
    const bool leaving_start = external_owner && external_request.walk_on_shulkers && path_index == 1;
    const double end_x = step.feet.x + 0.5, end_z = step.feet.z + 0.5;
    const auto leaving_shulker = [&](int bx, int bz) {
        const double left = p.x - (bx - radius), right = bx + 1.0 + radius - p.x;
        const double back = p.z - (bz - radius), front = bz + 1.0 + radius - p.z;
        const double nearest = std::min({left, right, back, front});
        if (nearest <= 0.0) return false;
        // when already inside a box, retreat through a nearest face
        return (left == nearest && end_x <= bx - radius) ||
               (right == nearest && end_x >= bx + 1.0 + radius) ||
               (back == nearest && end_z <= bz - radius) ||
               (front == nearest && end_z >= bz + 1.0 + radius);
    };
    const double length = std::hypot(end_x-p.x, end_z-p.z);
    if (!std::isfinite(length) || length > 6.5) return false;
    if (dry_turn) {
        // a corner can fall between samples, sweep the full player width along the segment
        constexpr double pad = .315;
        const auto crosses = [&](int bx, int bz) {
            double first = 0., last = 1.;
            const auto axis = [&](double from, double delta, double lo, double hi) {
                if (std::abs(delta) < 1.e-9) return from>lo && from<hi;
                double a = (lo-from)/delta, b = (hi-from)/delta;
                if (a>b) std::swap(a, b);
                first = std::max(first, a);
                last = std::min(last, b);
                return first<last;
            };
            return axis(p.x, end_x-p.x, bx-pad, bx+1.+pad) && axis(p.z, end_z-p.z, bz-pad, bz+1.+pad);
        };
        for (int bx = int(std::floor(std::min(double(p.x), end_x)-pad)); bx <= std::floor(std::max(double(p.x), end_x)+pad); ++bx)
            for (int bz = int(std::floor(std::min(double(p.z), end_z)-pad)); bz <= std::floor(std::max(double(p.z), end_z)+pad); ++bz) {
                if (!crosses(bx, bz)) continue;
                const BlockPos floor{bx, feet_y-1, bz};
                const auto shape = Syntropy_path::shape_at(region, floor, region->getBlock(floor), external_request.walk_on_shulkers);
                if (!shape.supports || std::abs(floor.y+shape.top-start_y) > .10f) return false;
                for (int y = int(std::floor(sweep_bottom+.001f)); y<sweep_top-.001f; ++y)
                    if (!Syntropy_path::clear_span(region, {bx, y, bz}, sweep_bottom, sweep_top)) return false;
            }
        if (!nearby_mobs.empty()) {
            const float start = mob_avoidance::risk(region, nearby_mobs, {p.x, start_y, p.z});
            const int samples = std::max(1, int(std::ceil(length*2.)));
            for (int i = 1; i <= samples; ++i) {
                const double t = double(i)/samples;
                const Vec3<float> feet{float(p.x+(end_x-p.x)*t), start_y, float(p.z+(end_z-p.z)*t)};
                if (mob_avoidance::unsafe_step(start, mob_avoidance::risk(region, nearby_mobs, feet))) return false;
            }
        }
        return true;
    }
    const bool surface_run = goto_running && swim_contact && step.type == Syntropy_path::step_kind::swim &&
        source.y == step.feet.y && Syntropy_path::surface_water(region, source);
    auto previous_cell = source;
    const int samples = std::max(8, int(std::ceil(length*5.)));
    for (int i = 0; i <= samples; ++i) {
        const float t = float(i)/samples;
        const double x = p.x + (end_x - p.x) * t;
        const double z = p.z + (end_z - p.z) * t;
        if (surface_run) {
            const BlockPos cell{int(std::floor(x)), source.y, int(std::floor(z))};
            if (cell != previous_cell && !Syntropy_path::surface_water(region, cell)) return false;
            previous_cell = cell;
        }
        for (int bx = static_cast<int>(std::floor(x-radius)); bx <= static_cast<int>(std::floor(x+radius)); ++bx)
            for (int bz = static_cast<int>(std::floor(z-radius)); bz <= static_cast<int>(std::floor(z+radius)); ++bz)
                for (int y = int(std::floor(sweep_bottom+.001f)); y < sweep_top-.001f; ++y) {
                    auto* block = region->getBlock(BlockPos(bx, y, bz));
                    if (Syntropy_path::clear_span(region, {bx, y, bz}, sweep_bottom, sweep_top, swimming_enabled() && (y == int(std::floor(sweep_bottom)) || (climbing && bx == step.feet.x && bz == step.feet.z)))) continue;
                    if (leaving_start && y <= feet_y+1 && leaving_shulker(bx, bz) && Syntropy_path::is_shulker(block)) continue;
                    return false;
                }

        // follow the actual support range, not just the higher endpoint or the integer node
        if (player->onGround() && std::abs(start_y-end_y) <= .601f &&
            !climbing && step.type != Syntropy_path::step_kind::swim && !travelling_in_water(player) &&
            !Syntropy_path::has_footing(region, x, z, std::min(start_y, end_y), sweep_bottom, external_request.walk_on_shulkers)) return false;
    }
    return true;
}

bool Syntropy_navigation::step_still_needs_break(BlockSource* region, const BlockPos& pos) const {
    return !region || !Syntropy_path::body_passable_at(region, pos, goto_running && swimming_enabled());
}

bool Syntropy_navigation::step_still_valid(BlockSource* region, std::size_t index) const {
    if (!region || index == 0 || index >= current_path.steps.size()) return false;
    const auto& step = current_path.steps[index];
    const auto& source = current_path.steps[index-1].feet;
    const auto feet = step.feet;
    auto floor_pos = feet.add(0, -1, 0);
    Block* floor = region->getBlock(floor_pos);
    const bool shulkers = external_request.walk_on_shulkers;
    if (goto_running && !failed_crossings.empty() && !(leaving_ledge && step.type == Syntropy_path::step_kind::water_drop)) {
        const bool wet_from = Syntropy_path::is_water(region->getBlock(source));
        const bool wet_to = Syntropy_path::is_water(region->getBlock(feet));
        if ((wet_from || wet_to) && std::any_of(failed_crossings.begin(), failed_crossings.end(), [&](const auto& c) {
            return c.blocks(source, feet, !wet_from && wet_to);
        })) return false;
    }
    if (step.type == Syntropy_path::step_kind::swim_up)
        return goto_running && swimming_enabled() && Syntropy_path::valid_water_climb(region, source, feet, nearby_mobs, active_dimension);
    if (step.type == Syntropy_path::step_kind::water_drop)
        return goto_water_drop && ((index == path_index && leaving_ledge) || Syntropy_path::valid_water_drop(region, source, feet));
    if (step.type == Syntropy_path::step_kind::gap_jump) {
        // once airborne, keep momentum even if the launch block changes
        if (index == path_index && gap_phase == jump_phase::airborne) {
            const auto landing = Syntropy_path::shape_at(region, floor_pos, floor, shulkers);
            return landing.supports && landing.top >= .999f &&
                Syntropy_path::clear_span(region, feet, float(feet.y), feet.y+1.8f) &&
                Syntropy_path::clear_span(region, feet.add(0, 1, 0), float(feet.y), feet.y+1.8f);
        }
        return Syntropy_path::gap_clear(region, source, feet, shulkers);
    }
    const bool opening_bank = goto_running && step.type == Syntropy_path::step_kind::break_traverse &&
        !step.to_break.empty() && Syntropy_path::surface_water(region, source) && Syntropy_path::is_water(region->getBlock(feet));
    const bool swimming = swimming_enabled() && (Syntropy_path::surface_water(region, feet) || opening_bank);
    if (step.type == Syntropy_path::step_kind::swim && (!swimming ||
        !Syntropy_path::safe_surface(region, feet, source.y-feet.y > 1))) return false;
    if (!swimming && !Syntropy_path::shape_at(region, floor_pos, floor, shulkers).supports &&
        !(step.has_place && !Syntropy_path::is_dangerous(floor) && Syntropy_path::is_replaceable(region, step.to_place, floor))) return false;
    const float source_y = Syntropy_path::standing_y(region, source);
    const float dest_y = swimming ? feet.y+Syntropy_path::swim_feet_offset : Syntropy_path::standing_y(region, feet);
    const float max_drop = swimming && Syntropy_path::is_water(floor) ? Syntropy_path::max_water_entry_drop : 1.01f;
    if (dest_y-source_y > 1.01f || source_y-dest_y>max_drop) return false;
    const float crest = std::max(source_y, dest_y) + (dest_y-source_y > .6f ? .20f : 0.f);
    auto clear_column = [&](const BlockPos& cell, float floor_y) {
        for (int y = cell.y; y<crest+1.8f-.001f; ++y) {
            const BlockPos pos(cell.x, y, cell.z);
            if (Syntropy_path::clear_span(region, pos, floor_y, crest+1.8f, swimming_enabled() && y == cell.y)) continue;
            if (std::find(step.to_break.begin(), step.to_break.end(), pos) == step.to_break.end() ||
                !Syntropy_path::can_safely_break(region, pos, external_request.allow_container_break,
                    goto_running && Syntropy_path::surface_water(region, source) ? std::optional<BlockPos>{source} : std::nullopt)) return false;
        }
        return true;
    };
    if (!clear_column(feet, dest_y) || (crest>source_y+.001f && !clear_column(source, source_y))) return false;
    const int dx = feet.x-source.x, dz = feet.z-source.z;
    if (std::abs(dx) == 1 && std::abs(dz) == 1 && swimming)
        return Syntropy_path::safe_swim_diagonal(region, source, feet);
    if (std::abs(dx) == 1 && std::abs(dz) == 1)
        for (const auto& pos : {BlockPos(source.x+dx, source.y, source.z), BlockPos(source.x+dx, source.y+1, source.z),
                              BlockPos(source.x, source.y, source.z+dz), BlockPos(source.x, source.y+1, source.z+dz)})
            if (!Syntropy_path::body_passable_at(region, pos)) return false;
    return true;
}

bool Syntropy_navigation::is_direction_change(std::size_t index) const {
    if (index == 0 || index >= current_path.steps.size()) return false;
    const BlockPos& source = current_path.steps[index - 1].feet;
    const BlockPos& dest = current_path.steps[index].feet;
    const int dx = dest.x - source.x;
    const int dz = dest.z - source.z;

    if (index < 2) return std::abs(dx) == 1 && std::abs(dz) == 1;

    const BlockPos& prev = current_path.steps[index - 2].feet;
    const int pdx = source.x - prev.x;
    const int pdz = source.z - prev.z;

    return pdx != dx || pdz != dz;
}

bool Syntropy_navigation::can_smooth_waypoint_turn(LocalPlayer* player, BlockSource* region, std::size_t index) const {
    if (!external_owner || !external_request.smooth_waypoint_execution || !player || !region) return false;
    if (index < 2 || index >= current_path.steps.size() || !is_direction_change(index)) return false;

    const auto& prev_step = current_path.steps[index - 1];
    const auto& step = current_path.steps[index];
    const BlockPos& prev = current_path.steps[index - 2].feet;
    const BlockPos& source = prev_step.feet;
    const BlockPos& dest = step.feet;

    if (prev.y != source.y || source.y != dest.y) return false;
    if (!prev_step.to_break.empty() || prev_step.has_place || !step.to_break.empty() || step.has_place) return false;
    using Type = Syntropy_path::step_kind;
    const bool flat_turn = goto_running && player->onGround() && !swim_contact &&
        (prev_step.type == Type::walk || prev_step.type == Type::diagonal) && (step.type == Type::walk || step.type == Type::diagonal);
    if (!step_still_valid(region, index) || !segment_body_clear(player, region, step, flat_turn)) return false;

    const float ax = static_cast<float>(source.x - prev.x);
    const float az = static_cast<float>(source.z - prev.z);
    const float bx = static_cast<float>(dest.x - source.x);
    const float bz = static_cast<float>(dest.z - source.z);
    const float al = std::sqrt(ax * ax + az * az);
    const float bl = std::sqrt(bx * bx + bz * bz);
    if (al < 0.5f || bl < 0.5f) return false;
    const float dot = (ax * bx + az * bz) / (al * bl);
    return flat_turn ? dot >= 0.f : dot > .50f;
}

bool Syntropy_navigation::should_center_before_step(LocalPlayer* player, std::size_t index) const {
    if (!center_turns || player == nullptr || index == 0 || index >= current_path.steps.size()) return false;
    if (!is_direction_change(index)) return false;

    const BlockPos& source = current_path.steps[index - 1].feet;
    const Vec3<float> p = player->getPos();
    const float cx = static_cast<float>(source.x) + 0.5f;
    const float cz = static_cast<float>(source.z) + 0.5f;
    const float ddx = cx - p.x;
    const float ddz = cz - p.z;

    const float tolerance = safe_bedrock_turns ? 0.14f : 0.20f;
    return (ddx * ddx + ddz * ddz) > (tolerance * tolerance);
}

bool Syntropy_navigation::center_on_planned_cell(LocalPlayer* player, const BlockPos& cell) {
    if (player == nullptr) return false;
    const Vec3<float> p = player->getPos();
    const float tx = static_cast<float>(cell.x) + 0.5f;
    const float tz = static_cast<float>(cell.z) + 0.5f;
    const float dx = tx - p.x;
    const float dz = tz - p.z;
    const float distance = std::sqrt(dx * dx + dz * dz);

    const float center_tolerance = selection_running && selection_repositioning ? 0.02f : (safe_bedrock_turns ? 0.12f : 0.18f);
    if (distance <= center_tolerance) {
        stop_horizontal(player);
        return true;
    }
    const float inv = distance > 0.0001f ? 1.f / distance : 0.f;
    if (goto_running && swim_contact) {
        steer_swim(player, dx, dz, .12f*std::clamp(external_request.speed, .25f, 1.25f), true);
        state = route_state::moving;
        return false;
    }
    const float center_max_motion = safe_bedrock_turns ? 0.075f : 0.10f;

    const float motion = std::min({ center_max_motion, distance * 0.40f, distance * 0.90f });
    const float world_x = dx * inv;
    const float world_z = dz * inv;

    set_path_sprinting(player, false);
    set_movement_intent(world_x, world_z, motion / 0.216f);
    const float y_vel = player->stateVector != nullptr ? player->stateVector->velocity.y : 0.f;
    player->lerpMotion(Vec3<float>(world_x * motion, y_vel, world_z * motion));
    state = route_state::moving;
    return false;
}
