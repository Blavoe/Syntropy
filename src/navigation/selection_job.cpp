#include "syntropy_navigation.h"

#include <chrono>
#include <cmath>
#include <map>
#include <random>

namespace {
using cell_state = selection::cell_state;
constexpr int selection_scan_budget = 128;
constexpr unsigned int max_repair_passes = 3;

bool matches_fill_block(ItemStack* stack, const std::string& block) {
    return inventory_util::isValid(stack) && stack->mCount > 0 && stack->isBlock() && stack->item.get() &&
           selection::block_name(stack->item.get()->getrawName()) == block;
}

// air alone doesnt prove the chunk is loaded
class observed_chunks {
public:
    observed_chunks(BlockSource* region, LocalPlayer* player, int dim) : region(region), dimension(dim) {
        const auto p = player->getPos();
        seen[{Syntropy_path::chunk_of(int(std::floor(p.x))), Syntropy_path::chunk_of(int(std::floor(p.z)))}] = true;
        player_y = Syntropy_path::player_feet_y(player);
    }

    bool can_confirm_air(const BlockPos& pos) {
        const auto key = std::pair{Syntropy_path::chunk_of(pos.x), Syntropy_path::chunk_of(pos.z)};
        if (const auto it = seen.find(key); it != seen.end()) return it->second;
        const bool loaded = Syntropy_path::chunk_has_terrain(region, pos, player_y, dimension);
        seen.emplace(key, loaded);
        return loaded;
    }

private:
    BlockSource* region;
    int dimension, player_y;
    std::map<std::pair<int, int>, bool> seen;
};
}

void Syntropy_navigation::begin_selection(LocalPlayer* player, const selection::clear_options& options,
                                bool fill, const std::string& requested) {
    const auto& box = options.box;
    if (fill) {
        int slot = 0;
        while (slot < 36 && !matches_fill_block(inventory_util::getItem(slot), requested)) ++slot;
        if (slot == 36) {
            Game::DisplayClientMessage("block missing from inventory, use a block ID like #sel fill cobblestone");
            return;
        }
    }
    navigation_request request;
    request.goal = Syntropy_path::make_interact_goal(world_pos(box.at(0, !fill)), 4.f);
    request.break_blocks = true;
    request.place_blocks = false;
    request.sprint = false;
    request.smooth_waypoint_execution = true;

    if (!request_navigation(this, request)) {
        Game::DisplayClientMessage("couldnt reserve navigation");
        return;
    }
    selection_box = box;
    selection_block = requested;
    selection_fill = fill;
    selection_verify = false;
    selection_mode = options.order;
    selection_layer = 0;
    selection_layer_audit = false;
    selection_layer_size = box.layer_size();
    last_order_position.reset();
    selection_cells.assign(std::size_t(box.volume()), cell_state::pending);
    const auto feet = player->getPos();
    selection_order = selection::layer_order(box, feet.x, feet.z);
    if (selection_mode == selection::visit_order::random) {
        std::mt19937 generator(unsigned(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::shuffle(selection_order.begin(), selection_order.end(), generator);
    }
    selection_cursor = selection_done = selection_pass_done = 0;
    selection_pass = selection_stable = selection_target_ticks = 0;
    selection_has_target = false;
    selection_paused = false;
    selection_running = true;
    selection_audit_sweeps = selection_repair_passes = 0;
    selection_scan_reads = selection_reopened = selection_peak_micros = 0;
    selection_status = fill ? "filling with "+requested : "clearing selection";
    Game::DisplayClientMessage("%s | %zu blocks, use #sel cancel to stop",
                               selection_status.c_str(), selection_cells.size());
}

void Syntropy_navigation::finish_selection(const std::string& message) {
    selection_status = message+" | confirmed "+std::to_string(selection_done)+"/"+std::to_string(selection_cells.size());
    selection_running = false;
    selection_executing = false;
    selection_has_target = false;
    {
        std::lock_guard lock(render_mutex);
        selection_render_target.reset();
    }
    if (external_owner == this) stop_route();
    Game::DisplayClientMessage("%s", selection_status.c_str());
    Game::DisplayClientMessage("%s", selection_diagnostics().c_str());
}

void Syntropy_navigation::set_selection_cell(std::size_t index, cell_state value) {
    auto& previous = selection_cells[index];
    if (previous == value) return;
    if (previous == cell_state::observed_complete) {
        --selection_done;
        ++selection_reopened;
    }
    if (value == cell_state::observed_complete) ++selection_done;
    previous = value;
}

std::string Syntropy_navigation::selection_diagnostics() const {
    const auto deferred = std::size_t(std::count(selection_cells.begin(), selection_cells.end(), cell_state::deferred));
    return "pending="+std::to_string(selection_cells.size()-selection_done-deferred)+
        " deferred="+std::to_string(deferred)+" scan_reads="+std::to_string(selection_scan_reads)+
        " audits="+std::to_string(selection_audit_sweeps)+" repairs="+std::to_string(selection_repair_passes)+
        " reopened="+std::to_string(selection_reopened)+" selector_peak_us="+std::to_string(selection_peak_micros);
}
void Syntropy_navigation::selection_action_blocked(LocalPlayer* p) {
    if (!selection_executing) {
        if (path_index<current_path.steps.size()) recover(p, current_path.steps[path_index].feet);
        else {
            reset_action(p);
            force_recalc = true;
        }
        return;
    }
    set_selection_cell(selection_target, cell_state::deferred);
    selection_has_target = false;
    reset_action(p);
    selection_status = "pending, action unsafe, block protected or change unconfirmed";
}

bool Syntropy_navigation::selection_place(LocalPlayer* p, BlockSource* region, const BlockPos& pos) {
    Block* block = region->getBlock(pos);
    if (Syntropy_path::normalized_block_name(block) == selection_block) return true;
    if (!place_active || !(place_target == pos)) {
        reset_action(p);
        place_active = true;
        place_target = pos;
    }
    if (++action_ticks > 160 || (action_attempts >= 3 && confirm_ticks == 0)) {
        selection_action_blocked(p);
        return false;
    }
    if (confirm_ticks > 0) {
        --confirm_ticks;
        return false;
    }
    int slot = -1, source = -1, empty = -1;
    if (awaiting_tool) {
        // dont send another swap while the first pair of cells is still settling
        if (inventory_util::stack_at(tool_slot) != tool_swap_source ||
            inventory_util::stack_at(tool_source_slot) != tool_swap_destination) {
            if (--swap_wait <= 0) finish_selection("job incomplete, inventory didnt apply the fill block move");
            return false;
        }
        awaiting_tool = false;
    }
    for (int i = 0; i < 36; ++i) {
        auto* stack = inventory_util::getItem(i);
        if (i < 9 && (!inventory_util::isValid(stack) || stack->mCount == 0)) empty = i;
        if (matches_fill_block(stack, selection_block)) {
            if (i < 9) {
                slot = i;
                break;
            }
            source = i;
        }
    }
    if (slot < 0) {
        if (source >= 9 && empty >= 0) {
            tool_source_slot = source;
            tool_slot = empty;
            tool_swap_source = inventory_util::stack_at(source);
            tool_swap_destination = inventory_util::stack_at(empty);
            awaiting_tool = inventory_util::swap_item(uint8_t(source), uint8_t(empty));
            swap_wait = 40;
            if (!awaiting_tool) finish_selection("job incomplete, cant move the fill blocks");
            return false;
        }
        finish_selection(source < 0 ? "out of fill blocks" : "need an empty hotbar slot for the fill blocks");
        return false;
    }
    if (original_slot < 0 && p->playerInventory) original_slot = p->playerInventory->selectedSlot;
    if (!place_hand.begin(slot)) {
        selection_action_blocked(p);
        return false;
    }
    const auto hand = place_hand.poll();
    if (hand == inventory_util::hand_state::changed) original_slot = -1;
    if (hand == inventory_util::hand_state::changed || hand == inventory_util::hand_state::failed) {
        selection_action_blocked(p);
        return false;
    }
    state = route_state::placing;
    if (hand != inventory_util::hand_state::ready) return false;
    aim_at(p, pos);
    if (player_util::try_place_block(pos)) p->swing();
    ++action_attempts;
    confirm_ticks = 10;
    return false;
}

bool Syntropy_navigation::tick_selection(LocalPlayer* p, BlockSource* region) {
    if (!selection_running) return false;

    const auto began = std::chrono::steady_clock::now();
    struct scan_timer {
        std::uint64_t& peak;
        std::chrono::steady_clock::time_point start;
        ~scan_timer() {
            const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
            peak = std::max(peak, static_cast<std::uint64_t>(micros));
        }
    } timing{selection_peak_micros, began};
    if (!p->playerInventory || !p->playerInventory->container || !p->gameMode) {
        finish_selection("job incomplete, lost access to inventory or game mode");
        return true;
    }
    if (selection_paused) {
        stop_horizontal(p);
        reset_action(p);
        state = route_state::paused;
        return true;
    }
    if (state == route_state::failed) {
        finish_selection("job incomplete, navigation failed");
        return true;
    }
    auto matches = [&](Block* b) { return selection_fill ? Syntropy_path::normalized_block_name(b) == selection_block : Syntropy_path::is_air_like(b); };
    if (!selection_has_target) {
        stop_horizontal(p);

        const bool layers = strict_layers() && !selection_verify;
        const auto begin = layers ? selection_layer*selection_layer_size : 0;
        const auto end = layers ? begin+selection_layer_size : selection_cells.size();
        const bool auditing = selection_verify || selection_layer_audit;
        if (!auditing && selection_mode == selection::visit_order::nearest) {
            const auto eye = p->getPos();
            const selection::position feet{int(std::floor(eye.x)), Syntropy_path::player_feet_y(p), int(std::floor(eye.z))};
            if (!last_order_position || feet != *last_order_position) {
                auto distance = [&](std::size_t i) {
                    const auto cell = selection_box.at(i, true);
                    const double dx = double(cell.x-feet.x), dy = double(cell.y-feet.y), dz = double(cell.z-feet.z);
                    return dx*dx+dy*dy+dz*dz;
                };
                std::sort(selection_order.begin()+selection_cursor, selection_order.end(), [&](auto a, auto b) {
                    const auto x = distance(a), y = distance(b);
                    return x == y ? a<b : x<y;
                });
                last_order_position = feet;
            }
        }
        observed_chunks observed(region, p, selection_dimension);
        for (int n = 0; n<selection_scan_budget && selection_cursor<end; ++n, ++selection_cursor) {
            const auto cell_index = selection_order.empty() ? selection_cursor : selection_order[selection_cursor];
            if (!auditing && selection_cells[cell_index] != cell_state::pending) continue;
            const auto pos = world_pos(selection_box.at(cell_index, !selection_fill));
            auto* b = region->getBlock(pos);
            ++selection_scan_reads;
            if (Syntropy_path::is_air_like(b) && !observed.can_confirm_air(pos)) {
                set_selection_cell(cell_index, cell_state::deferred);
                continue;
            }
            if (matches(b)) {
                set_selection_cell(cell_index, cell_state::observed_complete);
                continue;
            }

            if (auditing) set_selection_cell(cell_index, cell_state::pending);
            if (!b || !b->blockLegacy || Syntropy_path::is_protected(b) || Syntropy_path::is_dangerous(b)) {
                set_selection_cell(cell_index, cell_state::deferred);
                continue;
            }
            if (auditing) continue;

            selection_target = cell_index;
            selection_has_target = true;
            selection_target_ticks = selection_stable = 0;
            {
                std::lock_guard lock(render_mutex);
                selection_render_target = pos;
            }
            selection_repositioning = false;
            if (!can_work_here(p, region, pos)) approach_work(pos);

            ++selection_cursor;
            break;
        }
        if (!selection_has_target && selection_cursor == end) {
            if (layers) {
                const auto first = selection_cells.begin()+begin, last = selection_cells.begin()+end;
                const auto done = std::size_t(std::count(first, last, cell_state::observed_complete));
                if (done != selection_layer_size) {
                    if (++selection_pass >= 3 && done <= selection_pass_done) {
                        finish_selection("stopped at Y="+std::to_string(current_layer_y())+": "+
                            std::to_string(selection_layer_size-done)+" blocks pending"); return true;
                    }
                    selection_layer_audit = false;
                    selection_pass_done = done;
                    selection_cursor = begin;
                    std::replace(first, last, cell_state::deferred, cell_state::pending);
                } else if (!selection_layer_audit) {
                    selection_layer_audit = true;
                    selection_cursor = begin;
                } else {
                    selection_layer_audit = false;
                    selection_pass = 0;
                    selection_pass_done = 0;
                    if (end<selection_cells.size()) {
                        ++selection_layer;
                        selection_cursor = end;
                    }
                    else {
                        selection_verify = true;
                        selection_cursor = 0;
                    }
                }
                return true;
            }
            if (selection_verify) {
                ++selection_audit_sweeps;
                if (selection_done == selection_cells.size()) {
                    finish_selection("done, verified every block in the world");
                    return true;
                }

                if (selection_repair_passes >= max_repair_passes) {
                    finish_selection("job incomplete, the world changed during verification and the repair limit was reached");
                    return true;
                }
                ++selection_repair_passes;
                selection_verify = false;
                selection_cursor = 0;
                selection_pass_done = selection_done;
                if (strict_layers()) {
                    auto it = std::find_if(selection_cells.begin(), selection_cells.end(), [](auto v) {return v != cell_state::observed_complete;});
                    selection_layer = std::size_t(it-selection_cells.begin())/selection_layer_size;
                    selection_cursor = selection_layer*selection_layer_size;
                    selection_pass_done = 0;
                    selection_pass = 0;
                }
                last_order_position.reset();
                selection_status = "fixing changes found during verification";
                Game::DisplayClientMessage("verification found unfinished work: %s", selection_diagnostics().c_str());
                return true;
            }
            if (selection_done == selection_cells.size()) {
                selection_verify = true;
                selection_cursor = 0;
                selection_status = "checking the whole selection";
                return true;
            }
            if (selection_done == selection_pass_done || ++selection_pass >= 8) {
                finish_selection("job incomplete, "+std::to_string(selection_cells.size()-selection_done)+" blocks still protected, unsafe or out of reach");
                return true;
            }
            selection_pass_done = selection_done;
            selection_cursor = 0;
            last_order_position.reset();
            std::replace(selection_cells.begin(), selection_cells.end(), cell_state::deferred, cell_state::pending);
        }
        return true;
    }
    const auto target = world_pos(selection_box.at(selection_target, !selection_fill));
    auto* block = region->getBlock(target);
    if (matches(block)) {
        stop_horizontal(p);
        if (Syntropy_path::is_air_like(block) && !observed_chunks(region, p, selection_dimension).can_confirm_air(target)) {
            reset_action(p);
            set_selection_cell(selection_target, cell_state::deferred);
            selection_has_target = false;
            return true;
        }
        if (++selection_stable >= 3 && (selection_fill || p->onGround())) {
            reset_action(p);
            set_selection_cell(selection_target, cell_state::observed_complete);
            selection_has_target = false;
            {
                std::lock_guard lock(render_mutex);
                selection_render_target.reset();
            }
            selection_status = (selection_fill ? "filling with " : "clearing ")+selection_block;
        }
        return true;
    }
    selection_stable = 0;
    if (++selection_target_ticks > 1200) {
        Game::DisplayClientMessage("timed out at block %d, %d, %d (state %d)", target.x, target.y, target.z, int(state));
        stop_horizontal(p);
        reset_action(p);
        set_selection_cell(selection_target, cell_state::deferred);
        selection_has_target = false;
        return true;
    }
    if (!can_work_here(p, region, target)) {
        if (!selection_repositioning) approach_work(target);
        return false;
    }
    if (selection_repositioning) {
        selection_repositioning = false;
        reset_action(p);
    }
    stop_horizontal(p);
    selection_executing = true;
    if (selection_fill && Syntropy_path::is_replaceable(region, target, block)) selection_place(p, region, target);
    else handle_break(p, region, target);
    selection_executing = false;
    return true;
}

bool Syntropy_navigation::can_work_here(LocalPlayer* player, BlockSource* region, const BlockPos& target) const {
    if (!player->onGround()) return false;
    const auto eye = player->getPos();
    const int feet = Syntropy_path::player_feet_y(player);
    if (int(std::floor(eye.x)) == target.x && int(std::floor(eye.z)) == target.z &&
        target.y >= feet-1 && target.y <= feet+1) {
        if (selection_fill || target.y != feet-1) return false;
        const auto below = target.add(0, -1, 0);
        if (!Syntropy_path::shape_at(region, below, region->getBlock(below)).supports) return false;
    }
    return Syntropy_path::can_interact(region, eye, target, 4.25f);
}

void Syntropy_navigation::approach_work(const BlockPos& target) {
    // the work stance needs headroom and a clear ray to the target
    selection_repositioning = true;
    current_goal = Syntropy_path::make_interact_goal(target, 4.25f);
    current_goal.type = Syntropy_path::goal_kind::work;
    external_request.goal = current_goal;
    force_recalc = true;
    retry_delay = failure_count = recovery_count = 0;
    recovery_blocks.clear();
    state = route_state::planning;
    selection_status = "looking for a spot within reach";
}
