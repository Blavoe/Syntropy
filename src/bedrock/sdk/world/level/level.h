#pragma once
#include "../../../utils/memory_util.h"
#include "../../network/packet_sender.h"
#include "../physical/hit_result.h"
#include <vector>

class Actor;

class Level {
public:
    std::vector<Actor*> getRuntimeActorList() {
        std::vector<Actor*> actors;
        MemoryUtil::CallVFunc<278, decltype(&actors)>(this, &actors);
        return actors;
    }

    PacketSender* getPacketSender() {
        return MemoryUtil::CallVFunc<281, PacketSender*>(this);
    }

    HitResult* getHitResult() {
        return MemoryUtil::CallVFunc<288, HitResult*>(this);
    }
};
