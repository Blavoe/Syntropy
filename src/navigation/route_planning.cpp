#include "syntropy_navigation.h"
#include <chrono>
#include <cmath>
#include <limits>

namespace {
    std::array<std::string, 3> terrain_at(BlockSource* region, const BlockPos& feet) {
        return {Syntropy_path::normalized_block_name(region->getBlock(feet.add(0, -1, 0))),
                Syntropy_path::normalized_block_name(region->getBlock(feet)),
                Syntropy_path::normalized_block_name(region->getBlock(feet.add(0, 1, 0)))};
    }
}

bool Syntropy_navigation::goal_reached(LocalPlayer* player, BlockSource* region) const {
    if (!player || !region) return false;
    const auto p = player->getPos();
    const auto feet = Syntropy_path::player_node(player, region, swimming_enabled());
    // work still needs the right height and a clear ray, goto only owns the xz column
    if (current_goal.type == Syntropy_path::goal_kind::work)
        return can_work_here(player, region, current_goal.target);
    if (current_goal.type == Syntropy_path::goal_kind::interact)
        return player->onGround() && Syntropy_path::can_interact(region, p, current_goal.target, current_goal.near_radius);
    const bool water_goal = goto_running && swim_contact && current_goal.type == Syntropy_path::goal_kind::coordinates &&
        Syntropy_path::surface_water(region, feet);
    if (current_goal.type == Syntropy_path::goal_kind::coordinates) {
        if (feet.x != current_goal.target.x || feet.z != current_goal.target.z || (swim_contact && !water_goal && !player->onGround())) return false;
        if (water_goal && std::abs((player->aabbShape ? player->aabbShape->aabb.lower.y : p.y)-
            (feet.y+Syntropy_path::swim_feet_offset)) > .46f) return false;
        const auto floor = feet.add(0, -1, 0);
        if (!(travelling_in_water(player)) &&
            !Syntropy_path::shape_at(region, floor, region->getBlock(floor), external_request.walk_on_shulkers).supports) return false;
        const float y = Syntropy_path::standing_y(region, feet);
        if (!Syntropy_path::clear_span(region, feet, y, y+1.8f, water_goal) ||
            !Syntropy_path::clear_span(region, feet.add(0, 1, 0), y, y+1.8f)) return false;
    } else if (!Syntropy_path::reached(current_goal, feet, region, external_owner && external_request.walk_on_shulkers)) return false;
    if (current_goal.type == Syntropy_path::goal_kind::block || current_goal.type == Syntropy_path::goal_kind::coordinates || current_goal.type == Syntropy_path::goal_kind::xz) {
        const float dx = p.x - (feet.x + 0.5f), dz = p.z - (feet.z + 0.5f);
        const float tolerance_squared = water_goal ? .36f*.36f : .06f;
        return dx*dx+dz*dz<tolerance_squared && (player->onGround() || travelling_in_water(player));
    }
    return true;
}

Syntropy_path::search_options Syntropy_navigation::planning_options() const {
    Syntropy_path::search_options options;
    options.node_limit = std::clamp(goto_running ? goto_node_limit : search_node_limit, 4096, Syntropy_path::max_search_nodes);
    options.search_radius = std::clamp(search_radius + failure_count * 2, 6, 24);
    options.vertical_range = 6;
    options.max_nodes = std::clamp(max_nodes + failure_count * 256, 500, 10000);
    options.max_search_ms = static_cast<float>(std::clamp(search_budget_ms, 1, 20));
    options.allow_diagonal = allow_diagonal;
    options.allow_step_up = allow_step_up;
    options.allow_step_down = allow_step_down;
    options.allow_break = breaking_enabled();
    options.allow_place = placing_enabled();
    options.allow_swim = swimming_enabled();
    const float speed = std::clamp(external_request.speed, .25f, 1.25f);
    options.walk_per_tick = .24f*speed*(sprinting_enabled() ? 1.30f : 1.f);
    options.swim_per_tick = .12f*speed;
    if (options.allow_break) {
        const int reserved = external_owner ? external_request.reserved_slot : -1;
        const int pending = pending_tool_slot;
        options.mining_time = [reserved, pending](Block* block) {
            return inventory_util::mining_time(block, reserved, pending < 0);
        };
    }
    if (goto_running) {
        options.prefer_walking = true;
        if (goto_parkour && allow_step_up)
            options.max_jump_gap = Syntropy_path::jumpable_gap(external_request.speed, sprinting_enabled());
    }
    options.safe_hard_obstacle_diagonals = safe_bedrock_turns;
    options.lateral_step_penalty = 0.30f;
    options.blocked_cells = recovery_blocks;
    if (external_owner) {
        // a block high on a slope needs the same terrain window as a walking route
        // sparse nodes keep the full height range from becoming a volume scan
        options.search_radius = std::max(options.search_radius, 16*std::clamp(search_chunks, 2, Syntropy_path::max_radius/16));
        options.vertical_range = Syntropy_path::max_vertical_range;
        options.max_nodes = std::max(options.max_nodes, std::clamp(4*options.search_radius*options.search_radius, 8192, 98304));
        options.dimension = active_dimension;
        options.protected_break_cells = external_request.protected_break_blocks;
        options.protected_place_cells = external_request.protected_place_blocks;
        options.walk_on_shulkers = external_request.walk_on_shulkers;
        options.allow_container_break = external_request.allow_container_break;
    }
    if (goto_running) {
        options.search_radius = std::max(options.search_radius, 14 + 2*std::min(failure_count, 4));
        options.max_nodes = std::max(options.max_nodes, 2200 + std::min(failure_count, 4)*900);
    }
    if (selection_running && external_owner == this) {
        options.constrain_break = true;
        if (selection_repositioning) options.protected_break_cells.push_back(current_goal.target);
        options.break_min = {selection_box.min.x, selection_box.min.y, selection_box.min.z};
        options.break_max = {selection_box.max.x, selection_box.max.y, selection_box.max.z};
        if (strict_layers()) options.break_min.y = options.break_max.y = current_layer_y();
        options.search_radius = std::max(options.search_radius, 16);
        options.max_nodes = std::max(options.max_nodes, 5000);
    }
    if (active_region) for (const auto& cut : failed_cuts) {
        if (navigation_ticks < cut.until && inventory_util::stack_at(cut.slot) == cut.tool &&
            Syntropy_path::normalized_block_name(active_region->getBlock(cut.pos)) == cut.block)
            options.protected_break_cells.push_back(cut.pos);
    }
    options.max_nodes = std::min(options.max_nodes, options.node_limit);
    return options;
}

Syntropy_path::search_options Syntropy_navigation::go_to_options(bool allow_mining, bool avoid_closed_branches) const {
    auto options = planning_options();
    options.allow_break = allow_mining && breaking_enabled();
    options.allow_place = false;
    options.allow_water_drop = goto_water_drop;
    options.allow_water_climb = options.allow_swim && !breath_recovery;
    // search height has nothing to do with how far a single step may fall
    options.vertical_range = Syntropy_path::max_vertical_range;
    options.search_radius = 16*goto_chunks;
    options.max_nodes = std::min(options.node_limit, std::clamp(4*options.search_radius*options.search_radius, 16384, 98304));
    if (avoid_closed_branches) {
        options.recent_footsteps = recent_footsteps;
        options.spent_frontiers.assign(exhausted_ends.begin(), exhausted_ends.end());
    }
    options.failed_crossings = failed_crossings;
    options.current_at = swim_contact;
    options.water_drift = water_drift;
    if (active_region) for (const auto& step : failed_steps) {
        if (navigation_ticks < step.until && terrain_at(active_region, step.to) == step.terrain)
            options.failed_steps.emplace_back(step.from, step.to);
    }
    options.mobs = nearby_mobs;
    options.dimension = active_dimension;
    for (const auto& branch : closed_branches) {
        options.spent_frontiers.push_back(branch.tip);
        if (allow_mining || !avoid_closed_branches) continue;
        // leave the junction open and close the branch one step past it
        for (int side = -1; side <= 1; ++side)
            options.blocked_cells.push_back(branch.entry.add(-branch.dz*side, 0, branch.dx*side));
    }
    return options;
}

bool Syntropy_navigation::useful_open_route(const Syntropy_path::search_result& path, const Syntropy_path::path_goal& goal) const {
    if (path.reached_goal) return true;
    if (path.steps.size() < 2 || goal.type != Syntropy_path::goal_kind::coordinates) return false;
    if (path.frontier) return true;
    const auto start = path.steps.front().feet, end = path.steps.back().feet;
    const int span = std::max(std::abs(end.x-start.x), std::abs(end.z-start.z));
    // the core marks verified contour exits as frontiers, even when they move away
    // ordinary partial walks still need progress so a dead end cant become a loop
    const auto xz = [&](const BlockPos& p) {
        return std::hypot(double(goal.target.x)-p.x, double(goal.target.z)-p.z);
    };
    return xz(start)-xz(end) >= 4. && path.budget_exceeded && span >= std::max(12, 4*goto_chunks);
}

float Syntropy_navigation::search_time_left() {
    const auto now = std::chrono::steady_clock::now();
    if (!search_deadline) search_deadline = now+std::chrono::milliseconds(std::clamp(search_budget_ms, 1, 20));
    return std::max(0.f, std::chrono::duration<float, std::milli>(*search_deadline-now).count());
}

void Syntropy_navigation::prepare_recalculation(const BlockPos& here) {
    const bool at_end = current_path.found && !current_path.steps.empty() &&
        path_index >= current_path.steps.size() && current_path.steps.back().feet == here;
    // reaching our own walking prefix doesnt invalidate the search that built it
    following_prefix = at_end && current_path.provisional && route_search && !return_index &&
        goto_pass == travel_pass::travel && route_search->matches(route_search->origin(), current_goal);
    if (!following_prefix) route_search.reset();
    else route_search->revalidate();
    walking_search.reset();
    mining_candidate.reset();
    swim_join.reset();
    route_to_join.reset();
    if (!following_prefix && at_end && continuation_search && continuation_search->matches(here, current_goal)) {
        continuation_search->revalidate();
        route_search.emplace(std::move(*continuation_search));
    }
    continuation_search.reset();
    checked_frontier.reset();
    if (goto_pass != travel_pass::to_bank) goto_pass = return_index ? travel_pass::returning : travel_pass::travel;
}

std::optional<Syntropy_path::search_result> Syntropy_navigation::compare_walking_route(BlockSource* region,
        const Syntropy_path::path_goal& goal, Syntropy_path::search_result route, float remaining_ms) {
    if (!mining_candidate) {
        const bool cuts = std::any_of(route.steps.begin(), route.steps.end(),
            [](const auto& step) { return !step.to_break.empty(); });
        if (!route.found || !cuts) {
            if (!route.found) route_decision = "no usable route";
            else if (route.provisional) route_decision = "walking while search continues";
            else {
                const bool water = std::any_of(route.steps.begin(), route.steps.end(), [](const auto& s) {
                    return s.type == Syntropy_path::step_kind::swim || s.type == Syntropy_path::step_kind::swim_up;
                });
                route_decision = water ? "swim route without mining" : "walking route";
            }
            return route;
        }
        mining_goal = goal;
        mining_candidate = std::move(route);
        auto options = go_to_options(false, goal.type == Syntropy_path::goal_kind::coordinates);
        // a small detour is worth avoiding another handoff and a confirmed block break
        options.cost_limit = mining_candidate->total_cost+4.f;
        const auto target = mining_candidate->reached_goal ? goal : Syntropy_path::make_block_goal(mining_candidate->steps.back().feet);
        walking_search.emplace(mining_candidate->steps.front().feet, target, options);
        last_walk_stats = {};
        route_decision = "comparing a walk before the cut";
    }
    if (remaining_ms <= 0.f) return {};
    const bool done = walking_search->advance(region, 3072, remaining_ms);
    last_walk_stats = walking_search->statistics();
    if (!done) return {};
    auto walk = walking_search->result();
    if (walk.stats.reason == Syntropy_path::search_stop::terrain_changed) {
        walking_search.reset();
        mining_candidate.reset();
        route_decision = "terrain changed during the comparison";
        return {};
    }
    if (!walk.reached_goal && walk.budget_exceeded && walking_search->extend_budget()) return {};
    auto chosen = std::move(*mining_candidate);
    if (walk.reached_goal && walk.total_cost <= chosen.total_cost+4.001f) {
        // a partial comparison must reach the same feet cell, a different frontier proves nothing
        walk.reached_goal = chosen.reached_goal;
        walk.partial = chosen.partial;
        walk.frontier = chosen.frontier;
        walk.unloaded_edge = chosen.unloaded_edge;
        chosen = std::move(walk);
        route_decision = "walk fits the cut cost plus 4";
    } else {
        route_decision = walk.budget_exceeded ? "cut kept, walk hit its search limit" : "cut kept, no walk in the cost window";
    }
    walking_search.reset();
    mining_candidate.reset();
    return chosen;
}

std::optional<Syntropy_path::search_result> Syntropy_navigation::search_route(LocalPlayer* player, BlockSource* region,
                                                          const Syntropy_path::path_goal& goal, bool allow_mining) {
    const auto here = Syntropy_path::player_node(player, region, swimming_enabled());
    if (mining_candidate) {
        if (allow_mining && mining_goal == goal && !mining_candidate->steps.empty() && mining_candidate->steps.front().feet == here)
            return compare_walking_route(region, goal, {}, search_time_left());
        walking_search.reset();
        mining_candidate.reset();
    }
    const auto make_options = [&] {
        auto options = go_to_options(allow_mining, goal.type == Syntropy_path::goal_kind::coordinates);
        if (goal.type == Syntropy_path::goal_kind::dry_bank) {
            options.search_radius = 16;
            options.vertical_range = 4;
            options.max_nodes = 1800;
            options.max_jump_gap = 0;
            options.allow_water_drop = false;
        }
        return options;
    };
    const auto start_here = [&] {
        following_prefix = false;
        swim_join.reset();
        route_to_join.reset();
        walking_search.reset();
        mining_candidate.reset();
        if (route_search) route_search->restart_at(here, goal, make_options(), true);
        else route_search.emplace(here, goal, make_options(), true);
    };
    if (!route_search || !route_search->matches(route_search->origin(), goal)) start_here();
    const BlockPos origin = route_search->origin();
    const auto distance = [&](const BlockPos& pos) {
        return std::max(std::abs(pos.x-here.x), std::abs(pos.z-here.z));
    };
    if (!following_prefix && here != origin && (!swim_contact || distance(origin) > 12 || std::abs(here.y-origin.y) > 2)) start_here();

    if (!route_to_join) {
        const float left = search_time_left();
        if (left <= 0.f) return {};
        const bool done = route_search->advance(region, 3072, left);
        last_search_stats = route_search->statistics();
        if (!done) {
            if (goal.type != Syntropy_path::goal_kind::coordinates ||
                !(player->onGround() || (swim_contact && Syntropy_path::surface_water(region, here)))) return {};
            auto prefix = route_search->executable_prefix(here);
            if (prefix.found) {
                following_prefix = true;
                route_decision = "walking while search continues";
                return prefix;
            }
            if (!swim_contact || distance(route_search->origin()) < 2) return {};
            prefix = route_search->executable_prefix(route_search->origin());
            if (!prefix.found) return {};
            route_to_join = std::move(prefix);
        } else {
            auto route = route_search->result();
            if (!useful_open_route(route, goal)) {
                if (goal.type == Syntropy_path::goal_kind::coordinates && route.budget_exceeded && route_search->extend_budget()) return {};
                if (swim_contact && here != route_search->origin()) {
                    start_here();
                    return {};
                }
                route.found = route.partial = route.frontier = false;
                route.steps.clear();
                route.total_cost = 0.f;
            }
            if (!route.found || here == route_search->origin()) {
                route_search.reset();
                following_prefix = false;
                return compare_walking_route(region, goal, std::move(route), search_time_left());
            }
            route_to_join = std::move(route);
        }
    }

    auto& route = *route_to_join;
    const auto at = [&](const BlockPos& pos) {
        return std::find_if(route.steps.begin(), route.steps.end(), [&](const auto& step) {return step.feet == pos;});
    };
    auto anchor = at(here);
    if (anchor != route.steps.end()) {
        route.steps.erase(route.steps.begin(), anchor);
        route.steps.front() = {};
        route.steps.front().feet = here;
    } else {
        if (!swim_join || distance(swim_join->origin()) > 3 || std::abs(here.y-swim_join->origin().y) > 1) {
            std::vector<BlockPos> ends;
            for (const auto& step : route.steps) {
                if (distance(step.feet) <= 10 && std::abs(step.feet.y-here.y) <= 3) ends.push_back(step.feet);
                if (ends.size() == 20) break;
            }
            if (ends.empty()) {
                start_here();
                return {};
            }
            auto options = make_options();
            options.allow_break = options.allow_place = options.allow_water_drop = false;
            options.max_jump_gap = 0;
            options.search_radius = 12;
            options.vertical_range = 4;
            options.max_nodes = 512;
            const auto goal_node = ends.back();
            ends.pop_back();
            swim_join.emplace(here, Syntropy_path::make_block_goal(goal_node), options, false, std::move(ends));
        }
        // a search that used up its slice can still find a connection next tick
        const float left = std::min(4.f, search_time_left());
        if (left <= 0.f || !swim_join->advance(region, 256, left)) return {};
        auto link = swim_join->result();
        if (!link.reached_goal) {
            start_here();
            return {};
        }
        const auto first = std::find_if(link.steps.begin(), link.steps.end(), [&](const auto& step) {return step.feet == here;});
        if (first == link.steps.end()) {
            swim_join.reset();
            return {};
        }
        anchor = at(link.steps.back().feet);
        if (anchor == route.steps.end()) {
            start_here();
            return {};
        }
        link.steps.erase(link.steps.begin(), first);
        link.steps.front() = {};
        link.steps.front().feet = here;
        link.steps.insert(link.steps.end(), anchor+1, route.steps.end());
        route.steps = std::move(link.steps);
    }
    route.total_cost = 0.f;
    for (const auto& step : route.steps) route.total_cost += step.step_cost;
    auto joined = std::move(route);
    route_to_join.reset();
    swim_join.reset();
    following_prefix = joined.provisional && route_search.has_value();
    if (!following_prefix) route_search.reset();
    return compare_walking_route(region, goal, std::move(joined), search_time_left());
}

void Syntropy_navigation::remember_footing(LocalPlayer* player, BlockSource* region) {
    if (!player->onGround() && !swim_contact) return;
    const auto here = Syntropy_path::player_node(player, region, swimming_enabled());
    // shorten the way back at a junction and keep the exploration history
    if (!evading_mob && (recent_footsteps.empty() || recent_footsteps.back() != here)) {
        if (recent_footsteps.size() == 768) recent_footsteps.pop_front();
        recent_footsteps.push_back(here);
    }
    if (return_index) return;
    if (swim_contact && !walked.empty() && (!current_path.found || path_index == 0 || path_index >= current_path.steps.size() ||
        (current_path.steps[path_index].feet != here && current_path.steps[path_index-1].feet != here))) return;
    if (!walked.empty()) {
        const auto last = walked.back();
        if (here == last) return;
        if (std::abs(here.x-last.x) > 3 || std::abs(here.z-last.z) > 3 || std::abs(here.y-last.y) > 2)
            walked.clear();
    }
    const auto floor = here.add(0, -1, 0);
    if (!swim_contact && !Syntropy_path::shape_at(region, floor, region->getBlock(floor), external_request.walk_on_shulkers).supports) return;
    tried_return = false;
    if (last_obstruction && (std::abs(here.x-last_obstruction->x) > 6 || std::abs(here.z-last_obstruction->z) > 6 ||
        std::abs(here.y-last_obstruction->y) > 4)) {
        last_obstruction.reset();
        recovery_count = 0;
    }
    const auto earlier = std::find(walked.begin(), walked.end(), here);
    if (earlier != walked.end()) walked.erase(earlier+1, walked.end());
    else {
        if (walked.size() == 96) walked.pop_front();
        walked.push_back(here);
    }
}

bool Syntropy_navigation::plan_return(BlockSource* region, bool require_fork) {
    if (walked.size() < 2 || tried_return) return false;
    const auto here = walked.back();
    if (std::hypot(double(here.x)-goto_requested.x, double(here.z)-goto_requested.z) <= 2.) return false;
    const auto options = go_to_options(false);
    std::optional<std::size_t> best;
    std::optional<std::size_t> previous_stretch;
    for (std::size_t i = walked.size()-1; i-- > 0; ) {
        const auto& pos = walked[i];
        if (walked.size()-i > 26 || std::abs(pos.x-here.x) > 24 || std::abs(pos.z-here.z) > 24 || std::abs(pos.y-here.y) > 10) break;
        if (std::find(options.blocked_cells.begin(), options.blocked_cells.end(), pos) != options.blocked_cells.end()) continue;
        if (!failed_crossings.empty() && Syntropy_path::is_water(region->getBlock(pos)) &&
            std::any_of(failed_crossings.begin(), failed_crossings.end(), [&](const auto& c) { return c.nearby(pos); })) continue;
        previous_stretch = i;
        if (require_fork && (walked.size()-1-i < 2 ||
            !Syntropy_path::has_side_exit(region, pos, walked, options))) continue;
        best = i;
        if (require_fork || walked.size()-i >= 24) break;
    }
    // the fork can be behind the last search window
    if (!best && previous_stretch && *previous_stretch > 0) {
        const auto& old = walked.front();
        if (std::abs(old.x-here.x)>options.search_radius || std::abs(old.z-here.z)>options.search_radius ||
            std::abs(old.y-here.y)>options.vertical_range) best = previous_stretch;
    }
    if (!best) return false;
    return_index = best;
    tried_return = true;
    goto_pass = travel_pass::returning;
    return true;
}

void Syntropy_navigation::record_return() {
    if (!return_index || *return_index >= walked.size() || walked.size()-*return_index < 2) {
        return_index.reset();
        goto_pass = travel_pass::travel;
        return;
    }
    const auto i = *return_index;
    const auto entry = walked[i+1];
    const int dx = std::clamp(entry.x-walked[i].x, -1, 1), dz = std::clamp(entry.z-walked[i].z, -1, 1);
    std::erase_if(closed_branches, [&](const closed_branch& branch) { return branch.entry == entry; });
    if (closed_branches.size() == 16) closed_branches.pop_front();
    closed_branches.push_back({entry, walked.back(), dx, dz});
    walked.resize(i+1);
    return_index.reset();
    tried_return = false;
    goto_pass = travel_pass::travel;
}

bool Syntropy_navigation::path_changed_ahead(BlockSource* region) {
    const auto& steps = current_path.steps;
    if (!region || path_index == 0 || path_index >= steps.size()) return true;
    if (steps[path_index].has_place || !steps[path_index].to_break.empty()) return false;
    const auto limit = std::min(steps.size(), path_index+std::min<std::size_t>(16*goto_chunks, 64));
    if (inspect_at <= path_index || inspect_at >= limit) inspect_at = path_index+1;
    const auto end = std::min(limit, inspect_at+6);
    for (; inspect_at<end; ++inspect_at) {
        const auto& step = steps[inspect_at];
        if (step.has_place || !step.to_break.empty()) {
            inspect_at = path_index+1;
            break;
        }
        if (step.type != Syntropy_path::step_kind::walk && step.type != Syntropy_path::step_kind::diagonal &&
            step.type != Syntropy_path::step_kind::swim && step.type != Syntropy_path::step_kind::swim_up) continue;
        if (!step_still_valid(region, inspect_at)) return true;
    }
    return false;
}

void Syntropy_navigation::extend_open_route(BlockSource* region) {
    const auto look_ahead = static_cast<std::size_t>(goto_chunks*16+4);
    if (!current_path.partial || return_index || goto_pass == travel_pass::to_bank || mine_active ||
        path_index >= current_path.steps.size() || !current_path.steps[path_index].to_break.empty() ||
        current_path.steps.size()-path_index>look_ahead) return;
    const auto frontier = current_path.steps.back().feet;
    const bool from_prefix = current_path.provisional && route_search.has_value();
    auto& search = from_prefix ? route_search : continuation_search;
    if (checked_frontier == frontier) return;
    if (!search) {
        if (current_path.unloaded_edge) {
            if (tick_counter%4 || !Syntropy_path::chunk_has_terrain(region, *current_path.unloaded_edge, frontier.y, active_dimension)) return;
        }
        auto options = go_to_options(breaking_enabled());
        // dont send the next segment straight back down the one we are still walking
        const auto first = std::max(path_index, current_path.steps.size()-std::min<std::size_t>(32, current_path.steps.size()));
        for (auto i = first; i+1 < current_path.steps.size(); ++i)
            options.recent_footsteps.push_back(current_path.steps[i].feet);
        search.emplace(frontier, current_goal, options, true);
    }
    Syntropy_path::search_result next;
    const float left = std::min(3.f, search_time_left());
    if (left <= 0.f) return;
    if (search->advance(region, 1024, left)) {
        last_search_stats = search->statistics();
        next = search->result();
        if (!useful_open_route(next, current_goal)) {
            if (next.budget_exceeded && search->extend_budget()) return;
            search.reset();
            checked_frontier = frontier;
            return;
        }
        if (std::any_of(next.steps.begin(), next.steps.end(), [](const auto& step) {
            return step.has_place || !step.to_break.empty();
        })) {
            // keep the resolved search until the foreground can compare this cut from our feet
            checked_frontier = frontier;
            return;
        }
        search.reset();
    } else {
        if (!from_prefix || tick_counter%3 || current_path.steps.size()-path_index > 12) return;
        last_search_stats = search->statistics();
        next = search->executable_prefix(frontier);
    }
    if (next.steps.size() < 2 || !Syntropy_path::join_continuation(current_path.steps, path_index-1, next.steps)) return;
    // keep the segment underfoot until its fade ends
    const auto discard = path_index > 2 ? path_index-2 : 0;
    current_path.steps.erase(current_path.steps.begin(), current_path.steps.begin()+discard);
    path_index -= discard;
    if (centered_index != static_cast<std::size_t>(-1))
        centered_index = centered_index >= discard ? centered_index-discard : static_cast<std::size_t>(-1);
    current_path.provisional = next.provisional;
    inspect_at = 0;
    current_path.partial = next.partial;
    current_path.frontier = next.frontier;
    current_path.unloaded_edge = next.unloaded_edge;
    current_path.reached_goal = next.reached_goal;
    publish_render_path();
}

bool Syntropy_navigation::recalculate(LocalPlayer* player, BlockSource* region) {
    if (!player || !region) return false;
    state = route_state::planning;
    bool search_exhausted = false;
    if (goto_running) {
        const bool to_bank = goto_pass == travel_pass::to_bank;
        const bool returning = goto_pass == travel_pass::returning && return_index.has_value();
        auto target = returning ? Syntropy_path::make_block_goal(walked[*return_index]) : current_goal;
        if (to_bank) target.type = Syntropy_path::goal_kind::dry_bank;
        // compare the cut with a detour using the tool we actually have
        auto route = search_route(player, region, target, !to_bank && !returning && breaking_enabled());
        if (!route) {
            current_path.clear();
            return false;
        }
        if (route->stats.reason == Syntropy_path::search_stop::terrain_changed) {
            current_path.clear();
            route_decision = "terrain changed, replanning";
            retry_step(player);
            return false;
        }
        if (!route->found) {
            search_exhausted = !to_bank && !returning && !swim_contact && player->onGround() && !route->blocked_by_mob &&
                (route->stats.reason == Syntropy_path::search_stop::exhausted ||
                 route->stats.reason == Syntropy_path::search_stop::node_limit);
            if (to_bank) {
                goto_pass = travel_pass::travel;
                current_path.clear();
                return false;
            }
            if (swim_contact && !tried_bank && !returning) {
                goto_pass = travel_pass::to_bank;
                tried_bank = true;
                return_index.reset();
                current_path.clear();
                return false;
            }
            if (returning) return_index.reset();
            if (!returning && plan_return(region, true)) {
                current_path.clear();
                return false;
            }
            const auto here = Syntropy_path::player_node(player, region, swimming_enabled());
            const bool already_probed = std::any_of(probes.begin(), probes.end(), [&](const BlockPos& pos) {
                return std::abs(pos.x-here.x) <= 12 && std::abs(pos.z-here.z) <= 12 && std::abs(pos.y-here.y) <= 6;
            });
            if (!returning && breaking_enabled() && !already_probed && player->onGround() && !swim_contact &&
                !route->blocked_by_mob && !route->missing_terrain && pending_tool_slot < 0) {
                auto options = go_to_options(true);
                options.allow_swim = false;
                options.tool_speed = [](Block* block) {
                    const auto tool = inventory_util::preferred_mining_tool(block);
                    return tool.slot >= 0 && (tool.suited || tool.speed > 1.f) ? tool.speed : 0.f;
                };
                auto probe = Syntropy_path::probe_passage(region, here, current_goal, options);
                if (probe.found) {
                    probe.blocked_by_mob = route->blocked_by_mob;
                    *route = std::move(probe);
                }
                if (route->found) {
                    route_decision = "cut probe after the route search";
                    if (probes.size() == 32) probes.pop_front();
                    probes.push_back(here);
                    route = compare_walking_route(region, target, std::move(*route), search_time_left());
                    if (!route) {
                        current_path.clear();
                        return false;
                    }
                }
            }
            if (!route->found && !returning && plan_return(region, false)) {
                current_path.clear();
                return false;
            }
        }
        if (!return_index && !to_bank) goto_pass = travel_pass::travel;
        current_path = std::move(*route);
    } else {
        const auto here = Syntropy_path::player_node(player, region, swimming_enabled());
        if (!route_search || !route_search->matches(here, current_goal))
            route_search.emplace(here, current_goal, planning_options());
        // dont throw away a mountain search just because this ticks slice ran out
        const float left = search_time_left();
        if (left <= 0.f || !route_search->advance(region, 3072, left)) {
            last_search_stats = route_search->statistics();
            current_path.clear();
            return false;
        }
        last_search_stats = route_search->statistics();
        current_path = route_search->result();
        if (!current_path.reached_goal && current_path.budget_exceeded && route_search->extend_budget()) {
            current_path.clear();
            return false;
        }
        route_search.reset();
        if (current_path.stats.reason == Syntropy_path::search_stop::terrain_changed) {
            current_path.clear();
            route_decision = "terrain changed, replanning";
            return false;
        }
    }
    continuation_search.reset();
    checked_frontier.reset();
    inspect_at = 0;
    gap_phase = jump_phase::align;
    gap_ticks = 0;
    leaving_ledge = false;
    drop_ticks = 0;
    path_index = current_path.steps.size() > 1 ? 1 : 0;
    centered_index = static_cast<std::size_t>(-1);
    pivot_pause_left = centering_ticks = stuck_ticks = tick_counter = 0;
    last_waypoint_distance = 9999.f;
    if (!current_path.found) {
        ++failure_count;
        retry_delay = (goto_running || selection_running) ? 2 : std::min(80, std::max(10, recalc_ticks) * failure_count);
        // another tick wont change a fully searched wall
        state = (search_exhausted || failure_count >= 6) ? route_state::failed : route_state::no_path;
        if (goto_running && (current_path.missing_terrain || swim_contact || breath_recovery || !failed_steps.empty() ||
            !failed_crossings.empty() || !failed_cuts.empty() || !recovery_blocks.empty() || pending_tool_slot >= 0)) {
            // give the world time to change, including the expiry of a temporarily blocked cut
            retry_delay = std::min(48, 4 << std::min(terrain_retries, 4));
            state = ++terrain_retries > 12 ? route_state::failed : route_state::no_path;
            if (pending_tool_slot >= 0) route_decision = "waiting for the inventory move";
            else if (!failed_cuts.empty()) route_decision = "waiting for a stalled cut or another tool";
            else if (!failed_crossings.empty()) route_decision = "waiting for a safer crossing";
            else if (!failed_steps.empty() || !recovery_blocks.empty()) route_decision = "waiting for the obstruction to clear";
            else if (current_path.missing_terrain) route_decision = "waiting for terrain";
            else if (breath_recovery) route_decision = "catching breath before the climb";
            else route_decision = "looking for a bank";
        }
        if (goto_running && current_path.blocked_by_mob && !nearby_mobs.empty()) {
            // a mob blocking the only route isnt a permanent terrain failure
            retry_delay = 8;
            failure_count = std::min(failure_count, 3);
            state = route_state::no_path;
            route_decision = "route blocked by mobs, checking for an opening";
        }
    } else {
        failure_count = terrain_retries = 0;
        state = moving_enabled() ? route_state::moving : route_state::preview;
    }
    publish_render_path();
    return current_path.found;
}

bool Syntropy_navigation::check_tools(LocalPlayer* player) {
    if (!breaking_enabled() || !player->playerInventory || !player->playerInventory->container) return false;
    if (pending_tool_slot >= 0 && inventory_util::stack_at(pending_tool_slot) != pending_tool) {
        pending_tool_slot = -1;
        inventory_check = 0;
    }
    const int held = player->playerInventory->selectedSlot;
    const bool at_cut = path_index<current_path.steps.size() && !current_path.steps[path_index].to_break.empty();
    if (navigation_ticks < inventory_check && held == inventory_slot && !at_cut) return false;
    inventory_check = navigation_ticks+10;
    const bool first = inventory_slot < 0;
    bool changed = held != inventory_slot;
    inventory_slot = held;
    // durability and stack count changes dont turn a pick into a different tool
    for (int i = 0; i < 36; ++i) {
        const auto id = inventory_util::get_item_id(player->playerInventory->container->getItem(i));
        changed |= inventory_ids[i] != id;
        inventory_ids[i] = id;
    }
    if (first || !changed) return false;
    failed_cuts.clear();
    if (!current_path.found || route_search || walking_search || mining_candidate || at_cut) return true;
    // a clear run at the horizontal lower bound cant get faster with a new tool
    const auto here = Syntropy_path::player_node(player, active_region, swimming_enabled());
    const auto end = current_path.steps.empty() ? current_goal.target : current_path.steps.back().feet;
    const int dx = std::abs(end.x-here.x), dz = std::abs(end.z-here.z);
    float cost = 0.f;
    for (auto i = path_index; i < current_path.steps.size(); ++i) {
        const auto& step = current_path.steps[i];
        if (!step.to_break.empty()) return true;
        cost += step.step_cost;
    }
    if (continuation_search) {
        continuation_search.reset();
        checked_frontier.reset();
    }
    return cost > std::max(dx, dz)+.414214f*std::min(dx, dz)+2.f;
}

void Syntropy_navigation::remember_failed_cut(const BlockPos& pos) {
    if (!active_region || tool_slot < 0 || tool_slot > 8) return;
    std::erase_if(failed_cuts, [&](const failed_cut& cut) { return cut.pos == pos || navigation_ticks >= cut.until; });
    if (failed_cuts.size() == 64) failed_cuts.pop_front();
    // this records a stalled native cut, waiting for the tool never closes a route
    failed_cuts.push_back({pos, Syntropy_path::normalized_block_name(active_region->getBlock(pos)),
        inventory_util::stack_at(tool_slot), tool_slot, navigation_ticks+200});
    route_decision = "cut stalled, looking for another route";
}

void Syntropy_navigation::retry_step(LocalPlayer* player) {
    if (!goto_running || evading_mob || !player || !active_region) return;
    if (!retry_origin) retry_origin = Syntropy_path::player_node(player, active_region, swimming_enabled());
    if (++stalled_replans > 10) {
        route_decision = "no progress after repeated route changes";
        state = route_state::failed;
    } else if (stalled_replans > 2) retry_delay = std::min(40, 4*(stalled_replans-2));
}

void Syntropy_navigation::recover(LocalPlayer* player, const BlockPos& blocked) {
    if (goto_running && !mine_active && !place_active && path_index > 0 && path_index<current_path.steps.size()) {
        const auto& step = current_path.steps[path_index];
        const auto from = current_path.steps[path_index-1].feet;
        if (active_region && breaking_enabled() && step.feet == blocked && step.to_break.empty() &&
            (step.type == Syntropy_path::step_kind::walk || step.type == Syntropy_path::step_kind::diagonal)) {
            for (const auto& pos : {blocked, blocked.add(0, 1, 0)}) {
                if (!step_still_needs_break(active_region, pos) || !Syntropy_path::can_safely_break(active_region, pos, false, swim_contact)) continue;
                // a new wall blocks the planned route, so consider mining again
                stop_horizontal(player);
                current_path.clear();
                publish_render_path();
                force_recalc = true;
                retry_delay = 0;
                state = route_state::planning;
                retry_step(player);
                return;
            }
        }
        if (step.feet == blocked && (step.type == Syntropy_path::step_kind::swim || step.type == Syntropy_path::step_kind::swim_up || swim_contact) &&
            step.type != Syntropy_path::step_kind::water_drop && step.type != Syntropy_path::step_kind::gap_jump &&
            std::max(std::abs(from.x-blocked.x), std::abs(from.z-blocked.z)) == 1) {
            leave_crossing(player, from, blocked);
            return;
        }
    }
    if (goto_running && !mine_active && !evading_mob && active_region && path_index > 0 && path_index<current_path.steps.size() &&
        blocked == current_path.steps[path_index].feet) {
        const auto from = current_path.steps[path_index-1].feet;
        std::erase_if(failed_steps, [&](const failed_step& s) {return s.from == from && s.to == blocked;});
        if (failed_steps.size() == 64) failed_steps.pop_front();
        failed_steps.push_back({from, blocked, terrain_at(active_region, blocked), navigation_ticks+120});
    }
    stop_horizontal(player);
    reset_action(player);
    if (std::find(recovery_blocks.begin(), recovery_blocks.end(), blocked) == recovery_blocks.end())
        recovery_blocks.push_back(blocked);
    if (recovery_blocks.size() > 8) recovery_blocks.erase(recovery_blocks.begin());
    recovery_age = 120;
    ++recovery_count;
    if (goto_running) last_obstruction = blocked;
    current_path.clear();
    publish_render_path();
    retry_delay = goto_running ? 0 : (selection_running ? 2 : 10);
    force_recalc = true;
    state = !goto_running && recovery_count >= 5 ? route_state::failed : route_state::stuck;
    retry_step(player);
}
