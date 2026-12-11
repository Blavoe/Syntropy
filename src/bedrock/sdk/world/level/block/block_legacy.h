#pragma once
#include <string>
#include "../../../../utils/memory_util.h"
#include "../../../../../render/geometry.h"

class BlockSource;
class Block;

class BlockLegacy {
public:

    CLASS_MEMBER(std::string, mName, 0xA0);
    CLASS_MEMBER(uint16_t, blockId, 0x1A6);
    AABB* getOutline(Block* block, BlockSource* blockSource, BlockPos* blockPos, AABB* aabbOut) {
        return MemoryUtil::CallVFunc<9, AABB*>(this, block, blockSource, blockPos, aabbOut);
    }

    bool canBeBuiltOver(BlockSource* region, BlockPos const& blockPos) {
        return MemoryUtil::CallVFunc<104, bool, BlockSource*, const BlockPos&>(this, region, blockPos);
    }

    bool isSolid() {
        return *(bool*)((uintptr_t)this + 0x164);
    }
};
