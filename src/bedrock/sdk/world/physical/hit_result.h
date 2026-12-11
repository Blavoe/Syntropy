#pragma once
#include "../../../utils/memory_util.h"
#include "../../../../render/geometry.h"

enum class HitResultType : int32_t {
    BLOCK,
    ENTITY,
    ENTITY_OUT_OF_RANGE,
    AIR
};

class HitResult {
public:
    Vec3<float> startPos;
    Vec3<float> rayDirection;
    HitResultType type;
    int32_t selectedFace;
    BlockPos blockPos;
    Vec3<float> endPos;
};
