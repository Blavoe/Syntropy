#pragma once

#include "../../../../render/geometry.h"

#include <array>
#include <chrono>

struct MoveInputState {
    bool mSneakDown = false;
    bool mSneakToggleDown = false;
    bool mWantDownSlow = false;
    bool mWantUpSlow = false;
    bool mBlockSelectDown = false;
    bool mAscendBlock = false;
    bool mDescendBlock = false;
    bool mJumpDown = false;
    bool mSprintDown = false;
    bool mUpLeft = false;
    bool mUpRight = false;
    bool mDownLeft = false;
    bool mDownRight = false;
    bool forward = false;
    bool backward = false;
    bool left = false;
    bool right = false;
    bool mAscend = false;
    bool mDescend = false;
    bool mChangeHeight = false;
    Vec2<float> mAnalogMoveVector{0.f, 0.f};
    bool mLookCenter = false;
    unsigned char mLookSlightDirField = 0;
    unsigned char mLookNormalDirField = 0;
    unsigned char mLookSmoothDirField = 0;
    bool mSneakInputCurrentlyDown = false;
    bool mSneakInputWasReleased = false;
    bool mSneakInputWasPressed = false;
    bool mJumpInputWasReleased = false;
    bool mJumpInputWasPressed = false;
    bool mJumpInputCurrentlyDown = false;
};

static_assert(sizeof(MoveInputState) == 40, "Unexpected 1.21.2 MoveInputState layout");

struct MoveInputComponent {
    MoveInputState mInputState;
    MoveInputState mRawInputState;
    std::chrono::steady_clock::time_point mHoldAutoJumpInWaterUntil;
    Vec2<float> mMove{0.f, 0.f};
    Vec2<float> mLookDelta{0.f, 0.f};
    Vec2<float> mInteractDir{0.f, 0.f};
    Vec3<float> mDisplacement{0.f, 0.f, 0.f};
    Vec3<float> mDisplacementDelta{0.f, 0.f, 0.f};
    Vec3<float> mCameraOrientation{0.f, 0.f, 0.f};
    bool sneaking = false;
    bool sprinting = false;
    bool mWantUp = false;
    bool mWantDown = false;
    bool jumping = false;
    bool mAutoJumpingInWater = false;
    bool mMoveInputStateLocked = false;
    bool mPersistSneak = false;
    bool mAutoJumpEnabled = false;
    bool mIsCameraRelativeMovementEnabled = false;
    bool mIsRotControlledByMoveDirection = false;
    std::array<bool, 2> mIsPaddling{false, false};

    void setSneakingInput(bool value) {
        mInputState.mSneakDown = value;
    }
};

static_assert(sizeof(MoveInputComponent) == 168, "Unexpected 1.21.2 MoveInputComponent layout");
