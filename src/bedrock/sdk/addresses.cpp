#include "addresses.h"
#include <libhat/scanner.hpp>
#include <windows.h>
#include <cstring>

namespace {
enum class Kind { Direct, Call, Relative };
struct Binding { std::uintptr_t* address; const char* name; Kind kind; const char* signature; };
const Binding table[] = {
#include "bindings.inc"
};
}
bool Addresses::resolve() {
    for (const auto& b:table) {
        const auto pattern = hat::parse_signature(b.signature);
        if (!pattern.has_value()) return false;
        const auto found = hat::find_pattern(pattern.value(), ".text");
        if (!found.has_result()) {
            OutputDebugStringA(b.name);
            OutputDebugStringA(" unavailable in this Minecraft build\n");
            if (b.address == &MinecraftPackets_createPacket || b.address == &ItemStack_getDestroySpeed ||
                b.address == &ItemInHandRenderer_render || b.address == &Options_getViewPerspective || b.address == &try_getActorTypeComponent) continue;
            return false;
        }
        auto address = reinterpret_cast<std::uintptr_t>(found.get());
        if (b.kind != Kind::Direct) {
            const unsigned offset = b.kind == Kind::Call ? 1U : 3U;
            std::int32_t relative{};
            std::memcpy(&relative, reinterpret_cast<void*>(address+offset), sizeof(relative));
            address += offset+sizeof(relative)+relative;
        }
        *b.address = address;
    }
    return true;
}
