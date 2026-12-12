#include "../navigation/syntropy_navigation.h"
#include "../client/preferences.h"
#include "world_render.h"
#include "follow_camera.h"
#include <chrono>
#include <MinHook.h>
#include <windows.h>
#include <appmodel.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shlobj.h>

#if !defined(_M_X64)
#error the Bedrock adapter requires x64
#endif

namespace {
std::recursive_mutex game_state;
std::atomic<std::intptr_t> mouse_context{0};
std::atomic<int> perspective{-1};
using Perspective = int(*)(std::int64_t);
Perspective real_perspective{};
int read_perspective(std::int64_t options) {
    const int value = real_perspective(options);
    perspective.store(value >= 0 && value <= 2 ? value : -1, std::memory_order_relaxed);
    return value;
}
using Update = std::int64_t(*)(ClientInstance*, bool);
using Chat = bool(*)(std::int64_t, const std::string&);
using Tick = void(*)(Actor*);
using Rotate = float*(*)(std::int64_t, std::int64_t, Actor*);
using Render = std::int64_t(*)(LevelRenderer*, ScreenContext*, std::int64_t);
using Mouse = void(*)(std::intptr_t, char, char, short, short, short, short, char);
using DrawHand = void(*)(std::int64_t, void*, std::uint8_t);
DrawHand real_hand{};
std::atomic_bool hand_drawn{false};
void draw_hand(std::int64_t self, void* context, std::uint8_t flags) {
    if (context) hand_drawn.store(true, std::memory_order_relaxed);
    real_hand(self, context, flags);
}
// the native member returns its string through rdx, keep that storage explicit
using PotionName = void*(*)(const void*, void*, std::int32_t);
PotionName real_potion_name{};
void* potion_name(const void* potion, void* result, std::int32_t kind) {
    if (potion) return real_potion_name(potion, result, kind);
    // a missing definition reaches two native reads, stop it before either name builder
    // let bedrock construct its own short string, theres no item or inventory write here
    using StringConstruct = void*(*)(void*, const char*, std::size_t);
    constexpr char fallback[] = "unknown potion";
    return reinterpret_cast<StringConstruct>(Addresses::String_construct)(result, fallback, sizeof(fallback)-1);
}
using Send = void(*)(PacketSender*, Packet*);
using StartBreak = bool(*)(GameMode*, const BlockPos&, std::uint8_t, bool&);
using Destroy = bool(*)(GameMode*, const BlockPos&, std::uint8_t);
using ContinueBreak = bool(*)(GameMode*, const BlockPos&, std::uint8_t, const Vec3<float>&, bool&);
using StopBreak = void(*)(GameMode*, const BlockPos&);
using Correction = void(*)(const float*, const float*, const float*, std::shared_ptr<Packet>);
Update real_update{};
Chat real_chat{};
Tick real_tick{};
Render real_render{};
Mouse real_mouse{};
Rotate real_rotate{};
Send real_send{};
StartBreak real_start{};
Destroy real_destroy{};
ContinueBreak real_continue{};
StopBreak real_stop{};
Correction real_correction{};
bool correction_attempted = false;
void log(const char* text) {
    OutputDebugStringA(text);
    OutputDebugStringA("\n");
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) return;
    const std::filesystem::path dir = std::filesystem::path(raw)/L"Syntropy";
    CoTaskMemFree(raw);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!ec) std::ofstream(dir/L"startup.log", std::ios::app)<<text<<'\n';
}

void log_native_bindings() {
    const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"Minecraft.Windows.exe"));
    if (!image) return;
    const struct { const char* name; std::uintptr_t address; } bindings[] = {
        {"client update", Addresses::ClientInstance_update}, {"actor rotation", Addresses::ActorRotation},
        {"world render", Addresses::LevelRenderer_renderLevel}, {"hand render", Addresses::ItemInHandRenderer_render},
        {"material registry", Addresses::MaterialRegistry}, {"mesh submit", Addresses::MeshHelpers_renderMeshImmediately},
        {"tess begin", Addresses::Tessellator_begin}, {"tess color", Addresses::Tessellator_color},
        {"tess vertex", Addresses::Tessellator_vertex}, {"destroy rate", Addresses::GameMode_getDestroyRate},
        {"tool speed", Addresses::ItemStack_getDestroySpeed},
        {"potion name", Addresses::Potion_getDisplayName}, {"native string", Addresses::String_construct}
    };
    // Windows reports an image offset, keep the same basis so a crash can be matched to this build
    log("Syntropy pathfinding-08");
    log("native bindings for Bedrock 1.21.2.02");
    for (const auto& binding : bindings) {
        if (binding.address < image) continue;
        char line[128]{};
        std::snprintf(line, sizeof(line), "%s rva=0x%llx", binding.name,
            static_cast<unsigned long long>(binding.address-image));
        log(line);
    }
}

bool compatible_game() {
    if (!GetModuleHandleW(L"Minecraft.Windows.exe")) return false;
    WCHAR exe[MAX_PATH]{};
    if (auto n = GetModuleFileNameW(nullptr, exe, MAX_PATH); n > 0 && n<MAX_PATH) {
        DWORD dummy = 0;
        std::vector<std::byte> bytes(GetFileVersionInfoSizeW(exe, &dummy));
        if (!bytes.empty() && GetFileVersionInfoW(exe, 0, static_cast<DWORD>(bytes.size()), bytes.data())) {
            VS_FIXEDFILEINFO* info = nullptr;
            UINT length = 0;
            if (VerQueryValueW(bytes.data(), L"\\", reinterpret_cast<void**>(&info), &length) &&
                length >= sizeof(*info) && info && info->dwSignature == VS_FFI_SIGNATURE &&
                HIWORD(info->dwFileVersionMS) == 1 && LOWORD(info->dwFileVersionMS) == 21 &&
                HIWORD(info->dwFileVersionLS) == 2 && LOWORD(info->dwFileVersionLS) == 2) return true;
        }
    }
    UINT32 size = 0;
    if (GetCurrentPackageId(&size, nullptr) != ERROR_INSUFFICIENT_BUFFER) return false;
    std::vector<BYTE> data(size);
    if (GetCurrentPackageId(&size, data.data()) != ERROR_SUCCESS) return false;
    const auto v = reinterpret_cast<const PACKAGE_ID*>(data.data())->version;
    return v.Major == 1 && v.Minor == 21 && v.Build == 202 && v.Revision == 0;
}
std::uintptr_t slot(std::uintptr_t table, std::size_t index) {
    return table ? reinterpret_cast<const std::uintptr_t*>(table)[index] : 0;
}
void corrected(const float* a, const float* b, const float* c, std::shared_ptr<Packet> packet) {
    bool ignored = false;
    if (packet && packet->getId() == PacketID::CorrectPlayerMovePrediction)
        Syntropy_navigation::get()->on_receive_packet(packet.get(), ignored);
    real_correction(a, b, c, std::move(packet));
}
void observe_corrections() {
    if (correction_attempted || !Game::getLocalPlayer()) return;
    correction_attempted = true;
    if (!Addresses::MinecraftPackets_createPacket) return;
    using Factory = std::shared_ptr<Packet>(*)(PacketID);
    auto example = reinterpret_cast<Factory>(Addresses::MinecraftPackets_createPacket)(PacketID::CorrectPlayerMovePrediction);
    if (!example || !example->packetHandler || !example->packetHandler->vTable) return;
    auto* target = reinterpret_cast<void*>(example->packetHandler->vTable[1]);
    if (target && MH_CreateHook(target, reinterpret_cast<void*>(&corrected), reinterpret_cast<void**>(&real_correction)) == MH_OK) {
        if (MH_EnableHook(target) != MH_OK) MH_RemoveHook(target);
    }
}

using Clock = std::chrono::steady_clock;
follow_camera::controller follow;
LocalPlayer* camera_player{};
std::optional<Vec2<float>> camera_target_snapshot;
std::atomic<const char*> camera_status{"waiting for a first-person step or action"};

bool has_game_focus() {
    const auto owns = [](HWND window) {
        DWORD process = 0;
        return window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId();
    };
    const HWND front = GetForegroundWindow();
    if (!front) return false;
    if (owns(front)) return true;
    // the framed UWP window needs extra checks, not another window tree walk every frame
    static thread_local HWND last_front{};
    static thread_local Clock::time_point last_check{};
    static thread_local bool last_result = false;
    const auto now = Clock::now();
    if (front == last_front && now-last_check<std::chrono::milliseconds(90)) return last_result;
    last_front = front;
    last_check = now;
    // ApplicationFrameHost can own the visible Bedrock window on Windows 10
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (GetGUIThreadInfo(0, &info) && info.hwndFocus) {
        if (owns(info.hwndFocus)) return last_result = true;
        if (info.hwndFocus != front && GetAncestor(info.hwndFocus, GA_ROOT) != front) return last_result = false;
    }
    const auto core = FindWindowExW(front, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
    return last_result = owns(core) && IsWindowVisible(core);
}

void steer_camera(std::optional<Vec2<float>> visible, bool first_person_hand) {
    const auto* path = Syntropy_navigation::get();
    if (!path->follows_camera()) {
        follow.reset();
        return;
    }
    if (!camera_target_snapshot) {
        follow.pause();
        return;
    }
    const auto& target = camera_target_snapshot;
    const int mode = perspective.load(std::memory_order_relaxed);
    if (mode > 0 || (mode < 0 && !first_person_hand)) {
        camera_status = mode > 0 ? "third person, camera is free" : "waiting for Bedrock to confirm first person";
        follow.pause();
        return;
    }
    if (!visible) {
        follow.pause();
        camera_status = "waiting for a valid world view";
        return;
    }
    if (!has_game_focus()) {
        follow.pause();
        return;
    }
    const auto now = Clock::now();
    const auto motion = follow.next(*visible, *target, std::chrono::duration<double>(now.time_since_epoch()).count());
    const bool aligned = std::abs(std::remainder(target->y-visible->y, 360.f)) < 2.f &&
        std::abs(target->x-visible->x) < 2.f;
    if (aligned) camera_status = "camera lined up with the action";
    else if (follow.unresponsive()) camera_status = "the last frame showed no turn";
    else camera_status = "turning toward the next step or block";
    if (motion.x == 0 && motion.y == 0) return;
    // the native mouse handler belongs to the input thread, send frame paced turns through Windows
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = motion.x;
    input.mi.dy = motion.y;
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
    if (SendInput(1, &input, sizeof(input)) != 1) {
        follow.pause();
        camera_status = "Windows rejected the mouse input";
    }
}

std::int64_t update(ClientInstance* client, bool flag) {
    {
        std::lock_guard lock(game_state);
        if (client != Game::clientInstance) {
            inventory_util::reset_equipment();
            follow.reset();
            camera_player = nullptr;
            camera_target_snapshot.reset();
            hand_drawn = false;
            perspective = -1;
        }
        Game::clientInstance = client;
        Syntropy_miner::refresh_active();
    }
    const auto result = real_update(client, flag);
    {
        std::lock_guard lock(game_state);
        Syntropy_miner::refresh_active();
        Syntropy_navigation::get()->on_selection_client_update();
        observe_corrections();
        // snapshot action angles on the game update thread, only smooth them on render
        camera_player = Game::getLocalPlayer();
        static bool announced = false;
        if (!announced && camera_player && camera_player->level && camera_player->stateVector &&
            Game::clientInstance && Game::clientInstance->getRegion()) {
            announced = true;
            Game::DisplayClientMessage("Ready! Type #syntropy for commands");
        }
        camera_target_snapshot = Syntropy_navigation::get()->camera_target(camera_player);
    }
    return result;
}
bool chat(std::int64_t, const std::string& message) {
    std::lock_guard lock(game_state);
    if (!message.empty() && !Syntropy_navigation::intercept_selection_command(message))
        Game::DisplayClientMessage("message blocked, type syntropy or #syntropy for commands");
    return false;
}
void tick(Actor* actor) {
    {
        std::lock_guard lock(game_state);
        auto* player = Game::getLocalPlayer();
        if (player && actor == player) Syntropy_navigation::get()->on_normal_tick(player);
    }
    real_tick(actor);
}
float* rotate(std::int64_t a, std::int64_t b, Actor* actor) {
    auto* result = real_rotate(a, b, actor);
    if (Syntropy_miner::current()) {
        std::lock_guard lock(game_state);
        if (actor == Game::getLocalPlayer()) Syntropy_miner::refresh_active();
    }
    return result;
}
std::int64_t render(LevelRenderer* level, ScreenContext* context, std::int64_t arg) {
    const auto result = real_render(level, context, arg);
    static thread_local bool drawing = false;
    if (drawing) return result;
    struct frame_guard { bool& active; ~frame_guard() { active = false; } } guard{drawing};
    drawing = true;
    const bool hand = hand_drawn.exchange(false, std::memory_order_relaxed);
    bool has_geometry = false;
    {
        std::lock_guard lock(game_state);
        auto* client = Game::clientInstance;
        if (client && level && context && Syntropy_navigation::get()->follows_camera()) {
            auto* player = Game::getLocalPlayer();
            auto* hmd = player && player == camera_player ? client->getHMDState() : nullptr;
            // use the same rendered view for every turn, not a sample left for the next game tick
            if (hmd) steer_camera(follow_camera::rendered_angles(hmd->lastLevelView, hmd->lastLevelProjection), hand);
        } else follow.pause();
        has_geometry = world_render::prepare(level, context);
    }
    // native tessellation no longer holds the movement and packet callback lock
    if (has_geometry) world_render::submit(context);
    return result;
}
void mouse(std::intptr_t context, char key, char pressed, short x, short y, short dx, short dy, char flags) {
    mouse_context.store(context, std::memory_order_relaxed);
    real_mouse(context, key, pressed, x, y, dx, dy, flags);
}
void send(PacketSender* sender, Packet* packet) {
    if (packet) {
        const auto id = packet->getId();
        // slash commands can also leave through the packet sender
        if (id == PacketID::Text || id == PacketID::CommandRequest) return;
        if (id == PacketID::MobEquipment) {
            const auto* equipment = static_cast<MobEquipmentPacket*>(packet);
            const auto actor = equipment->mRuntimeId.id;
            const int selected = equipment->mSelectedSlot;
            const auto container = equipment->mContainerId;
            real_send(sender, packet);
            // this only observes the native sender, it isnt a server acknowledgement
            std::lock_guard lock(game_state);
            inventory_util::observe_equipment(actor, selected, container);
            return;
        }
        if (id == PacketID::PlayerAuthInput) {
            std::lock_guard lock(game_state);
            bool ignored = false;
            Syntropy_navigation::get()->on_send_packet(packet, ignored);
            Syntropy_miner::apply_final_aim(packet);
        }
    }
    real_send(sender, packet);
}
bool begin(GameMode* mode, const BlockPos& pos, std::uint8_t face, bool& done) {
    BlockPos target = pos;
    bool allowed;
    {
        std::lock_guard lock(game_state);
        allowed = Syntropy_miner::hook_target(mode, target, face);
    }
    if (!allowed) {
        done = false;
        return false;
    }
    return real_start(mode, target, face, done);
}
bool dig(GameMode* mode, const BlockPos& pos, std::uint8_t face, const Vec3<float>& eye, bool& done) {
    BlockPos target = pos;
    bool allowed;
    {
        std::lock_guard lock(game_state);
        allowed = Syntropy_miner::hook_target(mode, target, face);
    }
    if (!allowed) {
        done = false;
        return false;
    }
    return real_continue(mode, target, face, eye, done);
}
bool destroy(GameMode* mode, const BlockPos& pos, std::uint8_t face) {
    BlockPos target = pos;
    bool allowed;
    {
        std::lock_guard lock(game_state);
        allowed = Syntropy_miner::hook_target(mode, target, face);
    }
    if (!allowed || !(target == pos)) return false;
    return real_destroy(mode, target, face);
}
void stop(GameMode* mode, const BlockPos& pos) {
    bool owned;
    {
        // only the selection snapshot needs our lock, Bedrock runs after its released
        std::lock_guard lock(game_state);
        owned = Syntropy_miner::owns(mode);
    }
    if (!owned) real_stop(mode, pos);
}

// roll back only the hooks added by this registration
class hook_registration {
    std::vector<void*> targets;
    bool committed = false;
public:
    template<class Fn> bool add(std::uintptr_t address, Fn replacement, Fn& original) {
        auto* p = reinterpret_cast<void*>(address);
        if (!p || MH_CreateHook(p, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original)) != MH_OK)
            return false;
        targets.push_back(p);
        return MH_QueueEnableHook(p) == MH_OK;
    }
    bool enable() {
        committed = MH_ApplyQueued() == MH_OK;
        return committed;
    }
    ~hook_registration() {
        if (committed) return;
        for (auto* p:targets) MH_QueueDisableHook(p);
        MH_ApplyQueued();
        for (auto* p:targets) MH_RemoveHook(p);
    }
};
DWORD WINAPI start(void*) {
    try {
        if (!compatible_game()) {
            log("requires Minecraft Bedrock for Windows x64 1.21.2.02 (package 1.21.202.0)");
            return 1;
        }
        if (!Addresses::resolve()) {
            log("a required game function is missing, Syntropy didn't start");
            return 2;
        }
        log_native_bindings();
        preferences::load();
        const auto status = MH_Initialize();
        if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
            log("couldn't initialize hooks");
            return 3;
        }
        hook_registration events;
        if (!(events.add(Addresses::Potion_getDisplayName, &potion_name, real_potion_name) &&
              events.add(Addresses::ClientInstance_update, &update, real_update) &&
              events.add(Addresses::ClientInstanceScreenModel_sendChatMessage, &chat, real_chat) &&
              events.add(slot(Addresses::PlayerVTable, 26), &tick, real_tick) &&
              events.add(Addresses::ActorRotation, &rotate, real_rotate) &&
              events.add(Addresses::LevelRenderer_renderLevel, &render, real_render) &&
              events.add(Addresses::KeyMouseFunc, &mouse, real_mouse) &&
              events.add(slot(Addresses::PacketSenderVTable, 1), &send, real_send) &&
              events.add(slot(Addresses::GameModeVTable, 1), &begin, real_start) &&
              events.add(slot(Addresses::GameModeVTable, 2), &destroy, real_destroy) &&
              events.add(slot(Addresses::GameModeVTable, 3), &dig, real_continue) &&
              events.add(slot(Addresses::GameModeVTable, 4), &stop, real_stop))) {
            log("couldn't register all Syntropy callbacks");
            return 4;
        }
        if (!events.enable()) {
            log("couldn't enable the Syntropy callbacks");
            return 5;
        }
        hook_registration camera;
        if (!camera.add(Addresses::Options_getViewPerspective, &read_perspective, real_perspective) || !camera.enable())
            log("perspective unavailable, checking the first-person hand pass instead");
        hook_registration hand;
        if (!hand.add(Addresses::ItemInHandRenderer_render, &draw_hand, real_hand) || !hand.enable())
            log("hand pass unavailable, using the game perspective");
        log("potion name guard ready");
        log("Syntropy is ready, type #syntropy for commands");
    } catch (...) {
        log("Syntropy failed to start");
        return 6;
    }
    return 0;
}
}

ClientInstance* Game::clientInstance = nullptr;
const char* Game::followCameraStatus() {
    if (!Syntropy_navigation::get()->is_running()) return "camera follow ready, no active route or mining action";
    if (perspective.load(std::memory_order_relaxed) > 0) return "third person, camera is free";
    return camera_status.load(std::memory_order_relaxed);
}
bool Game::primaryClick(bool pressed) {
    const auto context = mouse_context.load(std::memory_order_relaxed);
    if (!real_mouse || !context) return false;
    real_mouse(context, 1, pressed, 0, 0, 0, 0, 0);
    return true;
}
bool Game::setLeftClickDown(bool pressed) {
    const auto context = mouse_context.load(std::memory_order_relaxed);
    if (!context) return false;
    *reinterpret_cast<bool*>(context+0x11) = pressed;
    return true;
}
void Game::DisplayClientMessage(const char* format, ...) {
    auto* p = getLocalPlayer();
    if (!p) return;
    std::array<char, 2048> text{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(text.data(), text.size(), format, args);
    va_end(args);
    // keep the prefix here so every command and mining message uses the same colors
    const std::string prefix = "\u00a7r\u00a7f[\u00a79Syntropy\u00a7f] ";
    p->displayClientMessage(prefix + text.data());
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (!GetModuleHandleW(L"Minecraft.Windows.exe")) return FALSE;
        DisableThreadLibraryCalls(module);
        // the callbacks stay registered for the whole session
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(module), &self)) return FALSE;
        HANDLE worker = CreateThread(nullptr, 0, &start, nullptr, 0, nullptr);
        if (!worker) return FALSE;
        CloseHandle(worker);
    }
    return TRUE;
}
