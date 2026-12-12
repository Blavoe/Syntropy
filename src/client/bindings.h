#pragma once
#include "../bedrock/sdk/game.h"
#include "../render/render_batch.h"
#include "../navigation/mining_cost.h"

namespace inventory_util {
struct mining_tool { int slot = -1; float speed = 0.f; bool suited = false; float ticks = 0.f; };
struct stack_snapshot {
    int id = 0, aux = 0, count = 0;
    bool operator==(const stack_snapshot&) const = default;
};
enum class hand_state { waiting, ready, changed, failed };
// selecting a hotbar slot and waiting for its native update are separate steps
class hotbar_handoff {
public:
    bool begin(int slot);
    hand_state poll();
    void reset();
    bool current() const;
    int selected_slot() const { return slot; }
    int item_id() const { return item; }
private:
    LocalPlayer* player = nullptr;
    Level* level = nullptr;
    int dimension = -1, slot = -1, item = 0, waited = 0, stable = 0;
    std::uint64_t after = 0, runtime_id = 0;
    bool needs_packet = false;
};
ItemStack* getItem(int slot);
bool isValid(ItemStack* item);
int get_item_id(ItemStack* item);
stack_snapshot stack_at(int slot);
int find_item_slot_in_hotbar(std::uint16_t id);
int find_item_slot_in_inventory(std::uint16_t id);
mining_tool best_mining_tool(Block* block, int slots, int reserved_slot = -1);
mining_tool preferred_mining_tool(Block* block, int reserved_slot = -1);
mining::estimate mining_time(Block* block, int reserved_slot = -1, bool backpack = true);
int tool_swap_slot(int reserved_slot = -1);
void switch_slot(int slot);
bool swap_item(std::uint8_t from, std::uint8_t to);
void observe_equipment(std::uint64_t runtime_id, int selected_slot, ContainerID container);
void reset_equipment();
}

namespace player_util {
bool try_place_block(const BlockPos& position);
}
