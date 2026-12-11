#pragma once
#include "block_legacy.h"

class Block {
public:
    CLASS_MEMBER(BlockLegacy*, blockLegacy, 0x30);
    uint32_t* getRuntimeId() {
        return (uint32_t*)((uintptr_t)this + 0xC4);
    }
};
