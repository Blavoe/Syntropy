#pragma once
#include "../../render/geometry.h"
#include "core/client_instance.h"
#include "network/packet/mob_equipment_packet.h"
#include "network/packet/player_auth_input_packet.h"
namespace Game {
extern ClientInstance* clientInstance;
const char* followCameraStatus();
inline LocalPlayer* getLocalPlayer() { return clientInstance ? clientInstance->getLocalPlayer() : nullptr; }
inline bool canUseMoveKeys() { return clientInstance && clientInstance->mcGame && clientInstance->mcGame->mouseGrabbed; }
bool primaryClick(bool pressed);
bool setLeftClickDown(bool pressed);
void DisplayClientMessage(const char* format, ...);
}
