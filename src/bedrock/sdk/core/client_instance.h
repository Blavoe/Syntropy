#pragma once
#include "../../utils/memory_util.h"
#include <array>
#include "../world/level/block_source.h"
#include "../world/local_player.h"
class MinecraftGame { public: CLASS_MEMBER(bool, mouseGrabbed, 0x1A8); };
class ClientHMDState {
public:
    using Matrix = std::array<float, 16>;
    CLASS_MEMBER(Matrix, lastLevelView, 0xC8);
    CLASS_MEMBER(Matrix, lastLevelProjection, 0x148);
};
class ClientInstance {
public:
    CLASS_MEMBER(MinecraftGame*, mcGame, 0xC8);
    ClientHMDState* getHMDState() {
        return reinterpret_cast<ClientHMDState*>(reinterpret_cast<std::uintptr_t>(this)+0x5A8);
    }
    BlockSource* getRegion() { return MemoryUtil::CallVFunc<28, BlockSource*>(this); }
    LocalPlayer* getLocalPlayer() { return MemoryUtil::CallVFunc<29, LocalPlayer*>(this); }
};
