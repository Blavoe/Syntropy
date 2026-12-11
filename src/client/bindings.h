#pragma once
#include "../bedrock/sdk/game.h"
#include "../render/render_batch.h"

namespace inventory_util {
struct mining_tool { int slot = -1; float speed = 0.f; bool suited = false; };
ItemStack* getItem(int slot);
bool isValid(ItemStack* item);
int get_item_id(ItemStack* item);
int find_item_slot_in_hotbar(std::uint16_t id);
int find_item_slot_in_inventory(std::uint16_t id);
mining_tool best_mining_tool(Block* block, int slots, int reserved_slot = -1);
void switch_slot(int slot);
void send_mob_equipment(std::uint16_t slot);
void swap_item(std::uint8_t from, std::uint8_t to);
}

namespace player_util {
extern std::uint32_t selected_slot_server_side;
bool try_place_block(const BlockPos& position);
}
