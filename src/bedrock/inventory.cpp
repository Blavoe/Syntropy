#include "../client/bindings.h"
#include <algorithm>
#include <cmath>
#include <mutex>

ItemStack* inventory_util::getItem(int slot) {
    auto* p = Game::getLocalPlayer();
    if (slot < 0 || slot >= 36 || !p || !p->playerInventory || !p->playerInventory->container) return nullptr;
    return p->playerInventory->container->getItem(slot);
}
bool inventory_util::isValid(ItemStack* stack) {
    return stack && stack != ItemStack::getEmptyItem() && stack->isValid() && stack->mCount;
}
int inventory_util::get_item_id(ItemStack* stack) {
    return isValid(stack) ? stack->item->itemId : 0;
}
inventory_util::stack_snapshot inventory_util::stack_at(int slot) {
    auto* stack = getItem(slot);
    if (!isValid(stack)) return {};
    return {get_item_id(stack), stack->mAuxValue, stack->mCount};
}
namespace {
struct equipment_observation {
    LocalPlayer* player = nullptr;
    Level* level = nullptr;
    int dimension = -1, slot = -1, item = 0;
    std::uint64_t sequence = 0, runtime_id = 0;
};
equipment_observation equipment;
std::mutex equipment_mutex;
bool same_equipment_context(LocalPlayer* player) {
    const auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    const auto* actor = player ? player->getRuntimeIDComponent() : nullptr;
    return player && dimension && actor && equipment.player == player && equipment.level == player->level &&
        equipment.dimension == dimension->type && equipment.runtime_id == actor->runtimeId.id;
}
int find_slot(std::uint16_t id, int slots) {
    for (int i = 0; i<slots; ++i) if (inventory_util::get_item_id(inventory_util::getItem(i)) == id) return i;
    return -1;
}
bool snow(BlockLegacy* type) {
    const auto& n = type->getmName();
    return n == "snow_layer" || n == "minecraft:snow_layer";
}
}
int inventory_util::find_item_slot_in_hotbar(std::uint16_t id) { return find_slot(id, 9); }
int inventory_util::find_item_slot_in_inventory(std::uint16_t id) { return find_slot(id, 36); }
void inventory_util::switch_slot(int slot) {
    auto* p = Game::getLocalPlayer();
    // use the same selection field as hdlms autotool, bedrock builds its own equipment update
    if (p && p->playerInventory && slot >= 0 && slot < 9) p->playerInventory->selectedSlot = slot;
}
bool inventory_util::swap_item(std::uint8_t from, std::uint8_t to) {
    if (from >= 36 || to >= 36 || from == to) return false;
    auto* p = Game::getLocalPlayer();
    auto* source = getItem(from);
    auto* dest = getItem(to);
    auto* empty = ItemStack::getEmptyItem();
    if (!p || !source || !dest || !empty) return false;
    auto* transactions = p->getTransactionManager();
    if (!transactions) return false;
    // this moves stacks between inventory cells, it isnt a hotbar selection
    InventoryAction take(from, source, empty), place(to, dest, source), finish(from, empty, dest);
    transactions->addAction(take);
    transactions->addAction(place);
    transactions->addAction(finish);
    return true;
}

void inventory_util::observe_equipment(std::uint64_t runtime_id, int selected_slot, ContainerID container) {
    auto* player = Game::getLocalPlayer();
    const auto* dimension = player ? player->getDimensionTypeComponent() : nullptr;
    const auto* actor = player ? player->getRuntimeIDComponent() : nullptr;
    if (!player || !player->level || !dimension || !actor || actor->runtimeId.id != runtime_id ||
        container != ContainerID::Inventory || selected_slot < 0 || selected_slot >= 9) return;
    std::lock_guard lock(equipment_mutex);
    equipment.player = player;
    equipment.level = player->level;
    equipment.dimension = dimension->type;
    equipment.slot = selected_slot;
    equipment.item = get_item_id(getItem(selected_slot));
    equipment.runtime_id = runtime_id;
    ++equipment.sequence;
}

void inventory_util::reset_equipment() {
    std::lock_guard lock(equipment_mutex);
    const auto sequence = equipment.sequence+1;
    equipment = {};
    equipment.sequence = sequence;
}

bool inventory_util::hotbar_handoff::begin(int requested) {
    auto* p = Game::getLocalPlayer();
    const auto* d = p ? p->getDimensionTypeComponent() : nullptr;
    const auto* actor = p ? p->getRuntimeIDComponent() : nullptr;
    if (!p || !p->level || !p->playerInventory || !p->playerInventory->container || !d || !actor || requested < 0 || requested >= 9) return false;
    const int requested_item = get_item_id(getItem(requested));
    if (player == p && level == p->level && dimension == d->type && runtime_id == actor->runtimeId.id &&
        slot == requested && item == requested_item) return true;
    reset();
    player = p;
    level = p->level;
    dimension = d->type;
    runtime_id = actor->runtimeId.id;
    slot = requested;
    item = requested_item;
    {
        std::lock_guard lock(equipment_mutex);
        after = equipment.sequence;
        const bool known = same_equipment_context(p);
        const bool matching = known && equipment.slot == slot && equipment.item == item;
        // a restore and reselect in one tick may leave the native sender on this slot already
        needs_packet = !matching && (p->playerInventory->selectedSlot != slot || known);
    }
    switch_slot(slot);
    return true;
}

bool inventory_util::hotbar_handoff::current() const {
    auto* p = Game::getLocalPlayer();
    const auto* d = p ? p->getDimensionTypeComponent() : nullptr;
    const auto* actor = p ? p->getRuntimeIDComponent() : nullptr;
    return p && p == player && p->level == level && d && d->type == dimension && actor && actor->runtimeId.id == runtime_id && p->playerInventory &&
        p->playerInventory->selectedSlot == slot && get_item_id(getItem(slot)) == item;
}

inventory_util::hand_state inventory_util::hotbar_handoff::poll() {
    auto* p = Game::getLocalPlayer();
    const auto* d = p ? p->getDimensionTypeComponent() : nullptr;
    const auto* actor = p ? p->getRuntimeIDComponent() : nullptr;
    if (!p || p != player || !p->level || p->level != level || !d || d->type != dimension || !actor ||
        actor->runtimeId.id != runtime_id || !p->playerInventory) return hand_state::failed;
    if (!current()) return hand_state::changed;
    bool sent = !needs_packet;
    {
        std::lock_guard lock(equipment_mutex);
        if (same_equipment_context(p)) {
            const bool matching = equipment.slot == slot && equipment.item == item;
            sent = matching && (!needs_packet || equipment.sequence > after);
        }
    }
    // outgoing equipment is only sender evidence, mining still waits for the target to change
    // an already held item needs no invented packet or forced slot round trip
    if (sent && (stable = std::min(stable+1, 2)) >= 2) return hand_state::ready;
    if (!sent) stable = 0;
    return ++waited >= 40 ? hand_state::failed : hand_state::waiting;
}

void inventory_util::hotbar_handoff::reset() {
    player = nullptr;
    level = nullptr;
    dimension = slot = -1;
    item = waited = stable = 0;
    after = runtime_id = 0;
    needs_packet = false;
}

bool player_util::try_place_block(const BlockPos& pos) {
    auto* p = Game::getLocalPlayer();
    auto* region = Game::clientInstance ? Game::clientInstance->getRegion() : nullptr;
    if (!p || !p->gameMode || !region) return false;
    auto* target = region->getBlock(pos);
    if (!target || !target->blockLegacy) return false;
    if (!snow(target->blockLegacy) && !target->blockLegacy->canBeBuiltOver(region, pos)) return false;
    static const BlockPos normals[] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (std::uint8_t face = 0; face < 6; ++face) {
        const BlockPos support = pos.sub(normals[face]);
        auto* block = region->getBlock(support);
        auto* type = block ? block->blockLegacy : nullptr;
        if (!type || type->blockId == 54 || type->blockId == 130 || type->blockId == 143 ||
            type->blockId == 145 || type->blockId == 146) continue;
        if (!snow(type) && type->canBeBuiltOver(region, support)) continue;
        return p->gameMode->buildBlock(support, face, false);
    }
    return false;
}

// query the stacks without briefly changing the selected slot during planning
inventory_util::mining_tool inventory_util::best_mining_tool(Block* block, int slots, int reserved_slot) {
    mining_tool best;
    auto* player = Game::getLocalPlayer();
    if (!block || !block->blockLegacy || !player || !player->playerInventory || !player->playerInventory->container)
        return best;
    const int held = player->playerInventory->selectedSlot;
    const auto& name = block->blockLegacy->mName;
    const auto contains = [&](const char* text) {
        return name.find(text) != std::string::npos;
    };
    const auto material = mining::properties(name);
    const bool soil = contains("dirt") || contains("sand") || contains("gravel") || contains("clay") || contains("snow");
    const bool wood = contains("planks") || contains("wood") || contains("log") || contains("stem");
    slots = std::clamp(slots, 0, 36);
    // keep the held tool when two candidates have the same speed
    auto consider = [&](int slot) {
        if (slot < 0 || slot >= slots || slot == reserved_slot) return;
        auto* stack = player->playerInventory->container->getItem(slot);
        const bool valid = isValid(stack) && stack->mCount > 0;
        if (!valid && slot >= 9) return;
        float speed = valid && Addresses::ItemStack_getDestroySpeed ? stack->getDestroySpeed(block) : 1.f;
        if (!std::isfinite(speed) || speed <= 0.f) speed = 1.f;
        int tier = 0;
        bool suited = false;
        if (valid) {
            const auto& id = stack->item.get()->rawName;
            tier = mining::pick_tier(id);
            suited = (material.pick && tier >= material.pick) || (!material.pick && soil && id.ends_with("_shovel")) ||
                     (wood && id.ends_with("_axe")) || (contains("wool") && id.ends_with("shears"));
        }
        const float ticks = mining::break_ticks(material, speed, tier);
        if (best.slot < 0 || ticks < best.ticks || (ticks == best.ticks && suited && !best.suited))
            best = {slot, speed, suited, ticks};
    };
    consider(held);
    for (int slot = 0; slot<slots; ++slot) if (slot != held) consider(slot);
    return best;
}

int inventory_util::tool_swap_slot(int reserved_slot) {
    auto* p = Game::getLocalPlayer();
    if (!p || !p->playerInventory || !p->playerInventory->container || !p->getTransactionManager()) return -1;
    const int held = p->playerInventory->selectedSlot;
    int spare = -1;
    for (int slot = 0; slot < 9; ++slot) {
        if (slot == reserved_slot) continue;
        if (!isValid(getItem(slot))) return slot;
        if (slot != held && spare < 0) spare = slot;
    }
    return spare;
}

inventory_util::mining_tool inventory_util::preferred_mining_tool(Block* block, int reserved_slot) {
    const auto hotbar = best_mining_tool(block, 9, reserved_slot);
    if (hotbar.suited || hotbar.speed > 1.f) return hotbar;
    // bring a tool from the backpack only when the hotbar has no useful match
    const auto inventory = best_mining_tool(block, 36, reserved_slot);
    if (inventory.slot >= 9 && inventory.ticks < hotbar.ticks && tool_swap_slot(reserved_slot) >= 0) return inventory;
    return hotbar;
}

mining::estimate inventory_util::mining_time(Block* block, int reserved_slot, bool backpack) {
    const auto tool = backpack ? preferred_mining_tool(block, reserved_slot) : best_mining_tool(block, 9, reserved_slot);
    auto* player = Game::getLocalPlayer();
    if (tool.slot < 0 || !player || !player->playerInventory) return {};
    const bool held = tool.slot == player->playerInventory->selectedSlot;
    float ticks = tool.ticks;
    // dont price a future dry cut with the penalty from a jump or a swim rn
    if (held && player->gameMode && Addresses::GameMode_getDestroyRate && player->onGround() && !player->isInWater()) {
        const float rate = player->gameMode->getDestroyRate(block);
        if (std::isfinite(rate) && rate > 0.f) ticks = std::ceil(1.f/rate);
    }
    // two stable hand samples plus aim and confirmation, longer for an inventory move
    return {ticks, held ? 4.f : (tool.slot < 9 ? 6.f : 10.f)};
}
