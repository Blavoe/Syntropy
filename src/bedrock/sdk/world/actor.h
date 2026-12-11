#pragma once
#include "../../utils/memory_util.h"
#include "../../../render/geometry.h"
#include "level/level.h"
#include "entity_id.h"
#include "actor_flags.h"
#include "components/state_vector_component.h"
#include "components/aabb_shape_component.h"
#include "components/actor_rotation_component.h"
#include "components/actor_head_rotation_component.h"
#include "components/dimension_type_component.h"
#include "components/mob_body_rotation_component.h"
#include "components/move_input_component.h"
#include "components/runtime_id_component.h"
#include "components/render_position_component.h"
#include "components/flag_component.h"
struct ActorTypeComponent { std::uint32_t id; };
class Actor {
    template<class Component, std::uintptr_t& address>
    Component* read_component() {
        using getter = Component*(__cdecl*)(__int64, __int64);
        static const auto get = reinterpret_cast<getter>(address);
        const auto base = reinterpret_cast<std::uintptr_t>(this);
        const auto registry = *reinterpret_cast<const __int64*>(base + 0x10);
        return get(registry, static_cast<__int64>(base + 0x18));
    }

public:
    EntityContext entityContext;
    CLASS_MEMBER(Level*, level, 0x250);
    CLASS_MEMBER(StateVectorComponent*, stateVector, 0x290);
    CLASS_MEMBER(AABBShapeComponent*, aabbShape, 0x298);
    CLASS_MEMBER(ActorRotationComponent*, rotation, 0x2A0);
    bool onGround() {
        return entityContext.hasComponent<OnGroundFlagComponent>();
    }
    void jumpFromGround() {
        entityContext.getOrAddComponent<FlagComponent<JumpFromGroundRequestFlag>>();
    }
    bool isInWater() const {
        return entityContext.hasComponent<FlagComponent<InWaterFlag>>();
    }
    const ActorTypeComponent* getActorTypeComponent() const {
        using Getter = const ActorTypeComponent*(__cdecl*)(void*, const EntityId*);
        const auto get = reinterpret_cast<Getter>(Addresses::try_getActorTypeComponent);
        return get ? get(&entityContext.enttRegistry, &entityContext.entity) : nullptr;
    }
    ActorHeadRotationComponent* getActorHeadRotationComponent() {
        return read_component<ActorHeadRotationComponent, Addresses::try_getActorHeadRotationComponent>();
    }
    DimensionTypeComponent* getDimensionTypeComponent() {
        return read_component<DimensionTypeComponent, Addresses::try_getDimensionTypeComponent>();
    }
    MobBodyRotationComponent* getMobBodyRotationComponent() {
        return read_component<MobBodyRotationComponent, Addresses::try_getMobBodyRotationComponent>();
    }
    MoveInputComponent* getMoveInputComponent() {
        return read_component<MoveInputComponent, Addresses::try_getMoveInputComponent>();
    }
    RuntimeIDComponent* getRuntimeIDComponent() {
        return read_component<RuntimeIDComponent, Addresses::try_getRuntimeIDComponent>();
    }
    RenderPositionComponent* getRenderPositionComponent() {
        return read_component<RenderPositionComponent, Addresses::try_getRenderPositionComponent>();
    }
    Vec3<float> getPos() {
        return stateVector->pos;
    }
    void lerpMotion(const Vec3<float>& delta) {
        MemoryUtil::CallVFunc<24, void, const Vec3<float>&>(this, delta);
    }
    bool isAlive() {
        return MemoryUtil::CallVFunc<50, bool>(this);
    }
    void swing() {
        MemoryUtil::CallVFunc<117, void>(this);
    }
    Vec3<float> getEyePos() {
        auto* eyes = getRenderPositionComponent();
        return eyes ? eyes->eyePos : getPos();
    }
    virtual bool getStatusFlag(ActorFlags flag);
    virtual void setStatusFlag(ActorFlags flag, bool value);
};
