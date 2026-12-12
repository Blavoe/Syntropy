#include "syntropy_navigation.h"
#include "../render/neon_path.h"

namespace {
constexpr double tail_fade_seconds = .15;
constexpr std::size_t visible_steps = 192;
constexpr float path_range_squared = 128.f*128.f;
constexpr float arrow_range_squared = 56.f*56.f;
constexpr float glow_range_squared = 56.f*56.f;
constexpr float ribbon_range_squared = 96.f*96.f;
constexpr std::size_t ribbon_vertex_budget = 12000;
}

void Syntropy_navigation::render_step(const render_node& step, bool active) const {
    if (step.type == Syntropy_path::step_kind::start) return;
    const Vec3<float> lower = step.feet.CastTo<float>();
    const AABB box{lower, lower.add(1.f, neon ? .036f : .16f, 1.f)};
    const int alpha = std::clamp(render_alpha, 10, 120);

    rgba fill(70, 175, 255, active ? std::min(150, alpha + 35) : alpha);
    rgba line(100, 205, 255, active ? 235 : std::min(210, alpha + 100));
    if (step.has_break) {
        fill = rgba(245, 75, 75, alpha);
        line = rgba(255, 100, 100, std::min(235, alpha + 100));
    } else if (step.has_place) {
        fill = rgba(90, 130, 255, alpha);
        line = rgba(120, 165, 255, std::min(235, alpha + 100));
    } else if (step.type == Syntropy_path::step_kind::jump_up || step.type == Syntropy_path::step_kind::gap_jump) {
        fill = rgba(245, 205, 65, alpha);
        line = rgba(255, 225, 95, std::min(235, alpha + 100));
    }
    if (selection_running) fill.a = 0;
    render_batch::draw_box3d_filled(box, fill, line);
}

void Syntropy_navigation::advance_render_position(std::size_t index) {
    std::lock_guard<std::mutex> lock(render_mutex);
    index = std::min(index, render_steps.size());
    const auto old = render_active.load(std::memory_order_relaxed);
    const double time = neon_path::now();
    while (!passed_segments.empty() && time - passed_segments.front().time >= tail_fade_seconds)
        passed_segments.pop_front();
    if (old > 0 && old<render_steps.size() && render_distances.size() == render_steps.size() && index == old+1) {
        passed_segments.push_back({render_steps[old-1].feet, render_steps[old].feet, time, render_distances[old-1]});
        if (index == render_steps.size()) {
            fading_goal = render_steps.back().feet;
            goal_ended = time;
        }
    }
    render_active.store(index, std::memory_order_release);
}

void Syntropy_navigation::draw_tail(double time) {
    while (!passed_segments.empty() && time - passed_segments.front().time >= tail_fade_seconds)
        passed_segments.pop_front();
    if (!render_path || !neon) return;
    auto* player = Game::getLocalPlayer();
    const auto* dim = player ? player->getDimensionTypeComponent() : nullptr;
    if (!dim || dim->type != visual_dimension) return;
    if (fade_visited) {
        for (const auto& s : passed_segments) {
            auto a = neon_path::center(s.from, .065f);
            auto b = neon_path::center(s.to, .065f);
            if (a.squaredlen() < path_range_squared || b.squaredlen() < path_range_squared) {
                const neon_path::trail_edge edge(a, b);
                const float opacity = float(1. - (time - s.time) / tail_fade_seconds);
                neon_path::trail(edge, edge.side, edge.side, s.distance, time, opacity, glow);
            }
        }
    }
    if (destination_pin && goal_ended >= 0 && time-goal_ended < .24)
        neon_path::destination(neon_path::center(fading_goal, .07f), time, float(1.-(time-goal_ended)/.24), glow);
}

void Syntropy_navigation::publish_render_path() {
    std::lock_guard<std::mutex> guard(render_mutex);
    render_state.store(static_cast<int>(state), std::memory_order_relaxed);
    if (current_path.found && !current_path.steps.empty()) {
        if (active_dimension != visual_dimension) passed_segments.clear();
        visual_dimension = active_dimension;
        goal_ended = -1.;
    } else if (!render_steps.empty() && state == route_state::reached && goal_ended < 0) {
        fading_goal = render_steps.back().feet;
        goal_ended = neon_path::now();
        // arrival can be reported a tick before the last path index advances
        const auto active = render_active.load(std::memory_order_relaxed);
        if (active > 0 && active == render_steps.size()-1 && render_distances.size() == render_steps.size())
            passed_segments.push_back({render_steps[active-1].feet, fading_goal, goal_ended, render_distances[active-1]});
    }
    if (current_path.found) {
        const auto& steps = current_path.steps;
        const bool same_geometry = render_steps.size() == steps.size() && render_distances.size() == steps.size() &&
            std::equal(render_steps.begin(), render_steps.end(), steps.begin(),
                [](const render_node& a, const auto& b) { return a.feet == b.feet; });
        // the overlay needs colors and positions, not a second copy of every mining list
        render_steps.resize(steps.size());
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto& step = steps[i];
            render_steps[i] = {step.feet, step.type, !step.to_break.empty(), step.has_place};
        }
        if (!same_geometry) {
            render_distances.assign(render_steps.size(), 0.f);
            for (std::size_t i = render_steps.size(); i > 1; --i) {
                const auto delta = render_steps[i-1].feet.sub(render_steps[i-2].feet);
                const neon_path::trail_edge edge({}, delta.CastTo<float>());
                render_distances[i-2] = render_distances[i-1] - edge.length();
            }
        }
    } else {
        render_steps.clear();
        render_distances.clear();
    }
    render_active.store(std::min(path_index, render_steps.size()), std::memory_order_release);
}

void Syntropy_navigation::on_level_render() {
    std::lock_guard<std::mutex> guard(render_mutex);
    // check the master switch before any draw, including selections and the saved checkpoint
    if (!render_enabled) return;
    auto* player = Game::getLocalPlayer();
    auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    if (!dimension) return;
    // rendering can see the new dimension before the command queue does
    if (selection_world) {
        if (dimension->type != selection_dimension ||
            reinterpret_cast<std::uintptr_t>(player->level) != selection_world) return;
    }
    const std::size_t active = render_active.load(std::memory_order_acquire);
    if (selection_render_box) {
        const auto& b = *selection_render_box;
        AABB box;
        box.lower = {float(b.min.x), float(b.min.y), float(b.min.z)};
        box.upper = {float(b.max.x)+1.f, float(b.max.y)+1.f, float(b.max.z)+1.f};
        render_batch::draw_box3d_filled(box, rgba(210, 169, 66, 0), rgba(210, 169, 66, 230));
        if (selection_render_target) {
            const auto& p = *selection_render_target;
            render_batch::draw_box3d_filled({{float(p.x), float(p.y), float(p.z)}, {float(p.x)+1.f, float(p.y)+1.f, float(p.z)+1.f}}, rgba(210, 169, 66, 26), rgba(245, 210, 96, 245));
        }
    }
    if (!render_path) return;
    const auto visual_state = static_cast<route_state>(render_state.load(std::memory_order_relaxed));
    const bool route_visible = dimension->type == visual_dimension && render_distances.size() == render_steps.size();
    const bool shared_pin = neon && route_visible && active<render_steps.size() && checkpoint && render_steps.back().feet == *checkpoint &&
        visual_state != route_state::reached && visual_state != route_state::failed && visual_state != route_state::idle;
    if (checkpoint && destination_pin && !shared_pin)
        neon_path::destination(neon_path::center(*checkpoint, .07f), neon_path::now(), 1.f, glow);
    if (!neon) {
        if (!route_visible) return;
        const auto first = std::max<std::size_t>(1, active);
        const auto end = std::min(render_steps.size(), first+visible_steps);
        for (auto i = first; i < end; ++i)
            if (neon_path::center(render_steps[i].feet, .065f).squaredlen() <= path_range_squared)
                render_step(render_steps[i], i == active);
        return;
    }
    const double time = neon_path::now();
    if (visual_state == route_state::reached && !render_steps.empty() && goal_ended < 0) {
        fading_goal = render_steps.back().feet;
        goal_ended = time;
    }
    draw_tail(time);
    if (active >= render_steps.size() || visual_state == route_state::failed || visual_state == route_state::idle ||
        visual_state == route_state::reached) return;
    if (!route_visible) return;

    const std::size_t first = std::max<std::size_t>(1, active);
    const auto end = std::min(render_steps.size(), first+visible_steps);
    std::optional<neon_path::trail_edge> previous;
    for (std::size_t i = first; i < end; ++i) {
        const auto& step = render_steps[i];
        const auto from = neon_path::center(render_steps[i-1].feet, .065f);
        const auto to = neon_path::center(step.feet, .065f);
        const neon_path::trail_edge edge(from, to);
        const float distance_squared = std::min(from.squaredlen(), to.squaredlen());
        if (distance_squared <= path_range_squared) {
            if (step.has_place || step.has_break || step.type == Syntropy_path::step_kind::jump_up || step.type == Syntropy_path::step_kind::gap_jump)
                render_step(step, i == active);
            if (distance_squared > ribbon_range_squared ||
                render_batch::quad3d_render_list.size() >= ribbon_vertex_budget) {
                // far steps only need a guide line, the animated ribbon costs more than it shows
                const float alpha = std::clamp((128.f-std::sqrt(distance_squared))/32.f, 0.f, 1.f);
                const rgba color(155, 105, 255, static_cast<std::uint8_t>(alpha*185.f));
                auto& lines = render_batch::line3d_render_list;
                lines.emplace_back(from.add(0, .038f, 0), color);
                lines.emplace_back(to.add(0, .038f, 0), color);
            } else {
                const auto entry = previous ? neon_path::corner_side(previous->side, edge.side) : edge.side;
                const auto exit = i+1 < end
                    ? neon_path::corner_side(edge.side, neon_path::sideways(render_steps[i+1].feet.sub(step.feet).CastTo<float>()))
                    : edge.side;
                // preserve full neon close to the player without building distant glow every frame
                neon_path::trail(edge, entry, exit, render_distances[i-1], time, 1.f, glow && distance_squared <= glow_range_squared);
                if (arrows && distance_squared <= arrow_range_squared)
                    neon_path::chevrons(edge, previous ? &*previous : nullptr, entry, exit, render_distances[i-1], time);
            }
        }
        previous = edge;
    }
    if (destination_pin) neon_path::destination(neon_path::center(render_steps.back().feet, .07f), time, 1.f, glow);
}
