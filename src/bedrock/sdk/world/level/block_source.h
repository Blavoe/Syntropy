#pragma once
#include "block/block.h"
class BlockSource {
public:
    Block* getBlock(const BlockPos& pos) {
        return MemoryUtil::CallVFunc<2, Block*, const BlockPos&>(this, pos);
    }
};
