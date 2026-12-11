#pragma once
#include "../../../../render/geometry.h"

struct StateVectorComponent {
    Vec3<float> pos;
    Vec3<float> oldPos;
    Vec3<float> velocity;
};
