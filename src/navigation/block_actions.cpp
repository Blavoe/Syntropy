#include "navigator.h"
#include <cmath>

uint8_t navigator::face_toward_player(LocalPlayer* player, const BlockPos& pos) const {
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

void navigator::aim_at(LocalPlayer* player, const BlockPos& pos) {
    action_rotation = math::norm_angles(player->getPos().CalcAngle(Vec3<float>(pos.x+0.5f, pos.y+0.5f, pos.z+0.5f)));
    action_rotation.x = std::clamp(action_rotation.x, -90.f, 90.f);
    action_aim = true;
}

void navigator::reset_action(LocalPlayer* player) {
    miner.stop(player);
    mine_active = place_active = action_aim = false;
    awaiting_tool = false;
    mining_item_id = 0;
    action_ticks = action_attempts = confirm_ticks = swap_wait = 0;
    tool_slot = -1;
    restore_slot(player);
}

bool navigator::handle_break(LocalPlayer* player, BlockSource* region, const BlockPos& pos) {
    if (!player || !region || !player->gameMode) return false;
    Block* block = region->getBlock(pos);
    if (selection_executing ? pathfinder::is_air_like(block) : pathfinder::is_body_passable(block, goto_running && swimming_enabled())) {
        reset_action(player);
        return true;
    }
    const auto face = pathfinder::mining_face(region, player->getEyePos(), pos, 4.25f);
    if (!face || (selection_running && external_owner == this && !selection_contains(pos)) || external_break_protected(pos) ||
        !pathfinder::can_safely_break(region, pos, external_owner && external_request.allow_container_break, swim_contact)) {
        selection_action_blocked(player);
        return false;
    }
    mine_face = *face;
    if (mine_active && !awaiting_tool && tool_slot >= 0 && inventory_util::get_item_id(inventory_util::getItem(tool_slot)) != mining_item_id)
        reset_action(player);
    if (!mine_active || !(mine_target == pos)) {
        reset_action(player);
        const auto tool = inventory_util::best_mining_tool(block, 36, external_request.reserved_slot);
        if (tool.slot < 0) {
            selection_action_blocked(player);
            return false;
        }
        mine_target = pos;
        mine_active = true;
        original_slot = player->playerInventory->selectedSlot;
        mining_item_id = inventory_util::get_item_id(inventory_util::getItem(tool.slot));
        tool_slot = tool.slot;
        if (tool.slot >= 9) {
            // If we have a spare empty slot, use it instead of disturbing
            // the held item or the slot reserved by the calling task.
            int destination = -1;
            for (int i = 0; i < 9; ++i) {
                if (i == external_request.reserved_slot) continue;
                auto* stack = inventory_util::getItem(i);
                if (!inventory_util::isValid(stack) || stack->mCount == 0) {
                    destination = i;
                    break;
                }
                if (destination < 0 || destination == original_slot) destination = i;
            }
            if (destination < 0 || !player->getTransactionManager()) {
                selection_action_blocked(player);
                return false;
            }
            tool_slot = destination;
            swap_wait = 40;
            awaiting_tool = true;
            inventory_util::swap_item(uint8_t(tool.slot), uint8_t(tool_slot));
            return false;
        }
    }
    if (awaiting_tool) {
        // Slot and stack count both matter while a swap is pending.
        const auto best = inventory_util::best_mining_tool(block, 36, external_request.reserved_slot);
        if (best.slot < 0 || best.slot >= 9 || inventory_util::get_item_id(inventory_util::getItem(best.slot)) != mining_item_id) {
            if (--swap_wait <= 0) {
                // the inventory swap may still be pending, don't send it twice
                if (selection_running) finish_selection("job incomplete, inventory didn't confirm the tool change");
                else {
                    stop_horizontal(player);
                    reset_action(player);
                    state = route_state::failed;
                }
            }
            return false;
        }
        tool_slot = best.slot;
        awaiting_tool = false;
    }
    if (native_miner::current() != &miner && !miner.begin(player, pos, tool_slot, external_request.allow_container_break, swim_contact.has_value())) {
        selection_action_blocked(player);
        return false;
    }
    state = route_state::mining;
    const auto result = miner.tick(player);
    if (selection_running) selection_status = "mining "+std::to_string(pos.x)+" "+std::to_string(pos.y)+" "+std::to_string(pos.z)+" | "+miner.diagnostic();
    if (result == native_miner::mining_result::Failed) {
        Game::DisplayClientMessage("[Syntropy] waiting on block %d, %d, %d: %s", pos.x, pos.y, pos.z, miner.diagnostic().c_str());
        selection_action_blocked(player);
    }
    return false;
}

bool navigator::ensure_obsidian(LocalPlayer*, int& out_slot) {
    out_slot = inventory_util::find_item_slot_in_hotbar(49);
    if (out_slot >= 0 && (!external_owner || out_slot != external_request.reserved_slot)) return true;
    if (swap_wait > 0) {
        --swap_wait;
        return false;
    }
    const int inventory_slot = inventory_util::find_item_slot_in_inventory(49);
    if (inventory_slot < 9 || inventory_slot >= 36) return false;

    int hotbar = -1;
    for (int i = 0; i < 9; ++i) {
        if (external_owner && i == external_request.reserved_slot) continue;
        if (!inventory_util::isValid(inventory_util::getItem(i))) {
            hotbar = i;
            break;
        }
    }
    if (hotbar < 0) return false;
    inventory_util::swap_item(static_cast<uint8_t>(inventory_slot), static_cast<uint8_t>(hotbar));
    swap_wait = 10;
    return false;
}

bool navigator::handle_place(LocalPlayer* player, BlockSource* region, const BlockPos& pos) {
    if (!player || !region || !player->gameMode) return false;
    Block* block = region->getBlock(pos);
    if (pathfinder::is_safe_support(block)) {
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
    if (++action_ticks > 100 || (action_attempts >= 3 && confirm_ticks == 0) || !block || pathfinder::is_dangerous(block) ||
        !pathfinder::is_replaceable(region, pos, block) || !pathfinder::can_interact(region, player->getEyePos(), pos, 4.25f)) {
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
        state = route_state::no_block;
        return false;
    }
    if (original_slot < 0 && player->playerInventory) original_slot = player->playerInventory->selectedSlot;
    inventory_util::switch_slot(static_cast<uint8_t>(slot));
    if (player_util::selected_slot_server_side != static_cast<uint32_t>(slot)) inventory_util::send_mob_equipment(static_cast<uint16_t>(slot));
    aim_at(player, pos);
    const bool sent = player_util::try_place_block(pos);
    if (sent) player->swing();
    ++action_attempts;
    confirm_ticks = 10;
    state = route_state::placing;
    return false;
}

void navigator::restore_slot(LocalPlayer* player) {
    if (player == nullptr || original_slot < 0 || original_slot > 8) {
        original_slot = -1;
        return;
    }
    if (player->playerInventory && player->playerInventory->container) {
        inventory_util::switch_slot(static_cast<uint8_t>(original_slot));
        if (player_util::selected_slot_server_side != static_cast<uint32_t>(original_slot))
            inventory_util::send_mob_equipment(static_cast<uint16_t>(original_slot));
    }
    original_slot = -1;
}
