#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#define CLASS_MEMBER(type, name, offset) \
    __declspec(property(get=get##name, put=set##name)) type name; \
    inline type& get##name() { return *reinterpret_cast<type*>(reinterpret_cast<std::uintptr_t>(this) + offset); } \
    inline void set##name(type value) { get##name() = value; }
#include "../sdk/addresses.h"
namespace MemoryUtil {
template<unsigned Index, class R, class... Args>
inline R CallVFunc(void* self, Args... args) {
    using Fn = R(__fastcall*)(void*, Args...);
    return (*static_cast<Fn**>(self))[Index](self, args...);
}
}
