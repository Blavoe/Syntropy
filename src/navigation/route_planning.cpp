#include "navigator.h"
#include <cmath>
#include <limits>

namespace {
    std::array<std::string, 3> terrain_at(BlockSource* region, const BlockPos& feet) {
        return {pathfinder::normalized_block_name(region->getBlock(feet.add(0, -1, 0))),
                pathfinder::normalized_block_name(region->getBlock(feet)),
                pathfinder::normalized_block_name(region->getBlock(feet.add(0, 1, 0)))};
    }
}

bool navigator::goal_reached(LocalPlayer* player, BlockSource* region) const {
    if (!player) return false;
    const auto p = player->getPos();
    const auto feet = pathfinder::player_node(player, region, swimming_enabled());
    // Work targets are evaluated by reach/visibility. Walking goals must
    // finish with the player actually centered on a safe tile.
    if (current_goal.type == pathfinder::goal_kind::work)
        return can_work_here(player, region, current_goal.target);
    if (current_goal.type == pathfinder::goal_kind::interact)
        return player->onGround() && pathfinder::can_interact(region, p, current_goal.target, current_goal.near_radius);
    const bool water_goal = goto_running && swim_contact && current_goal.type == pathfinder::goal_kind::coordinates &&
        pathfinder::surface_water(region, feet);
    if (current_goal.type == pathfinder::goal_kind::coordinates) {
        const int y = water_goal ? feet.y : pathfinder::player_feet_y(player);
        if (feet.x != current_goal.target.x || feet.z != current_goal.target.z || y != current_goal.target.y) return false;
        if (water_goal && std::abs((player->aabbShape ? player->aabbShape->aabb.lower.y : p.y)-
            (feet.y+pathfinder::swim_feet_offset)) > .46f) return false;
        const auto floor = feet.add(0, -1, 0);
        if (!(travelling_in_water(player)) &&
            !pathfinder::shape_at(region, floor, region->getBlock(floor), external_request.walk_on_shulkers).supports) return false;
    } else if (!pathfinder::reached(current_goal, feet, region, external_owner && external_request.walk_on_shulkers)) return false;
    if (current_goal.type == pathfinder::goal_kind::block || current_goal.type == pathfinder::goal_kind::coordinates || current_goal.type == pathfinder::goal_kind::xz) {
        const float dx = p.x - (feet.x + 0.5f), dz = p.z - (feet.z + 0.5f);
        const float tolerance_squared = water_goal ? .36f*.36f : .06f;
        return dx*dx+dz*dz<tolerance_squared && (player->onGround() || travelling_in_water(player));
    }
    return true;
}

pathfinder::search_options navigator::planning_options() const {
    pathfinder::search_options options;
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
    if (goto_running) {
        options.prefer_walking = true;
        options.tool_speed = [](Block* block) {return inventory_util::best_mining_tool(block, 36).speed;};
        if (goto_parkour && allow_step_up)
            options.max_jump_gap = pathfinder::jumpable_gap(external_request.speed, sprinting_enabled());
    }
    options.safe_hard_obstacle_diagonals = safe_bedrock_turns;
    options.lateral_step_penalty = 0.30f;
    options.blocked_cells = recovery_blocks;
    if (external_owner) {
        options.protected_break_cells = external_request.protected_break_blocks;
        options.protected_place_cells = external_request.protected_place_blocks;
        options.walk_on_shulkers = external_request.walk_on_shulkers;
        options.allow_container_break = external_request.allow_container_break;
    }
    if (goto_running) {
        options.search_radius = std::max(options.search_radius, 14 + 2*std::min(failure_count, 4));
        options.max_nodes = std::max(options.max_nodes, 2200 + std::min(failure_count, 4)*900);
        options.max_search_ms = std::max(options.max_search_ms, 5.f + 2.f*std::min(failure_count, 4));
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
    return options;
}

pathfinder::search_options navigator::go_to_options(bool allow_mining, bool avoid_closed_branches) const {
    auto options = planning_options();
    options.allow_break = allow_mining && breaking_enabled();
    options.allow_place = false;
    options.allow_water_drop = goto_water_drop;
    options.vertical_range = goto_water_drop ? pathfinder::max_water_drop+4 : 24;
    options.search_radius = 16*goto_chunks;
    options.max_nodes = std::clamp(4*options.search_radius*options.search_radius, 16384, 98304);
    if (avoid_closed_branches) {
        options.recent_footsteps = recent_footsteps;
        options.spent_frontiers.assign(exhausted_ends.begin(), exhausted_ends.end());
    }
    options.failed_crossings = failed_crossings;
    options.current_at = swim_contact;
    options.water_drift = water_drift;
    if (active_region) for (const auto& step : failed_steps) {
        if (terrain_at(active_region, step.to) == step.terrain)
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

bool navigator::useful_open_route(const pathfinder::search_result& path, const pathfinder::path_goal& goal) const {
    if (path.reached_goal) return true;
    if (path.steps.size() < 2 || goal.type != pathfinder::goal_kind::coordinates) return false;
    if (path.frontier) return true;
    // the exit beyond the cut is known, so mining can start on this tick
    if (path.steps.back().to_break.empty()) {
        const bool has_digging = std::any_of(path.steps.begin(), path.steps.end(),
            [](const auto& step) { return !step.to_break.empty(); });
        if (has_digging) return true;
    }
    const auto start = path.steps.front().feet, end = path.steps.back().feet;
    const auto left = [&](const BlockPos& p) {
        return std::hypot(std::hypot(double(goal.target.x)-p.x, double(goal.target.z)-p.z), double(goal.target.y)-p.y);
    };
    const int span = std::max(std::abs(end.x-start.x), std::abs(end.z-start.z));
    const int gain_y = std::abs(goal.target.y-start.y)-std::abs(goal.target.y-end.y);
    // A route that only looks closer in 3D may end at a sealed cliff.
    // Keep it if it made actual X/Z or height progress toward the target.
    const auto xz = [&](const BlockPos& p) {
        return std::hypot(double(goal.target.x)-p.x, double(goal.target.z)-p.z);
    };
    if (xz(start) > 2. && xz(end) <= 2. && gain_y >= 0 && std::abs(end.y-goal.target.y) > 1) return true;
    return (left(start)-left(end) >= 4. && path.budget_exceeded && span >= std::max(12, 4*goto_chunks)) ||
           (gain_y >= 10 && left(end)<left(start)+2.);
}

std::optional<pathfinder::search_result> navigator::search_route(LocalPlayer* player, BlockSource* region,
                                                          const pathfinder::path_goal& goal, bool allow_mining) {
    const auto began = std::chrono::steady_clock::now();
    const float budget = float(std::clamp(search_budget_ms, 1, 12));
    const auto here = pathfinder::player_node(player, region, swimming_enabled());
    const auto make_options = [&] {
        auto options = go_to_options(allow_mining, goal.type == pathfinder::goal_kind::coordinates);
        if (goal.type == pathfinder::goal_kind::dry_bank) {
            options.search_radius = 16;
            options.vertical_range = 4;
            options.max_nodes = 1800;
            options.max_jump_gap = 0;
            options.allow_water_drop = false;
        }
        return options;
    };
    const auto start_here = [&] {
        swim_join.reset();
        route_to_join.reset();
        if (route_search) route_search->restart_at(here, goal, make_options(), true);
        else route_search.emplace(here, goal, make_options(), true);
    };
    if (!route_search || !route_search->matches(route_search->origin(), goal)) start_here();
    const BlockPos origin = route_search->origin();
    const auto distance = [&](const BlockPos& pos) {
        return std::max(std::abs(pos.x-here.x), std::abs(pos.z-here.z));
    };
    if (here != origin && (!swim_contact || distance(origin) > 12 || std::abs(here.y-origin.y) > 2)) start_here();

    if (!route_to_join) {
        const bool done = route_search->advance(region, 3072, budget);
        if (!done) {
            if (goal.type != pathfinder::goal_kind::coordinates ||
                !(player->onGround() || (swim_contact && pathfinder::surface_water(region, here)))) return {};
            auto prefix = route_search->executable_prefix(here);
            if (prefix.found) return prefix;
            if (!swim_contact || distance(route_search->origin()) < 2) return {};
            prefix = route_search->executable_prefix(route_search->origin());
            if (!prefix.found) return {};
            route_to_join = std::move(prefix);
        } else {
            auto route = route_search->result();
            if (!useful_open_route(route, goal)) {
                if (goal.type == pathfinder::goal_kind::coordinates && route.budget_exceeded && route_search->extend_budget()) return {};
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
                return route;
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
            swim_join.emplace(here, pathfinder::make_block_goal(goal_node), options, false, std::move(ends));
        }
        // a search that used up its slice can still find a connection next tick
        const float used = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-began).count();
        const float left = std::min(4.f, budget-used);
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
    if (!joined.provisional) route_search.reset();
    return joined;
}

void navigator::remember_footing(LocalPlayer* player, BlockSource* region) {
    if (!player->onGround() && !swim_contact) return;
    const auto here = pathfinder::player_node(player, region, swimming_enabled());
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
    if (!swim_contact && !pathfinder::shape_at(region, floor, region->getBlock(floor), external_request.walk_on_shulkers).supports) return;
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

bool navigator::plan_return(BlockSource* region, bool require_fork) {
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
        if (!failed_crossings.empty() && pathfinder::is_water(region->getBlock(pos)) &&
            std::any_of(failed_crossings.begin(), failed_crossings.end(), [&](const auto& c) { return c.nearby(pos); })) continue;
        previous_stretch = i;
        if (require_fork && (walked.size()-1-i < 2 ||
            !pathfinder::has_side_exit(region, pos, walked, options))) continue;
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

void navigator::record_return() {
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

bool navigator::path_changed_ahead(BlockSource* region) {
    const auto& steps = current_path.steps;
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
        if (step.type != pathfinder::step_kind::walk && step.type != pathfinder::step_kind::diagonal &&
            step.type != pathfinder::step_kind::swim) continue;
        if (!step_still_valid(region, inspect_at)) return true;
    }
    return false;
}

void navigator::extend_open_route(BlockSource* region) {
    const auto look_ahead = static_cast<std::size_t>(goto_chunks*16+4);
    if (!current_path.partial || return_index || goto_pass == travel_pass::to_bank || mine_active ||
        path_index >= current_path.steps.size() || !current_path.steps[path_index].to_break.empty() ||
        current_path.steps.size()-path_index>look_ahead) return;
    const auto frontier = current_path.steps.back().feet;
    const bool from_prefix = current_path.provisional && route_search.has_value();
    auto& search = from_prefix ? route_search : continuation_search;
    if (!from_prefix && checked_frontier == frontier) return;
    if (!search) {
        if (current_path.unloaded_edge) {
            if (tick_counter%4 || !pathfinder::chunk_has_terrain(region, *current_path.unloaded_edge, frontier.y, active_dimension)) return;
        }
        search.emplace(frontier, current_goal, go_to_options(breaking_enabled()), true);
    }
    pathfinder::search_result next;
    if (search->advance(region, 1024, float(std::clamp(search_budget_ms, 1, 3)))) {
        next = search->result();
        if (!useful_open_route(next, current_goal)) {
            if (next.budget_exceeded && search->extend_budget()) return;
            if (from_prefix) search.reset();
            else checked_frontier = frontier;
            return;
        }
        search.reset();
    } else {
        if (!from_prefix || tick_counter%3 || current_path.steps.size()-path_index > 12) return;
        next = search->executable_prefix(frontier);
    }
    if (next.steps.size() < 2 || !pathfinder::join_continuation(current_path.steps, path_index-1, next.steps)) return;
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

bool navigator::recalculate(LocalPlayer* player, BlockSource* region) {
    if (!player || !region) return false;
    state = route_state::planning;
    bool search_exhausted = false;
    if (goto_running) {
        const bool to_bank = goto_pass == travel_pass::to_bank;
        const bool returning = goto_pass == travel_pass::returning && return_index.has_value();
        auto target = returning ? pathfinder::make_block_goal(walked[*return_index]) : current_goal;
        if (to_bank) target.type = pathfinder::goal_kind::dry_bank;
        // The same wall has a very different cost with bare hands vs a pickaxe.
        // Tool speed comes from the current inventory, not a fixed block table.
        auto route = search_route(player, region, target, !to_bank && !returning && breaking_enabled());
        if (!route) {
            current_path.clear();
            return false;
        }
        if (!route->found) {
            search_exhausted = !to_bank && !returning && !swim_contact && player->onGround() && !route->blocked_by_mob &&
                (route->height_blocked || (route->expanded_nodes >= 1024 &&
                (!route->budget_exceeded || route->expanded_nodes == pathfinder::max_search_nodes)));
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
            const auto here = pathfinder::player_node(player, region, swimming_enabled());
            const bool already_probed = std::any_of(probes.begin(), probes.end(), [&](const BlockPos& pos) {
                return std::abs(pos.x-here.x) <= 12 && std::abs(pos.z-here.z) <= 12 && std::abs(pos.y-here.y) <= 6;
            });
            if (!returning && breaking_enabled() && !already_probed && player->onGround() && !swim_contact) {
                auto options = go_to_options(true);
                options.allow_swim = false;
                options.tool_speed = [](Block* block) {
                    const auto tool = inventory_util::best_mining_tool(block, 36);
                    return tool.slot >= 0 && (tool.suited || tool.speed > 1.f) ? tool.speed : 0.f;
                };
                const bool blocked_by_mob = route->blocked_by_mob;
                *route = pathfinder::probe_passage(region, here, current_goal, options);
                route->blocked_by_mob = blocked_by_mob;
                if (route->found) {
                    if (probes.size() == 32) probes.pop_front();
                    probes.push_back(here);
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
        current_path = core.calculate(player, region, current_goal, planning_options());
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
        // Nothing new to search with the same budget and terrain evidence.
        state = (search_exhausted || failure_count >= 6) ? route_state::failed : route_state::no_path;
        if (goto_running && current_path.blocked_by_mob && !nearby_mobs.empty()) {
            retry_delay = 12;
            if (state == route_state::failed) Game::DisplayClientMessage("[Syntropy] can't find another safe step around the mobs");
        }
        // only a coordinate command can finish nearby, other callers need an exact match
        // a partial segment still has to be walked
        if (goto_running && (search_exhausted || failure_count >= 4) && player->onGround()) {
            const auto here = pathfinder::player_node(player, region, swimming_enabled());
            const auto floor = here.add(0, -1, 0);
            const int dx = here.x-goto_requested.x, dz = here.z-goto_requested.z;
            const float y = pathfinder::standing_y(region, here);
            if (std::hypot(double(dx), double(dz)) <= 2. && pathfinder::shape_at(region, floor, region->getBlock(floor), true).supports &&
                pathfinder::clear_span(region, here, y, y+1.8f) && pathfinder::clear_span(region, here.add(0, 1, 0), y, y+1.8f)) {
                goto_approximate = true;
                finish_go_to(player, true);
                return false;
            }
        }
    } else {
        failure_count = 0;
        state = moving_enabled() ? route_state::moving : route_state::preview;
    }
    publish_render_path();
    return current_path.found;
}

void navigator::recover(LocalPlayer* player, const BlockPos& blocked) {
    if (goto_running && !mine_active && !place_active && path_index > 0 && path_index<current_path.steps.size()) {
        const auto& step = current_path.steps[path_index];
        const auto from = current_path.steps[path_index-1].feet;
        if (active_region && breaking_enabled() && step.feet == blocked && step.to_break.empty() &&
            (step.type == pathfinder::step_kind::walk || step.type == pathfinder::step_kind::diagonal)) {
            for (const auto& pos : {blocked, blocked.add(0, 1, 0)}) {
                if (!step_still_needs_break(active_region, pos) || !pathfinder::can_safely_break(active_region, pos, false, swim_contact)) continue;
                // a new wall blocks the planned route, so consider mining again
                stop_horizontal(player);
                current_path.clear();
                publish_render_path();
                force_recalc = true;
                retry_delay = 0;
                state = route_state::planning;
                return;
            }
        }
        if (step.feet == blocked && (step.type == pathfinder::step_kind::swim || swim_contact) &&
            step.type != pathfinder::step_kind::water_drop && step.type != pathfinder::step_kind::gap_jump &&
            std::max(std::abs(from.x-blocked.x), std::abs(from.z-blocked.z)) == 1) {
            leave_crossing(player, from, blocked);
            return;
        }
    }
    if (goto_running && !evading_mob && active_region && path_index > 0 && path_index<current_path.steps.size() &&
        blocked == current_path.steps[path_index].feet) {
        const auto from = current_path.steps[path_index-1].feet;
        std::erase_if(failed_steps, [&](const failed_step& s) {return s.from == from && s.to == blocked;});
        if (failed_steps.size() == 64) failed_steps.pop_front();
        failed_steps.push_back({from, blocked, terrain_at(active_region, blocked)});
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
}
