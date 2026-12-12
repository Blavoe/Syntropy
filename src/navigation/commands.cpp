#include "syntropy_navigation.h"
#include "../client/preferences.h"

#include <cmath>
#include <string_view>

namespace {
void say(const std::string& text) {
    Game::DisplayClientMessage("%s", text.c_str());
}

void save_settings() {
    if (!preferences::save()) say("couldnt save, this change lasts until the session ends");
}

bool require_world(LocalPlayer* player) {
    if (player && player->level && player->stateVector && player->getDimensionTypeComponent() &&
        Game::clientInstance && Game::clientInstance->getRegion()) return true;
    say("world isnt ready yet");
    return false;
}

std::string position_text(selection::position pos) {
    return std::to_string(pos.x) + " " + std::to_string(pos.y) + " " + std::to_string(pos.z);
}

// the player can exist before its position is ready during a world switch
std::optional<selection::position> position_at_feet(LocalPlayer* player) {
    if (!player || !player->stateVector) return {};
    const auto position = player->getPos();
    const float feet = player->aabbShape ? player->aabbShape->aabb.lower.y : position.y;
    const bool bad_position = !std::isfinite(position.x) ||
        !std::isfinite(position.z) || !std::isfinite(feet);
    const bool outside_world = std::abs(position.x) > 30000000.f ||
        std::abs(position.z) > 30000000.f || feet < -65.f || feet > 320.f;
    if (bad_position || outside_world) return {};
    selection::position block{int(std::floor(position.x)), Syntropy_path::player_feet_y(player), int(std::floor(position.z))};
    if (!selection::bounds::between(block, block).valid()) return {};
    return block;
}
}

bool Syntropy_navigation::intercept_selection_command(const std::string& message) {
    if (!selection::recognized(message)) return false;
    queue_command(message);
    return true;
}

bool Syntropy_navigation::queue_command(const std::string& message) {
    auto* path = get();
    auto* player = Game::getLocalPlayer();
    auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    // commands keep their world so an old request cant run after a dimension switch
    std::lock_guard lock(path->selection_command_mutex);
    if (message.size() > 256 || path->selection_commands.size() >= 16) {
        Game::DisplayClientMessage("command too long or queue full");
        return false;
    }
    path->selection_commands.push_back({message, player ? reinterpret_cast<std::uintptr_t>(player->level) : 0,
                                       dimension ? dimension->type : -1});
    return true;
}

void Syntropy_navigation::finish_go_to(LocalPlayer* player, bool reached) {
    // release movement before reporting arrival, repeated ticks shouldnt announce it again
    if (!goto_running.exchange(false)) return;
    if (external_owner == this) stop_route(player);
    say(reached ? "Path complete" : "path stopped before reaching the destination");
}

void Syntropy_navigation::on_selection_client_update() {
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
        else Game::DisplayClientMessage("dropped a command from the previous world");
    }
}

void Syntropy_navigation::execute_command(const std::string& message, LocalPlayer* player) {
    auto words = selection::words(message);
    if (words.empty()) return;
    if (words[0] == "syntropy") {
        say("#goto X Y Z | #goto status/stats/settings | #goto nodes [limit] | #cancel");
        say("#sel 1/2 | #sel status/fill/pause/resume/cancel/clear | #cleararea");
        say("#checkpoint [X Y Z | go | show | clear] | #render on/off | #route | #follow camera [on/off/status]");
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
    if (words[0] == "render") {
        render_command(words);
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
        say("inventory or game mode isnt ready yet");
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

void Syntropy_navigation::camera_command(const std::vector<std::string>& words) {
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

void Syntropy_navigation::goto_command(const std::vector<std::string>& words, LocalPlayer* player) {
    const std::string_view option = words.size() > 1 ? std::string_view(words[1]) : std::string_view{};
    if ((option == "stats" || option == "diagnostics") && words.size() == 2) {
        const auto main = route_search ? route_search->statistics() : last_search_stats;
        const auto walk = walking_search ? walking_search->statistics() : last_walk_stats;
        const auto show = [&](const char* name, const Syntropy_path::search_statistics& stats) {
            const auto label = std::string(name);
            say(label+": "+std::to_string(stats.expanded_nodes)+" expanded, "+std::to_string(stats.discovered_nodes)+
                " discovered, "+std::to_string(stats.open_nodes)+" open, peak "+std::to_string(stats.peak_open_nodes));
            say(label+": "+Syntropy_path::stop_name(stats.reason)+", "+std::to_string(int(stats.search_ms))+" ms search work, "+
                std::to_string(stats.reopened_nodes)+" reopened, "+std::to_string(stats.pruned_nodes)+" cost prunes, "+
                std::to_string(stats.frontier_candidates)+" frontier candidates, "+std::to_string(stats.block_reads)+" block reads");
        };
        show("search", main);
        if (walking_search || walk.expanded_nodes || walk.reason != Syntropy_path::search_stop::searching) show("walk comparison", walk);
        say(route_decision+" | node limit "+std::to_string(goto_running ? goto_node_limit : search_node_limit));
        return;
    }
    if (option == "nodes") {
        if (words.size() == 2) {
            say("node limit for the next #goto: "+std::to_string(search_node_limit));
            return;
        }
        int limit = 0;
        if (words.size() != 3 || !selection::integer(words[2], limit) || limit < 4096 || limit > Syntropy_path::max_search_nodes) {
            say("use #goto nodes with a value from 4096 to 1048576");
            return;
        }
        search_node_limit = limit;
        save_settings();
        say("node limit for the next #goto: "+std::to_string(limit));
        return;
    }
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
        else if (walking_search) say("comparing a walk before mining, "+std::to_string(walking_search->expanded_nodes())+" states expanded");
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
        if (words.size() != 3 || !selection::integer(words[2], chunks) || chunks < 2 || chunks > Syntropy_path::max_radius / 16) {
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
            " | radius " + std::to_string(search_chunks) + " chunks (#goto radius)" +
            " | node limit " + std::to_string(search_node_limit) + " (#goto nodes)");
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

void Syntropy_navigation::start_goto(LocalPlayer* player, selection::position destination) {
    const auto target = world_pos(destination);
    if (selection_running || (external_owner && external_owner != this)) {
        say("another job owns navigation");
        return;
    }
    if (goto_running && goto_requested == target && goto_chunks == search_chunks && goto_node_limit == search_node_limit &&
        external_request.swim == allow_swim && goto_parkour == allow_parkour &&
        goto_water_drop == (allow_water_drop && allow_swim) && external_request.sprint == sprint && external_request.speed == move_speed) {
        say("already following a route to those coordinates");
        return;
    }
    navigation_request request;
    request.goal = Syntropy_path::make_block_goal(target);
    request.goal.type = Syntropy_path::goal_kind::coordinates;
    request.speed = move_speed;
    request.sprint = sprint;
    request.break_blocks = true;
    request.swim = allow_swim;
    request.walk_on_shulkers = true;
    request.smooth_waypoint_execution = true;
    if (!request_navigation(this, request)) {
        say("couldnt start the route");
        return;
    }
    goto_requested = request.goal.target;
    goto_parkour = allow_parkour;
    goto_water_drop = allow_water_drop && request.swim;
    goto_chunks = search_chunks;
    goto_node_limit = search_node_limit;
    goto_running = true;
    selection_world = reinterpret_cast<std::uintptr_t>(player->level);
    selection_dimension = player->getDimensionTypeComponent()->type;
    say("heading to " + position_text(destination) + ", use #goto cancel to stop");
}

void Syntropy_navigation::checkpoint_command(const std::vector<std::string>& words, LocalPlayer* player) {
    auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    if (!player || !player->level || !player->stateVector || !dimension) {
        Game::DisplayClientMessage("join a world to use a checkpoint");
        return;
    }

    if (words.size() == 2 && words[1] == "clear") {
        {
            std::lock_guard lock(render_mutex);
            checkpoint.reset();
        }
        Game::DisplayClientMessage("checkpoint cleared");
        return;
    }

    if (words.size() == 2 && (words[1] == "show" || words[1] == "go")) {
        std::optional<BlockPos> target;
        {
            std::lock_guard lock(render_mutex);
            target = checkpoint;
        }
        if (!target) {
            Game::DisplayClientMessage("no checkpoint set");
            return;
        }
        const selection::position pos{target->x, target->y, target->z};
        if (words[1] == "go") {
            if (require_world(player)) start_goto(player, pos);
        } else {
            Game::DisplayClientMessage("Checkpoint %s", position_text(pos).c_str());
        }
        return;
    }

    const auto pos = words.size() == 1 ? position_at_feet(player) : selection::coordinates(words, 1);
    if (!pos) {
        Game::DisplayClientMessage("use #checkpoint [X Y Z | go | show | clear] with a valid position");
        return;
    }
    selection_world = reinterpret_cast<std::uintptr_t>(player->level);
    selection_dimension = dimension->type;
    {
        std::lock_guard lock(render_mutex);
        checkpoint = world_pos(*pos);
    }
    Game::DisplayClientMessage("checkpoint set at %s", position_text(*pos).c_str());
}

void Syntropy_navigation::render_command(const std::vector<std::string>& words) {
    const bool status = words.size() == 1 || (words.size() == 2 && words[1] == "status");
    if (!status && (words.size() != 2 || (words[1] != "on" && words[1] != "off"))) {
        say("use #render on/off or #render status");
        return;
    }
    bool changed = false, enabled;
    {
        std::lock_guard lock(render_mutex);
        // this switch hides every overlay without changing the route or its visual options
        if (!status) {
            const bool requested = words[1] == "on";
            changed = render_enabled != requested;
            render_enabled = requested;
        }
        enabled = render_enabled;
    }
    say(enabled ? "render on" : "render off");
    if (changed) save_settings();
}

void Syntropy_navigation::visual_command(const std::vector<std::string>& words) {
    if (words.size() == 1) {
        auto state = [](bool enabled) { return enabled ? "on" : "off"; };
        Game::DisplayClientMessage("#route visible/neon/arrows/glow/fade/pin on/off");
        Game::DisplayClientMessage("visible %s | neon %s | arrows %s | glow %s | fade %s | pin %s",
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
            Game::DisplayClientMessage("%s %s", words[1].c_str(), words[2].c_str());
            save_settings();
            return;
        }
    }
    Game::DisplayClientMessage("use #route to see its settings");
}
