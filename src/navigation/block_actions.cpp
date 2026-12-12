#include "syntropy_navigation.h"
#include <cmath>

uint8_t Syntropy_navigation::face_toward_player(LocalPlayer* player, const BlockPos& pos) const {
    if (player == nullptr) return 1;
    const Vec3<float> p = player->getPos();
    const float dx = p.x - (static_cast<float>(pos.x) + 0.5f);
    const float dy = p.y - (static_cast<float>(pos.y) + 0.5f);
    const float dz = p.z - (static_cast<float>(pos.z) + 0.5f);
    const float ax = std::abs(dx), ay = std::abs(dy), az = std::abs(dz);
    if (ay >= ax && ay >= az) return dy >= 0.f ? 1 : 0;
    if (az >= ax) return dz >= 0.f ? 3 : 2;
    return dx >= 0.f ? 5 : 4;
}

void Syntropy_navigation::aim_at(LocalPlayer* player, const BlockPos& pos) {
    action_rotation = math::norm_angles(player->getPos().CalcAngle(Vec3<float>(pos.x+0.5f, pos.y+0.5f, pos.z+0.5f)));
    action_rotation.x = std::clamp(action_rotation.x, -90.f, 90.f);
    action_aim = true;
}

void Syntropy_navigation::reset_action(LocalPlayer* player) {
    const bool owned = mine_active ? miner.owns_hand() : place_active && place_hand.current();
    if (!owned) original_slot = -1;
    miner.stop(player);
    restore_slot(player);
    place_hand.reset();
    mine_active = place_active = action_aim = false;
    awaiting_tool = false;
    mining_item_id = 0;
    action_ticks = action_attempts = confirm_ticks = swap_wait = 0;
    tool_slot = tool_source_slot = -1;
    tool_swap_source = tool_swap_destination = {};
}

bool Syntropy_navigation::handle_break(LocalPlayer* player, BlockSource* region, const BlockPos& pos) {
    if (!player || !region || !player->gameMode || !player->playerInventory) return false;
    Block* block = region->getBlock(pos);
    if (selection_executing ? Syntropy_path::is_air_like(block) : Syntropy_path::body_passable_at(region, pos, goto_running && swimming_enabled())) {
        reset_action(player);
        return true;
    }
    const auto face = Syntropy_path::mining_face(region, player->getEyePos(), pos, 4.25f);
    if (!face || (selection_running && external_owner == this && !selection_contains(pos)) || external_break_protected(pos) ||
        !Syntropy_path::can_safely_break(region, pos, external_owner && external_request.allow_container_break, swim_contact)) {
        selection_action_blocked(player);
        return false;
    }
    mine_face = *face;
    if (!mine_active || !(mine_target == pos)) {
        reset_action(player);
        const auto tool = pending_tool_slot < 0 ? inventory_util::preferred_mining_tool(block, external_request.reserved_slot)
            : inventory_util::best_mining_tool(block, 9, external_request.reserved_slot);
        if (tool.slot < 0) {
            route_decision = "no usable mining slot";
            selection_action_blocked(player);
            return false;
        }
        if (goto_running && !tool.suited && tool.speed <= 1.f)
            route_decision = "mining without a faster tool";
        mine_target = pos;
        mine_active = true;
        original_slot = player->playerInventory->selectedSlot;
        mining_item_id = inventory_util::get_item_id(inventory_util::getItem(tool.slot));
        tool_slot = tool.slot;
        if (tool.slot >= 9) {
            const int destination = inventory_util::tool_swap_slot(external_request.reserved_slot);
            if (destination < 0) {
                selection_action_blocked(player);
                return false;
            }
            tool_slot = destination;
            tool_source_slot = tool.slot;
            tool_swap_source = inventory_util::stack_at(tool_source_slot);
            tool_swap_destination = inventory_util::stack_at(tool_slot);
            swap_wait = 40;
            awaiting_tool = inventory_util::swap_item(uint8_t(tool_source_slot), uint8_t(tool_slot));
            if (!awaiting_tool) selection_action_blocked(player);
            return false;
        }
    }
    if (awaiting_tool) {
        // watch both cells from this swap, a similar tool somewhere else proves nothing
        if (inventory_util::stack_at(tool_slot) != tool_swap_source ||
            inventory_util::stack_at(tool_source_slot) != tool_swap_destination) {
            if (--swap_wait <= 0) {
                // the inventory swap may still be pending, dont send it twice
                if (selection_running) finish_selection("job incomplete, inventory didnt apply the tool move");
                else if (goto_running) {
                    pending_tool_slot = tool_source_slot;
                    pending_tool = tool_swap_source;
                    route_decision = "inventory move pending, checking hotbar routes";
                    selection_action_blocked(player);
                } else {
                    stop_horizontal(player);
                    reset_action(player);
                    state = route_state::failed;
                }
            }
            return false;
        }
        awaiting_tool = false;
        if (player->playerInventory->selectedSlot != original_slot) {
            original_slot = tool_slot = player->playerInventory->selectedSlot;
            mining_item_id = inventory_util::get_item_id(inventory_util::getItem(tool_slot));
        }
    }
    if (Syntropy_miner::current() != &miner && !miner.begin(player, pos, tool_slot, external_request.allow_container_break, swim_contact.has_value())) {
        selection_action_blocked(player);
        return false;
    }
    state = route_state::mining;
    const auto result = miner.tick(player);
    if (selection_running) selection_status = "mining "+std::to_string(pos.x)+" "+std::to_string(pos.y)+" "+std::to_string(pos.z)+" | "+miner.diagnostic();
    if (goto_running && miner.slow()) route_decision = "mining slower than estimated, watching progress";
    if (result == Syntropy_miner::mining_result::ToolChanged) {
        // keep the manual choice for this cut instead of selecting our old tool again
        miner.stop(player);
        original_slot = tool_slot = player->playerInventory->selectedSlot;
        mining_item_id = inventory_util::get_item_id(inventory_util::getItem(tool_slot));
        return false;
    }
    if (result == Syntropy_miner::mining_result::Stalled) {
        remember_failed_cut(pos);
        if (!last_cut_warning || navigation_ticks-last_cut_warning >= 100) {
            Game::DisplayClientMessage("mining stalled, checking another route");
            last_cut_warning = navigation_ticks;
        }
        selection_action_blocked(player);
    } else if (result == Syntropy_miner::mining_result::Failed) {
        selection_action_blocked(player);
    } else if (result == Syntropy_miner::mining_result::Air) {
        reset_action(player);
        return true;
    }
    return false;
}

bool Syntropy_navigation::ensure_obsidian(LocalPlayer* player, int& out_slot) {
    if (awaiting_tool) {
        if (inventory_util::stack_at(tool_slot) == tool_swap_source &&
            inventory_util::stack_at(tool_source_slot) == tool_swap_destination) {
            out_slot = tool_slot;
            awaiting_tool = false;
            return true;
        }
        if (--swap_wait <= 0) {
            stop_horizontal(player);
            reset_action(player);
            state = route_state::failed;
        }
        return false;
    }
    for (int slot = 0; slot < 9; ++slot) {
        if (external_owner && slot == external_request.reserved_slot) continue;
        if (inventory_util::get_item_id(inventory_util::getItem(slot)) == 49) {
            out_slot = slot;
            return true;
        }
    }
    int inventory_slot = -1;
    for (int slot = 9; slot < 36; ++slot) {
        if (external_owner && slot == external_request.reserved_slot) continue;
        if (inventory_util::get_item_id(inventory_util::getItem(slot)) == 49) {
            inventory_slot = slot;
            break;
        }
    }
    if (inventory_slot < 0) return false;

    int hotbar = -1;
    for (int i = 0; i < 9; ++i) {
        if (external_owner && i == external_request.reserved_slot) continue;
        if (!inventory_util::isValid(inventory_util::getItem(i))) {
            hotbar = i;
            break;
        }
    }
    if (hotbar < 0) return false;
    tool_source_slot = inventory_slot;
    tool_slot = hotbar;
    tool_swap_source = inventory_util::stack_at(tool_source_slot);
    tool_swap_destination = inventory_util::stack_at(tool_slot);
    awaiting_tool = inventory_util::swap_item(uint8_t(tool_source_slot), uint8_t(tool_slot));
    swap_wait = 40;
    if (!awaiting_tool) {
        reset_action(player);
        state = route_state::failed;
    }
    return false;
}

bool Syntropy_navigation::handle_place(LocalPlayer* player, BlockSource* region, const BlockPos& pos) {
    if (!player || !region || !player->gameMode) return false;
    Block* block = region->getBlock(pos);
    if (Syntropy_path::shape_at(region, pos, block).supports) {
        reset_action(player);
        return true;
    }
    if (external_place_protected(pos)) {
        recover(player, current_path.steps[path_index].feet);
        return false;
    }
    if (!place_active || !(place_target == pos)) {
        reset_action(player);
        place_active = true;
        place_target = pos;
    }
    if (++action_ticks > 100 || (action_attempts >= 3 && confirm_ticks == 0) || !block || Syntropy_path::is_dangerous(block) ||
        !Syntropy_path::is_replaceable(region, pos, block) || !Syntropy_path::can_interact(region, player->getEyePos(), pos, 4.25f)) {
        recover(player, current_path.steps[path_index].feet);
        return false;
    }
    if (confirm_ticks > 0) {
        --confirm_ticks;
        state = route_state::placing;
        return false;
    }
    int slot = -1;
    if (!ensure_obsidian(player, slot)) {
        if (state != route_state::failed) state = route_state::no_block;
        return false;
    }
    if (original_slot < 0 && player->playerInventory) original_slot = player->playerInventory->selectedSlot;
    if (!place_hand.begin(slot)) {
        selection_action_blocked(player);
        return false;
    }
    const auto hand = place_hand.poll();
    if (hand == inventory_util::hand_state::changed) original_slot = -1;
    if (hand == inventory_util::hand_state::changed || hand == inventory_util::hand_state::failed) {
        selection_action_blocked(player);
        return false;
    }
    state = route_state::placing;
    if (hand != inventory_util::hand_state::ready) return false;
    aim_at(player, pos);
    const bool sent = player_util::try_place_block(pos);
    if (sent) player->swing();
    ++action_attempts;
    confirm_ticks = 10;
    return false;
}

void Syntropy_navigation::restore_slot(LocalPlayer* player) {
    if (!player || player != Game::getLocalPlayer() || original_slot < 0 || original_slot > 8) {
        original_slot = -1;
        return;
    }
    if (player->playerInventory && player->playerInventory->container) {
        const int owned = mine_active ? tool_slot : place_hand.selected_slot();
        // empty hands use the same native selection, and a manual slot change wins
        if (player->playerInventory->selectedSlot == owned) inventory_util::switch_slot(original_slot);
    }
    original_slot = -1;
}
