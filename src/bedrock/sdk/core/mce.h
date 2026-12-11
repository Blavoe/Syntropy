#pragma once
#include "../../utils/memory_util.h"

#include "hashed_string.h"

namespace mce {
    struct Color {
        union {
            struct {
                float r, g, b, a;
            };
            float arr[4];
        };

        Color(float red = 1.f, float green = 1.f, float blue = 1.f, float alpha = 1.f) {
            this->r = red;
            this->g = green;
            this->b = blue;
            this->a = alpha;
        }
    };

    struct Camera;

    struct MaterialPtr {
        static MaterialPtr* createMaterial(const HashedString& name) {
            auto* registry = reinterpret_cast<void*>(Addresses::MaterialRegistry);
            if (!registry || !*static_cast<void**>(registry)) return nullptr;
            return MemoryUtil::CallVFunc<1, MaterialPtr*, const HashedString&>(registry, name);
        }
    };
}
