#include "../navigation/navigator.h"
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
        navigator::get()->on_receive_packet(packet.get(), ignored);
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
struct view_frame {
    LocalPlayer* player{};
    std::optional<Vec2<float>> angles;
    Clock::time_point at{};
    bool first_person_hand = false, fresh = false;
};
view_frame frame;
follow_camera::controller follow;
std::mutex mouse_sample_mutex;
struct mouse_sample { std::intptr_t context = 0; short x = 0, y = 0; char flags = 0; };
mouse_sample last_mouse_move;
const char* camera_status = "waiting for a first-person step or action";

bool has_game_focus() {
    const auto owns = [](HWND window) {
        DWORD process = 0;
        return window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId();
    };
    const HWND front = GetForegroundWindow();
    if (!front) return false;
    if (owns(front)) return true;
    // ApplicationFrameHost can own the visible Bedrock window on Windows 10
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (GetGUIThreadInfo(0, &info) && info.hwndFocus) {
        if (owns(info.hwndFocus)) return true;
        if (info.hwndFocus != front && GetAncestor(info.hwndFocus, GA_ROOT) != front) return false;
    }
    const auto core = FindWindowExW(front, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
    return owns(core) && IsWindowVisible(core);
}

void steer_camera(LocalPlayer* player) {
    const auto* path = navigator::get();
    if (!path->follows_camera()) {
        follow.reset();
        frame.fresh = false;
        return;
    }
    const auto target = path->camera_target(player);
    if (!target) {
        follow.pause();
        frame.fresh = false;
        return;
    }
    const int mode = perspective.load(std::memory_order_relaxed);
    if (mode > 0 || (mode < 0 && !frame.first_person_hand)) {
        camera_status = mode > 0 ? "third person, camera is free" : "waiting for Bedrock to confirm first person";
        follow.pause();
        frame.fresh = false;
        return;
    }
    const auto now = Clock::now();
    if (frame.player != player || !frame.angles || now-frame.at>std::chrono::milliseconds(500)) {
        follow.pause();
        camera_status = "waiting for a valid world view";
        return;
    }
    if (!frame.fresh) return;
    frame.fresh = false;
    if (!has_game_focus()) {
        follow.pause();
        return;
    }
    mouse_sample mouse;
    {
        std::lock_guard lock(mouse_sample_mutex);
        mouse = last_mouse_move;
    }
    if ((!mouse.context || mouse.context != mouse_context.load(std::memory_order_relaxed)) && !follow.uses_system_mouse()) follow.use_system_mouse();
    const auto motion = follow.next(*frame.angles, *target, std::chrono::duration<double>(now.time_since_epoch()).count());
    const bool aligned = std::abs(std::remainder(target->y-frame.angles->y, 360.f)) < 2.f &&
        std::abs(target->x-frame.angles->x) < 2.f;
    if (aligned) camera_status = "camera lined up with the action";
    else if (follow.unresponsive()) camera_status = "the last frame showed no turn";
    else camera_status = "turning toward the next step or block";
    if (motion.x == 0 && motion.y == 0) return;
    if (!follow.uses_system_mouse()) {
        real_mouse(mouse.context, 0, 0, mouse.x, mouse.y, short(motion.x), short(motion.y), mouse.flags);
    } else {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dx = motion.x;
        input.mi.dy = motion.y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
        if (SendInput(1, &input, sizeof(input)) != 1) camera_status = "Windows rejected the mouse input";
    }
}

std::int64_t update(ClientInstance* client, bool flag) {
    {
        std::lock_guard lock(game_state);
        if (client != Game::clientInstance) {
            frame = {};
            follow.reset();
            hand_drawn = false;
            perspective = -1;
            std::lock_guard sample_lock(mouse_sample_mutex);
            last_mouse_move = {};
        }
        Game::clientInstance = client;
        steer_camera(Game::getLocalPlayer());
        native_miner::refresh_active();
    }
    const auto result = real_update(client, flag);
    {
        std::lock_guard lock(game_state);
        native_miner::refresh_active();
        navigator::get()->on_selection_client_update();
        observe_corrections();
    }
    return result;
}
bool chat(std::int64_t, const std::string& message) {
    std::lock_guard lock(game_state);
    if (!message.empty() && !navigator::intercept_selection_command(message))
        Game::DisplayClientMessage("[Syntropy] message blocked, type syntropy or #syntropy for commands");
    return false;
}
void tick(Actor* actor) {
    {
        std::lock_guard lock(game_state);
        auto* player = Game::getLocalPlayer();
        if (player && actor == player) navigator::get()->on_normal_tick(player);
    }
    real_tick(actor);
}
float* rotate(std::int64_t a, std::int64_t b, Actor* actor) {
    auto* result = real_rotate(a, b, actor);
    if (native_miner::current()) {
        std::lock_guard lock(game_state);
        if (actor == Game::getLocalPlayer()) native_miner::refresh_active();
    }
    return result;
}
std::int64_t render(LevelRenderer* level, ScreenContext* context, std::int64_t arg) {
    const auto result = real_render(level, context, arg);
    const bool hand = hand_drawn.exchange(false, std::memory_order_relaxed);
    std::lock_guard lock(game_state);
    auto* client = Game::clientInstance;
    if (level && context && client && navigator::get()->follows_camera()) {
        auto* hmd = client->getHMDState();
        frame = {Game::getLocalPlayer(), follow_camera::rendered_angles(hmd->lastLevelView, hmd->lastLevelProjection), Clock::now(), hand, true};
    } else frame = {};
    world_render::draw(level, context);
    return result;
}
void mouse(std::intptr_t context, char key, char pressed, short x, short y, short dx, short dy, char flags) {
    mouse_context.store(context, std::memory_order_relaxed);
    if (key == 0 && (dx || dy)) {
        std::lock_guard lock(mouse_sample_mutex);
        last_mouse_move = {context, x, y, flags};
    }
    real_mouse(context, key, pressed, x, y, dx, dy, flags);
}
void send(PacketSender* sender, Packet* packet) {
    if (packet) {
        const auto id = packet->getId();
        // slash commands can also leave through the packet sender
        if (id == PacketID::Text || id == PacketID::CommandRequest) return;
        if (id == PacketID::PlayerAuthInput || id == PacketID::MobEquipment) {
            std::lock_guard lock(game_state);
            if (id == PacketID::MobEquipment) {
                auto* e = static_cast<MobEquipmentPacket*>(packet);
                if (e->mContainerId == ContainerID::Inventory) player_util::selected_slot_server_side = e->mSelectedSlot;
            } else {
                bool ignored = false;
                navigator::get()->on_send_packet(packet, ignored);
                native_miner::apply_final_aim(packet);
            }
        }
    }
    real_send(sender, packet);
}
bool begin(GameMode* mode, const BlockPos& pos, std::uint8_t face, bool& done) {
    BlockPos target = pos;
    if (!native_miner::hook_target(mode, target, face)) {
        done = false;
        return false;
    }
    return real_start(mode, target, face, done);
}
bool dig(GameMode* mode, const BlockPos& pos, std::uint8_t face, const Vec3<float>& eye, bool& done) {
    BlockPos target = pos;
    if (!native_miner::hook_target(mode, target, face)) {
        done = false;
        return false;
    }
    return real_continue(mode, target, face, eye, done);
}
bool destroy(GameMode* mode, const BlockPos& pos, std::uint8_t face) {
    BlockPos target = pos;
    if (!native_miner::hook_target(mode, target, face) || !(target == pos)) return false;
    return real_destroy(mode, target, face);
}
void stop(GameMode* mode, const BlockPos& pos) {
    if (!native_miner::owns(mode)) real_stop(mode, pos);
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
        preferences::load();
        const auto status = MH_Initialize();
        if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
            log("couldn't initialize hooks");
            return 3;
        }
        hook_registration events;
        if (!(events.add(Addresses::ClientInstance_update, &update, real_update) &&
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
    if (!navigator::get()->is_running()) return "camera follow ready, no active route or mining action";
    if (perspective.load(std::memory_order_relaxed) > 0) return "third person, camera is free";
    return camera_status;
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
    p->displayClientMessage(text.data());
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
