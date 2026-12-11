#include "navigator.h"
#include <json.hpp>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <type_traits>

template <class Visitor>
void navigator::visit_settings(Visitor visit) {
    // Existing settings files use both English and Spanish keys.
    visit("Render Path", render_path, false, true);
    visit("Ruta neón", neon, false, true);
    visit("Flechas animadas", arrows, false, true);
    visit("Brillo de ruta", glow, false, true);
    visit("Desvanecer pasos", fade_visited, false, true);
    visit("Pin de destino", destination_pin, false, true);
    visit("Render Alpha", render_alpha, 10, 120);
    visit("Surface Swim", allow_swim, false, true);
    visit("Parkour", allow_parkour, false, true);
    visit("Salto al agua", allow_water_drop, false, true);
    visit("Sprint", sprint, false, true);
    visit("Move Speed", move_speed, .25f, 1.25f);
    visit("Search Budget ms", search_budget_ms, 1, 20);
    visit("Search Radius", search_radius, 6, 32);
    visit("GoTo chunks", search_chunks, 2, pathfinder::max_radius/16);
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

void navigator::on_load_config(void* data) {
    if (!data) return;
    const auto& config = *static_cast<nlohmann::json*>(data);
    allow_swim = allow_parkour = true;
    auto section = config.find("Syntropy");
    if (section == config.end() || !section->is_object()) return;
    // Profiles predating version 1 saved swimming and parkour as false by default.
    const auto version = section->find("Traversal Defaults Version");
    const bool old_traversal = version == section->end() || !version->is_number_integer() || *version < 1;
    visit_settings([&](const char* key, auto& value, auto low, auto high) {
        if (old_traversal && (std::string_view(key) == "Surface Swim" || std::string_view(key) == "Parkour")) return;
        using T = std::decay_t<decltype(value)>;
        const auto it = section->find(key);
        if (it == section->end()) return;
        if constexpr (std::is_same_v<T, bool>) {
            if (it->is_boolean()) value = it->get<bool>();
        } else if (it->is_number()) {
            double n = it->get<double>();
            if (std::isfinite(n)) value = static_cast<T>(std::clamp(n, double(low), double(high)));
        }
    });
}

void navigator::on_save_config(void* data) {
    if (!data) return;
    auto& section = (*static_cast<nlohmann::json*>(data))["Syntropy"];
    section["Traversal Defaults Version"] = 1;
    visit_settings([&](const char* key, auto value, auto, auto) { section[key] = value; });
}
