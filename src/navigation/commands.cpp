#include "navigator.h"
#include "../client/preferences.h"

#include <cmath>
#include <string_view>

namespace {
void say(const std::string& text) {
    Game::DisplayClientMessage("[Syntropy] %s", text.c_str());
}

void save_settings() {
    if (!preferences::save()) say("couldn't save, this change lasts until the session ends");
}

bool require_world(LocalPlayer* player) {
    if (player && player->level && player->stateVector && player->getDimensionTypeComponent() &&
        Game::clientInstance && Game::clientInstance->getRegion()) return true;
    say("world isn't ready yet");
    return false;
}

std::string position_text(selection::position pos) {
    return std::to_string(pos.x) + " " + std::to_string(pos.y) + " " + std::to_string(pos.z);
}

// The player can exist before its coordinates are valid during a world switch.
std::optional<selection::position> position_at_feet(LocalPlayer* player) {
    if (!player || !player->stateVector) return {};
    const auto position = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : position.y;
    const bool bad_position = !std::isfinite(position.x) ||
        !std::isfinite(position.z) || !std::isfinite(feet);
    const bool outside_world = std::abs(position.x) > 30000000.f ||
        std::abs(position.z) > 30000000.f || feet < -65.f || feet > 320.f;
    if (bad_position || outside_world) return {};
    selection::position block{int(std::floor(position.x)), pathfinder::player_feet_y(player), int(std::floor(position.z))};
    if (!selection::bounds::between(block, block).valid()) return {};
    return block;
}
}

bool navigator::intercept_selection_command(const std::string& message) {
    if (!selection::recognized(message)) return false;
    queue_command(message);
    return true;
}

bool navigator::queue_command(const std::string& message) {
    auto* path = get();
    auto* player = Game::getLocalPlayer();
    auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    std::lock_guard lock(path->selection_command_mutex);
    if (message.size() > 256 || path->selection_commands.size() >= 16) {
        Game::DisplayClientMessage("[Syntropy] command too long or queue full");
        return false;
    }
    path->selection_commands.push_back({message, player ? reinterpret_cast<std::uintptr_t>(player->level) : 0,
                                       dimension ? dimension->type : -1});
    return true;
}

void navigator::finish_go_to(LocalPlayer* player, bool reached) {
    const auto target = goto_requested;
    const bool nearby = goto_approximate;
    if (reached && player) {
        const auto pos = player->getPos();
        if (nearby)
            Game::DisplayClientMessage("[Syntropy] reached %d %d %d, close to the requested %d %d %d",
                int(std::floor(pos.x)), pathfinder::player_feet_y(player), int(std::floor(pos.z)), target.x, target.y, target.z);
        else Game::DisplayClientMessage("[Syntropy] reached %d %d %d", target.x, target.y, target.z);
    } else Game::DisplayClientMessage("[Syntropy] route stopped before reaching %d %d %d", target.x, target.y, target.z);
    if (owns_navigation(this)) stop_route();
}

void navigator::on_selection_client_update() {
    auto* p = Game::getLocalPlayer();
    const auto world = p ? reinterpret_cast<std::uintptr_t>(p->level) : 0;
    const auto* dimension = p ? p->getDimensionTypeComponent() : nullptr;
    const int dim = dimension ? dimension->type : -1;
    if (selection_world && (world != selection_world || dim != selection_dimension)) {
        if (is_running()) {
            const bool had_selection = selection_running.load();
            stop_route(nullptr);
            selection_has_target = false;
            selection_executing = false;
            if (had_selection) selection_status = "selection canceled on world or dimension change";
        }
        selection1.reset();
        selection2.reset();
        selection_world = 0;
        selection_dimension = -1;
        {
            std::lock_guard lock(render_mutex);
            checkpoint.reset();
            selection_render_box.reset();
            selection_render_target.reset();
            passed_segments.clear();
            goal_ended = -1.;
            visual_dimension = -1;
        }
    }
    std::deque<queued_command> commands;
    {
        std::lock_guard lock(selection_command_mutex);
        commands.swap(selection_commands);
    }
    for (const auto& command : commands) {
        if (command.world == world && command.dimension == dim) execute_command(command.text, p);
        else Game::DisplayClientMessage("[Syntropy] dropped a command from the previous world");
    }
}

void navigator::execute_command(const std::string& message, LocalPlayer* player) {
    auto words = selection::words(message);
    if (words.empty()) return;
    if (words[0] == "syntropy") {
        say("#goto X Y Z | #goto status | #goto settings | #cancel");
        say("#sel 1/2 | #sel status/fill/pause/resume/cancel/clear | #cleararea");
        say("#checkpoint [X Y Z | go | show | clear] | #route | #follow camera [on/off/status]");
        return;
    }
    if (words[0] == "follow" && words.size() >= 2 && words[1] == "camera") {
        camera_command(words);
        return;
    }
    if (words[0] == "checkpoint") {
        checkpoint_command(words, player);
        return;
    }
    if (words[0] == "route") {
        visual_command(words);
        return;
    }
    if (words[0] == "goto") {
        goto_command(words, player);
        return;
    }
    if (words[0] == "sel" && words.size() > 1) {
        const auto sub = words[1];
        if (sub == "1" || sub == "2" || sub == "pos1" || sub == "pos2") {
            words.erase(words.begin());
            words[0] = (sub == "1" || sub == "pos1") ? "sel1" : "sel2";
        } else if (sub == "fill" || sub == "cancel" || sub == "pause" || sub == "resume") {
            words.erase(words.begin());
        }
    }
    if (words[0] == "cancel" && words.size() == 1) {
        if (selection_running) finish_selection("canceled by the player");
        else if (goto_running) {
            cancel_navigation(this);
            say("route canceled");
        } else say("no active job");
        return;
    }
    if ((words[0] == "pause" || words[0] == "resume") && words.size() == 1) {
        if (!selection_running) {
            say("no active selection job");
            return;
        }
        selection_paused = words[0] == "pause";
        stop_horizontal(player);
        reset_action(player);
        say(selection_paused ? "selection paused" : "selection resumed");
        return;
    }
    if (words[0] == "sel" && (words.size() == 1 || (words.size() == 2 && words[1] == "status"))) {
        say("P1: "+(selection1 ? position_text(*selection1) : "unset")+" | P2: "+(selection2 ? position_text(*selection2) : "unset"));
        if (selection1 && selection2) say("volume: "+std::to_string(selection::bounds::between(*selection1, *selection2).volume()));
        say(selection_status+(selection_running ? " | confirmed "+std::to_string(selection_done)+"/"+std::to_string(selection_cells.size()) : ""));
        if (!selection_cells.empty()) say(selection_diagnostics());
        return;
    }
    if (words[0] == "sel" && words.size() == 2 && words[1] == "clear") {
        if (selection_running) finish_selection("job canceled, selection cleared");
        selection1.reset();
        selection2.reset();
        {
            std::lock_guard lock(render_mutex);
            selection_render_box.reset();
        }
        say("selection cleared, blocks left in place");
        return;
    }
    if (!require_world(player)) return;
    if (words[0] == "sel1" || words[0] == "sel2") {
        if (selection_running) {
            say("cancel the current job before moving the corners");
            return;
        }
        const auto pos = words.size() == 1 ? position_at_feet(player) : selection::coordinates(words, 1);
        if (!pos) {
            say("use #sel 1 or #sel 2 [X Y Z] with whole numbers, Y from -64 to 319 and X/Z within +/-30000000");
            return;
        }
        if (words[0] == "sel1") selection1 = pos;
        else selection2 = pos;
        selection_world = reinterpret_cast<std::uintptr_t>(player->level);
        selection_dimension = player->getDimensionTypeComponent()->type;
        {
            std::lock_guard lock(render_mutex);
            selection_render_box = selection::bounds::between(selection1.value_or(*pos), selection2.value_or(*pos));
        }
        say(words[0]+" = "+position_text(*pos));
        return;
    }
    if (!player->playerInventory || !player->playerInventory->container || !player->gameMode) {
        say("inventory or game mode isn't ready yet");
        return;
    }
    const bool fill = words[0] == "fill";
    if ((fill && words.size() != 2) || (!fill && words[0] != "cleararea")) {
        say("use #sel 1/2 [X Y Z], #sel status/clear/fill/pause/resume/cancel or #cleararea");
        return;
    }
    if (selection_running || external_owner || is_running()) {
        say("stop the active job first");
        return;
    }
    if (!selection1 || !selection2) {
        say("set #sel 1 and #sel 2 first");
        return;
    }
    const auto box = selection::bounds::between(*selection1, *selection2);
    if (!box.valid()) {
        say("selection out of range, max 32768 blocks, up to 256 on each horizontal axis and Y from -64 to 319");
        return;
    }
    const auto clear = fill ? std::optional<selection::clear_options>{{selection::visit_order::layers, box}}
                            : selection::parse_clear_options(words, box);
    if (!clear) {
        say("use #cleararea, #cleararea layers [top Y [bottom Y]], #cleararea nearest or #cleararea random");
        return;
    }
    const auto block = fill ? selection::block_name(words[1]) : std::string{};
    begin_selection(player, *clear, fill, block);
}

void navigator::camera_command(const std::vector<std::string>& words) {
    if (words.size() == 3 && words[2] == "status") {
        say(face_movement ? Game::followCameraStatus() : "camera follow is off");
        return;
    }
    const bool previous = face_movement;
    if (words.size() == 2) face_movement = true;
    else if (words.size() == 3 && (words[2] == "on" || words[2] == "off")) face_movement = words[2] == "on";
    else {
        say("use #follow camera or #follow camera on/off/status");
        return;
    }
    say(face_movement ? "camera follow is on for first-person travel and mining" : "camera follow is off");
    if (previous != face_movement) save_settings();
}

void navigator::goto_command(const std::vector<std::string>& words, LocalPlayer* player) {
    const std::string_view option = words.size() > 1 ? std::string_view(words[1]) : std::string_view{};
    if (option == "status" && words.size() == 2) {
        if (!goto_running) {
            say("no active destination");
            return;
        }
        if (state == route_state::paused) {
            if (route_search) say("game paused movement, search stopped at "+std::to_string(route_search->expanded_nodes())+" nodes");
            else say("game paused movement");
            return;
        }
        if (resyncing) say("waiting for the player position to settle");
        else if (mine_active) say("mining through the obstruction");
        else if (route_search) say(std::string(current_path.found ? "walking and searching" : "searching from the current position")+
            ", "+std::to_string(route_search->expanded_nodes())+" nodes checked");
        else if (retry_delay && current_path.unloaded_edge) say("waiting for the next chunk from the server");
        else if (state == route_state::waiting || state == route_state::no_path || state == route_state::stuck) say("waiting to resume the route");
        else if (surfacing) say("looking for air or a way out of the water");
        else say("following the route to "+position_text({goto_requested.x, goto_requested.y, goto_requested.z}));
        return;
    }
    if (option == "radius") {
        if (words.size() == 2) {
            say("search radius: "+std::to_string(search_chunks)+" chunks");
            return;
        }
        int chunks = 0;
        if (words.size() != 3 || !selection::integer(words[2], chunks) || chunks < 2 || chunks > pathfinder::max_radius / 16) {
            say("use #goto radius with a value from 2 to 12 chunks");
            return;
        }
        search_chunks = chunks;
        say("search radius for the next #goto: "+std::to_string(chunks)+" chunks");
        save_settings();
        return;
    }

    if (option == "settings") {
        if (words.size() != 2) {
            say("use #goto settings or #goto swim/parkour/waterdrop on/off");
            return;
        }
        say(std::string("swim ") + (allow_swim ? "on" : "off") +
            " | parkour " + (allow_parkour ? "on" : "off") +
            " | water drop " + (allow_water_drop ? "on" : "off") +
            " | radius " + std::to_string(search_chunks) + " chunks (#goto radius)");
        return;
    }
    const std::pair<std::string_view, bool*> toggles[] = {
        {"swim", &allow_swim}, {"parkour", &allow_parkour}, {"waterdrop", &allow_water_drop}
    };
    for (const auto& [name, setting] : toggles) {
        if (option != name) continue;
        if (words.size() == 3 && (words[2] == "on" || words[2] == "off")) {
            *setting = words[2] == "on";
            save_settings();
            say(words[1] + " " + words[2] + " for the next #goto");
        } else {
            say("use #goto settings or #goto swim/parkour/waterdrop on/off");
        }
        return;
    }
    if (option == "cancel" && words.size() == 2) {
        if (goto_running) {
            cancel_navigation(this);
            say("route canceled");
        }
        else say("no active destination");
        return;
    }
    if (!require_world(player)) return;
    const auto position = selection::coordinates(words, 1);
    if (!position) {
        say("use three integers, like #goto -120 +64 0");
        return;
    }
    start_goto(player, *position);
}

void navigator::start_goto(LocalPlayer* player, selection::position destination) {
    const auto target = world_pos(destination);
    if (selection_running || (external_owner && external_owner != this)) {
        say("another job owns navigation");
        return;
    }
    if (goto_running && goto_requested == target && goto_chunks == search_chunks &&
        external_request.swim == allow_swim && goto_parkour == allow_parkour &&
        goto_water_drop == (allow_water_drop && allow_swim) && external_request.sprint == sprint && external_request.speed == move_speed) {
        say("already following a route to those coordinates");
        return;
    }
    navigation_request request;
    request.goal = pathfinder::make_block_goal(target);
    request.goal.type = pathfinder::goal_kind::coordinates;
    request.speed = move_speed;
    request.sprint = sprint;
    request.break_blocks = true;
    request.swim = allow_swim;
    request.walk_on_shulkers = true;
    request.smooth_waypoint_execution = true;
    if (!request_navigation(this, request)) {
        say("couldn't start the route");
        return;
    }
    goto_requested = request.goal.target;
    goto_parkour = allow_parkour;
    goto_water_drop = allow_water_drop && request.swim;
    goto_chunks = search_chunks;
    goto_running = true;
    goto_approximate = false;
    selection_world = reinterpret_cast<std::uintptr_t>(player->level);
    selection_dimension = player->getDimensionTypeComponent()->type;
    say("heading to " + position_text(destination) + ", use #goto cancel to stop");
}

void navigator::checkpoint_command(const std::vector<std::string>& words, LocalPlayer* player) {
    auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    if (!player || !player->level || !player->stateVector || !dimension) {
        Game::DisplayClientMessage("[Syntropy] join a world to use a checkpoint");
        return;
    }

    if (words.size() == 2 && words[1] == "clear") {
        {
            std::lock_guard lock(render_mutex);
            checkpoint.reset();
        }
        Game::DisplayClientMessage("[Syntropy] checkpoint cleared");
        return;
    }

    if (words.size() == 2 && (words[1] == "show" || words[1] == "go")) {
        std::optional<BlockPos> target;
        {
            std::lock_guard lock(render_mutex);
            target = checkpoint;
        }
        if (!target) {
            Game::DisplayClientMessage("[Syntropy] no checkpoint set");
            return;
        }
        const selection::position pos{target->x, target->y, target->z};
        if (words[1] == "go") {
            if (require_world(player)) start_goto(player, pos);
        } else {
            Game::DisplayClientMessage("[Syntropy] Checkpoint %s", position_text(pos).c_str());
        }
        return;
    }

    const auto pos = words.size() == 1 ? position_at_feet(player) : selection::coordinates(words, 1);
    if (!pos) {
        Game::DisplayClientMessage("[Syntropy] use #checkpoint [X Y Z | go | show | clear] with a valid position");
        return;
    }
    selection_world = reinterpret_cast<std::uintptr_t>(player->level);
    selection_dimension = dimension->type;
    {
        std::lock_guard lock(render_mutex);
        checkpoint = world_pos(*pos);
    }
    Game::DisplayClientMessage("[Syntropy] checkpoint set at %s", position_text(*pos).c_str());
}

void navigator::visual_command(const std::vector<std::string>& words) {
    if (words.size() == 1) {
        auto state = [](bool enabled) { return enabled ? "on" : "off"; };
        Game::DisplayClientMessage("[Syntropy] #route visible/neon/arrows/glow/fade/pin on/off");
        Game::DisplayClientMessage("[Syntropy] visible %s | neon %s | arrows %s | glow %s | fade %s | pin %s",
            state(render_path), state(neon), state(arrows), state(glow), state(fade_visited), state(destination_pin));
        return;
    }
    if (words.size() == 3 && (words[2] == "on" || words[2] == "off")) {
        const std::pair<std::string_view, bool*> options[] = {
            {"visible", &render_path}, {"neon", &neon}, {"arrows", &arrows},
            {"glow", &glow}, {"fade", &fade_visited}, {"pin", &destination_pin}
        };
        for (auto [name, setting] : options) {
            if (words[1] != name) continue;
            {
                std::lock_guard lock(render_mutex);
                *setting = words[2] == "on";
            }
            Game::DisplayClientMessage("[Syntropy] %s %s", words[1].c_str(), words[2].c_str());
            save_settings();
            return;
        }
    }
    Game::DisplayClientMessage("[Syntropy] use #route to see its settings");
}
