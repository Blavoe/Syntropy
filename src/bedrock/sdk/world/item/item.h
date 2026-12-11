#pragma once
#include "../../../utils/memory_util.h"

class ItemStackBase;
class ItemStack;
class Block;

class Item {
public:
    CLASS_MEMBER(std::string, texture_name, 0x60);
    CLASS_MEMBER(uint16_t, itemId, 0xA2);

    CLASS_MEMBER(std::string, rawName, 0xD0);
};
