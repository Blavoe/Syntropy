#pragma once
#include <cstdint>
namespace Addresses {
inline std::uintptr_t ActorRotation{};
inline std::uintptr_t ItemInHandRenderer_render{};
inline std::uintptr_t Options_getViewPerspective{};
inline std::uintptr_t ClientInstanceScreenModel_sendChatMessage{};
inline std::uintptr_t ClientInstance_update{};
inline std::uintptr_t GameModeVTable{};
inline std::uintptr_t GameMode_getDestroyRate{};
inline std::uintptr_t InventoryAction_Constructor{};
inline std::uintptr_t InventoryTransactionManager_addAction{};
inline std::uintptr_t ItemStackBase_CopyConstructor{};
inline std::uintptr_t ItemStackBase_isBlock{};
inline std::uintptr_t ItemStackVTable{};
inline std::uintptr_t ItemStack_EMPTY_ITEM{};
inline std::uintptr_t ItemStack_getDestroySpeed{};
inline std::uintptr_t KeyMouseFunc{};
inline std::uintptr_t LevelRenderer_renderLevel{};
inline std::uintptr_t MaterialRegistry {
};
inline std::uintptr_t MeshHelpers_renderMeshImmediately{};
inline std::uintptr_t MinecraftPackets_createPacket{};
inline std::uintptr_t MobEquimentPacket_Constructor{};
inline std::uintptr_t NetworkItemStackDescriptor_Constructor{};
inline std::uintptr_t PacketSenderVTable{};
inline std::uintptr_t PlayerVTable{};
inline std::uintptr_t Potion_getDisplayName{};
inline std::uintptr_t String_construct{};
inline std::uintptr_t Tessellator_begin{};
inline std::uintptr_t Tessellator_color{};
inline std::uintptr_t Tessellator_vertex{};
inline std::uintptr_t try_getActorHeadRotationComponent{};
inline std::uintptr_t try_getActorTypeComponent{};
inline std::uintptr_t try_getDimensionTypeComponent{};
inline std::uintptr_t try_getMobBodyRotationComponent{};
inline std::uintptr_t try_getMoveInputComponent{};
inline std::uintptr_t try_getRenderPositionComponent{};
inline std::uintptr_t try_getRuntimeIDComponent{};
bool resolve();
}
