#pragma once
enum class PacketID : int {
    Text = 0x09,
    MobEquipment = 0x1F,
    CommandRequest = 0x4D,
    PlayerAuthInput = 0x90,
    CorrectPlayerMovePrediction = 0xA1
};
