#pragma once
#include "packet.h"
#include "../../world/actor_runtime_id.h"
#include "../../world/item/network_item_stack_descriptor.h"
#include "../../world/inventory/container_id.h"

class MobEquipmentPacket : public Packet {
public:
    ActorRuntimeID             mRuntimeId;
    NetworkItemStackDescriptor mItem;
    int32_t                    mSlot;
    int32_t                    mSelectedSlot;
    ContainerID                mContainerId;

    uint8_t mSlotByte;
    uint8_t mSelectedSlotByte;
    uint8_t mContainerIdByte;
    MobEquipmentPacket(ActorRuntimeID runtimeId, ItemStack* itemStack, int32_t slot, int32_t selectedSlot, ContainerID containerId = ContainerID::Inventory) {
        memset(this, 0x0, sizeof(MobEquipmentPacket));
        using MobEquimentPacketConstructor_t = void(__thiscall*)(MobEquipmentPacket*, ActorRuntimeID, ItemStack*, int32_t, int32_t, ContainerID);
        static MobEquimentPacketConstructor_t MobEquimentPacketConstructor = reinterpret_cast<MobEquimentPacketConstructor_t>(Addresses::MobEquimentPacket_Constructor);
        MobEquimentPacketConstructor(this, runtimeId, itemStack, slot, selectedSlot, containerId);
    }
};
