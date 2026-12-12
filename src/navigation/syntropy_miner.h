#pragma once
#include "../client/bindings.h"
#include <atomic>
#include <mutex>

class Syntropy_miner {
public:
    enum class mining_result { Waiting, Mining, Air, ToolChanged, Stalled, Failed };
    bool begin(LocalPlayer* player, const BlockPos& pos, int slot, bool allow_containers = false, bool from_water = false);
    mining_result tick(LocalPlayer* player);
    void stop(LocalPlayer* player);
    void refresh();
    std::string diagnostic() const;
    bool held() const { return holding; }
    bool slow() const { return holding && age > expected_ticks+20; }
    bool owns_hand() const { return hand.current(); }
    Vec2<float> aim() const { std::lock_guard lock(aim_mutex); return rotation; }
    static Syntropy_miner* current() { return active.load(std::memory_order_acquire); }
    static void refresh_active() {
        if (auto* miner = current()) miner->refresh();
    }
    static bool owns(GameMode* mode);
    static bool hook_target(GameMode* mode, BlockPos& pos, uint8_t& face);
    static void apply_final_aim(Packet* packet);
private:
    inline static std::atomic<Syntropy_miner*> active{nullptr};
    LocalPlayer* player = nullptr;
    Level* level = nullptr;
    BlockSource* region = nullptr;
    int dimension = -1, slot = -1, age = 0, quiet = 0, retries = 0, cooldown = 0;
    bool holding = false, failed = false, stalled = false, made_progress = false, allow_containers = false;
    bool from_water = false;
    bool safe_target() const;
    inventory_util::hotbar_handoff hand;
    inventory_util::hand_state hand_status = inventory_util::hand_state::waiting;
    int expected_ticks = 0;
    float best_progress = 0.f, progress = 0.f;
    BlockPos target{0, 0, 0};
    uint8_t face = 1;
    mutable std::mutex aim_mutex;
    Vec2<float> rotation{0.f, 0.f};
    bool valid() const;
    bool click(bool down);
    void release();
};
