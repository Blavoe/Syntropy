#pragma once
#include "i_entity_component.h"

template<typename T>
class FlagComponent : IEntityComponent {};

struct OnGroundFlagComponent : IEntityComponent {};

struct JumpFromGroundRequestFlag {};
struct PlayerComponentFlag {};
struct HorizontalCollisionFlag {};
struct InWaterFlag {};
struct InLavaFlag {};
