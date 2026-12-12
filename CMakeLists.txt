cmake_minimum_required(VERSION 3.23)
project(Syntropy VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Syntropy.dll requires the Windows x64 MSVC ABI")
endif()
# bedrock and this dll exchange stl objects, debug iterators change their layout
# even a debug build needs the release runtime here
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
add_compile_definitions(_ITERATOR_DEBUG_LEVEL=0)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
enable_language(C)
include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(LIBHAT_INSTALL_TARGET OFF CACHE BOOL "" FORCE)
set(LIBHAT_TESTING OFF CACHE BOOL "" FORCE)
set(LIBHAT_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(libhat
    GIT_REPOSITORY https://github.com/BasedInc/libhat.git
    GIT_TAG bf17bf18e9ea52d12f26ad5fd25376176e0272ed) # v0.11.1
FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG c3fcafdc10146beb5919319d0683e44e3c30d537) # v1.3.4
FetchContent_Declare(entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG 4a2d1a8541228a90e02a873dba6a980506c42c03) # v3.14.0
FetchContent_MakeAvailable(libhat minhook entt)

add_library(Syntropy SHARED
    src/bedrock/client.cpp
    src/bedrock/sdk/addresses.cpp
    src/bedrock/inventory.cpp
    src/bedrock/world_render.cpp
    src/client/preferences.cpp
    src/navigation/block_actions.cpp
    src/navigation/commands.cpp
    src/navigation/mob_avoidance.cpp
    src/navigation/movement.cpp
    src/navigation/syntropy_miner.cpp
    src/navigation/syntropy_navigation.cpp
    src/navigation/syntropy_path.cpp
    src/navigation/route_planning.cpp
    src/navigation/route_render.cpp
    src/navigation/selection_job.cpp
    src/navigation/settings.cpp
    src/render/neon_path.cpp
    src/render/render_batch.cpp
)
target_include_directories(Syntropy PRIVATE third_party/json)
target_compile_definitions(Syntropy PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(Syntropy PRIVATE /utf-8 /bigobj /W3 /Zi)
# keep symbols for the exact dll without dropping the release linker optimizations
target_link_options(Syntropy PRIVATE /DEBUG:FULL /INCREMENTAL:NO
    "$<$<NOT:$<CONFIG:Debug>>:/OPT:REF>"
    "$<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>"
)
target_link_libraries(Syntropy PRIVATE libhat::libhat minhook EnTT::EnTT Shell32 Ole32 Uuid Version User32)
set_target_properties(Syntropy PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
install(TARGETS Syntropy RUNTIME DESTINATION . COMPONENT SyntropyRuntime)
install(FILES "$<TARGET_PDB_FILE:Syntropy>" DESTINATION . COMPONENT SyntropyRuntime)
install(FILES README.md LICENSE DESTINATION . COMPONENT SyntropyRuntime)
install(FILES licenses/GPL-3.0.txt DESTINATION licenses COMPONENT SyntropyRuntime)
install(FILES third_party/json/LICENSE.MIT DESTINATION licenses RENAME json.txt COMPONENT SyntropyRuntime)
install(FILES "${libhat_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME libhat.txt COMPONENT SyntropyRuntime)
install(FILES "${minhook_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses RENAME minhook.txt COMPONENT SyntropyRuntime)
install(FILES "${entt_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME entt.txt COMPONENT SyntropyRuntime)
