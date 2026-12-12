#include "syntropy_navigation.h"
#include <json.hpp>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <type_traits>

namespace {
constexpr std::pair<std::string_view, const char*> legacy_settings[] = {
    {"Neon Path", "Ruta neón"}, {"Animated Arrows", "Flechas animadas"},
    {"Path Glow", "Brillo de ruta"}, {"Fade Visited", "Desvanecer pasos"},
    {"Destination Pin", "Pin de destino"}, {"Water Drop", "Salto al agua"}
};
}

template <class Visitor>
void Syntropy_navigation::visit_settings(Visitor visit) {
    visit("Render Enabled", render_enabled, false, true);
    visit("Render Path", render_path, false, true);
    visit("Neon Path", neon, false, true);
    visit("Animated Arrows", arrows, false, true);
    visit("Path Glow", glow, false, true);
    visit("Fade Visited", fade_visited, false, true);
    visit("Destination Pin", destination_pin, false, true);
    visit("Render Alpha", render_alpha, 10, 120);
    visit("Surface Swim", allow_swim, false, true);
    visit("Parkour", allow_parkour, false, true);
    visit("Water Drop", allow_water_drop, false, true);
    visit("Sprint", sprint, false, true);
    visit("Move Speed", move_speed, .25f, 1.25f);
    visit("Search Budget ms", search_budget_ms, 1, 20);
    visit("Search Node Limit", search_node_limit, 4096, Syntropy_path::max_search_nodes);
    visit("Search Radius", search_radius, 6, 32);
    visit("GoTo chunks", search_chunks, 2, Syntropy_path::max_radius/16);
    visit("Max Nodes", max_nodes, 500, 10000);
    visit("Recalc Ticks", recalc_ticks, 2, 30);
    visit("Diagonal", allow_diagonal, false, true);
    visit("Step Up", allow_step_up, false, true);
    visit("Step Down", allow_step_down, false, true);
    visit("Center Turns", center_turns, false, true);
    visit("Safe Bedrock Turns", safe_bedrock_turns, false, true);
    visit("Face Movement", face_movement, false, true);
    visit("Analog Strafe", analog_strafe, false, true);
    visit("Invert Strafe", invert_strafe, false, true);
    visit("Turn Pause", turn_pause_ticks, 0, 5);
    visit("Center Timeout", center_timeout_ticks, 5, 60);
    visit("Rubberband Guard", rubberband_guard, false, true);
    visit("Resync Pause", resync_pause_ticks, 4, 30);
    visit("Resync Limit", resync_retry_limit, 2, 8);
}

void Syntropy_navigation::on_load_config(void* data) {
    if (!data) return;
    std::lock_guard lock(render_mutex);
    const auto& config = *static_cast<nlohmann::json*>(data);
    render_enabled = true;
    allow_swim = allow_parkour = true;
    auto section = config.find("Syntropy");
    if (section == config.end() || !section->is_object()) return;
    // old profiles saved swimming and parkour as off before these were ready
    const auto version = section->find("Traversal Defaults Version");
    const bool old_traversal = version == section->end() || !version->is_number_integer() || *version < 1;
    visit_settings([&](const char* key, auto& value, auto low, auto high) {
        if (old_traversal && (std::string_view(key) == "Surface Swim" || std::string_view(key) == "Parkour")) return;
        using T = std::decay_t<decltype(value)>;
        auto it = section->find(key);
        // read old labels once, english keys take priority if both are present
        if (it == section->end()) {
            for (const auto& [current, old] : legacy_settings) {
                if (current != key) continue;
                it = section->find(old);
                break;
            }
        }
        if (it == section->end()) return;
        if constexpr (std::is_same_v<T, bool>) {
            if (it->is_boolean()) value = it->get<bool>();
        } else if (it->is_number()) {
            double n = it->get<double>();
            if (std::isfinite(n)) value = static_cast<T>(std::clamp(n, double(low), double(high)));
        }
    });
}

void Syntropy_navigation::on_save_config(void* data) {
    if (!data) return;
    std::lock_guard lock(render_mutex);
    auto& section = (*static_cast<nlohmann::json*>(data))["Syntropy"];
    section["Traversal Defaults Version"] = 1;
    visit_settings([&](const char* key, auto value, auto, auto) { section[key] = value; });
    for (const auto& [current, old] : legacy_settings) section.erase(old);
}
