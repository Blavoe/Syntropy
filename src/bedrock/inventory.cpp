#include "../client/bindings.h"
#include <algorithm>
#include <cmath>

std::uint32_t player_util::selected_slot_server_side = UINT32_MAX;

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
namespace {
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
    if (p && p->playerInventory && slot >= 0 && slot < 9) p->playerInventory->selectedSlot = slot;
}
void inventory_util::swap_item(std::uint8_t from, std::uint8_t to) {
    auto* p = Game::getLocalPlayer();
    auto* source = getItem(from);
    auto* dest = getItem(to);
    auto* empty = ItemStack::getEmptyItem();
    if (!p || !source || !dest || !empty || from == to) return;
    auto* transactions = p->getTransactionManager();
    InventoryAction take(from, source, empty), place(to, dest, source), finish(from, empty, dest);
    transactions->addAction(take);
    transactions->addAction(place);
    transactions->addAction(finish);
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

// Never benchmark the held tool by temporarily swapping slots. Bedrock can
// return its previous speed for that tick, which ruins tool selection.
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
    const bool rock = contains("stone") || contains("ore") || contains("obsidian") || contains("brick") ||
                      contains("deepslate") || contains("terracotta") || contains("concrete") || contains("netherrack");
    const bool soil = contains("dirt") || contains("sand") || contains("gravel") || contains("clay") || contains("snow");
    const bool wood = contains("planks") || contains("wood") || contains("log") || contains("stem");
    slots = std::clamp(slots, 0, 36);
    // Keep the held slot as the tie-breaker. An equally fast tool is no reason
    // to start an inventory transaction in the middle of a dig.
    auto consider = [&](int slot) {
        if (slot < 0 || slot >= slots || slot == reserved_slot) return;
        auto* stack = player->playerInventory->container->getItem(slot);
        const bool valid = isValid(stack) && stack->mCount > 0;
        if (!valid && slot >= 9) return;
        float speed = valid && Addresses::ItemStack_getDestroySpeed ? stack->getDestroySpeed(block) : 1.f;
        if (!std::isfinite(speed) || speed <= 0.f) speed = 1.f;
        bool suited = false;
        if (valid) {
            const auto& id = stack->item.get()->rawName;
            suited = (rock && id.ends_with("_pickaxe")) || (soil && id.ends_with("_shovel")) ||
                     (wood && id.ends_with("_axe")) || (contains("wool") && id.ends_with("shears"));
        }
        if (speed > best.speed || (speed == best.speed && suited && !best.suited)) {
            best = {slot, speed, suited};
        }
    };
    consider(held);
    for (int slot = 0; slot<slots; ++slot) if (slot != held) consider(slot);
    return best;
}

void inventory_util::send_mob_equipment(uint16_t slot) {
    LocalPlayer* local_player = Game::getLocalPlayer();
    if (!local_player || !local_player->playerInventory || !local_player->playerInventory->container || !local_player->level)
        return;

    ItemStack* stack = local_player->playerInventory->container->getItem(slot);
    if (!stack || !stack->isValid() || !stack->item.get()) return;

    auto* runtimeId = local_player->getRuntimeIDComponent();
    auto* packet_sender = local_player->level->getPacketSender();
    if (!runtimeId || !packet_sender) return;

    MobEquipmentPacket mep(runtimeId->runtimeId, stack, slot, slot);
    packet_sender->send(&mep);
}
