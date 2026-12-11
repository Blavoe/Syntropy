#pragma once
#include "actor.h"

class Mob : public Actor {
public:
    void setSprinting(bool shouldSprint) {
        MemoryUtil::CallVFunc<153, void, bool>(this, shouldSprint);
    }
};
