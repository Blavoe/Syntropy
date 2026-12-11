#pragma once
#include "../client/bindings.h"
#include <atomic>
#include <mutex>

class native_miner {
public:
    enum class mining_result { Waiting, Mining, Air, Failed };
    bool begin(LocalPlayer* player, const BlockPos& pos, int slot, bool allow_containers = false, bool from_water = false);
    mining_result tick(LocalPlayer* player);
    void stop(LocalPlayer* player);
    void refresh();
    std::string diagnostic() const;
    bool held() const { return holding; }
    Vec2<float> aim() const { std::lock_guard lock(aim_mutex); return rotation; }
    static native_miner* current() { return active.load(std::memory_order_acquire); }
    static void refresh_active() {
        if (auto* miner = current()) miner->refresh();
    }
    static bool owns(GameMode* mode);
    static bool hook_target(GameMode* mode, BlockPos& pos, uint8_t& face);
    static void apply_final_aim(Packet* packet);
private:
    inline static std::atomic<native_miner*> active{nullptr};
    LocalPlayer* player = nullptr;
    Level* level = nullptr;
    BlockSource* region = nullptr;
    int dimension = -1, slot = -1, sync = 0, age = 0, quiet = 0, retries = 0, cooldown = 0;
    bool holding = false, failed = false, allow_containers = false;
    bool from_water = false;
    bool safe_target() const;
    int expected_item_id = 0;
    float last_progress = 0.f, progress = 0.f;
    BlockPos target{0, 0, 0};
    uint8_t face = 1;
    mutable std::mutex aim_mutex;
    Vec2<float> rotation{0.f, 0.f};
    bool valid() const;
    bool click(bool down);
    void release();
};
