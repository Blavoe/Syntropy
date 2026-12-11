#pragma once
#include "mob.h"
#include "game_mode.h"
#include "inventory/player_inventory.h"
#include "inventory/transaction/inventory_transaction_manager.h"

class Player : public Mob {
public:
    CLASS_MEMBER(PlayerInventory*, playerInventory, 0x760);
    CLASS_MEMBER(GameMode*, gameMode, 0xEC8);
    InventoryTransactionManager* getTransactionManager() {
        return reinterpret_cast<InventoryTransactionManager*>((uintptr_t)(this) + 0xE98);
    }

    int getItemUseDuration() {
        return MemoryUtil::CallVFunc<162, int>(this);
    }
};
