#include "native_miner.h"
#include "pathfinder.h"

#include <cmath>

namespace {
// Inventory changes are not acknowledged in the same tick they are sent.
constexpr int slot_sync_ticks = 2;
constexpr int mining_retry_limit = 4;
constexpr int quiet_progress_limit = 20;
}

bool native_miner::valid() const {
    auto* p = Game::getLocalPlayer();
    if (!p || p != player || !p->stateVector || !Game::clientInstance || !p->level || p->level != level ||
        !p->gameMode || !p->playerInventory || !p->isAlive() ||
        Game::clientInstance->getRegion() != region) return false;
    auto* d = p->getDimensionTypeComponent();
    return d && d->type == dimension;
}
bool native_miner::click(bool down) {
    auto* ci = Game::clientInstance;
    auto* game = ci ? ci->mcGame : nullptr;
    const bool old = game ? game->mouseGrabbed : false;
    if (game) game->mouseGrabbed = true;
    const bool sent = Game::primaryClick(down);
    if (game) game->mouseGrabbed = old;
    return sent;
}
void native_miner::release() {
    const bool was_held = holding;
    holding = false;
    Game::setLeftClickDown(false);
    if (was_held) click(false);
}
void native_miner::stop(LocalPlayer* p) {
    if (current() != this) {
        player = nullptr;
        holding = false;
        return;
    }
    active.store(nullptr, std::memory_order_release);
    release();
    if (p == player && valid()) p->gameMode->stopDestroyBlock(target);
    player = nullptr;
}
bool native_miner::safe_target() const {
    const auto water = from_water ? pathfinder::water_contact(player, region) : std::nullopt;
    return pathfinder::can_safely_break(region, target, allow_containers, water);
}
bool native_miner::begin(LocalPlayer* p, const BlockPos& pos, int tool, bool containers, bool wet) {
    if (current() && current() != this) return false;
    stop(p);
    if (!p || !p->level || !p->getDimensionTypeComponent() || !Game::clientInstance || tool < 0 || tool > 8) return false;
    const auto side = pathfinder::mining_face(Game::clientInstance->getRegion(), p->getEyePos(), pos, 4.25f);
    if (!side) return false;
    player = p;
    level = p->level;
    region = Game::clientInstance->getRegion();
    dimension = p->getDimensionTypeComponent()->type;
    target = pos;
    slot = tool;
    allow_containers = containers;
    from_water = wet;
    expected_item_id = inventory_util::get_item_id(inventory_util::getItem(slot));
    sync = slot_sync_ticks;
    age = quiet = retries = cooldown = 0;
    progress = last_progress = 0.f;
    failed = false;
    face = *side;
    inventory_util::switch_slot(uint8_t(slot));
    if (player_util::selected_slot_server_side != uint32_t(slot)) inventory_util::send_mob_equipment(uint16_t(slot));
    active.store(this, std::memory_order_release);
    refresh();
    return true;
}
void native_miner::refresh() {
    if (current() != this) return;
    if (!valid()) {
        stop(nullptr);
        return;
    }
    if (pathfinder::is_air_like(region->getBlock(target))) {
        release();
        return;
    }
    // Don't keep the mouse held if a user swaps the tool or the target becomes unsafe.
    if (player->playerInventory->selectedSlot != slot ||
        inventory_util::get_item_id(inventory_util::getItem(slot)) != expected_item_id ||
        !safe_target()) {
        release();
        return;
    }
    auto eye = player->getEyePos();
    const auto aim = pathfinder::face_point(target, face);
    const auto angle = math::norm_angles(eye.CalcAngle(aim));
    {
        std::lock_guard lock(aim_mutex);
        rotation = angle;
    }

    auto* hit = level->getHitResult();
    if (hit) {
        const float dx = aim.x-eye.x, dy = aim.y-eye.y, dz = aim.z-eye.z;
        const float length = std::sqrt(dx*dx+dy*dy+dz*dz);
        hit->type = HitResultType::BLOCK;
        hit->blockPos = target;
        hit->selectedFace = face;
        hit->startPos = eye;
        hit->endPos = aim;
        if (length > .0001f) hit->rayDirection = {dx/length, dy/length, dz/length};
    }
    if (holding) Game::setLeftClickDown(true);
}
native_miner::mining_result native_miner::tick(LocalPlayer* p) {
    if (current() != this || p != player || !valid() || failed) return mining_result::Failed;
    if (pathfinder::is_air_like(region->getBlock(target))) {
        release();
        return mining_result::Air;
    }
    if (inventory_util::get_item_id(inventory_util::getItem(slot)) != expected_item_id || !safe_target()) {
        release();
        return mining_result::Failed;
    }
    const auto side = pathfinder::mining_face(region, p->getEyePos(), target, 4.25f);
    if (!side) {
        release();
        return mining_result::Failed;
    }
    face = *side;
    if (p->playerInventory->selectedSlot != slot || player_util::selected_slot_server_side != uint32_t(slot)) {
        release();
        inventory_util::switch_slot(uint8_t(slot));
        inventory_util::send_mob_equipment(uint16_t(slot));
        sync = slot_sync_ticks;
    }
    refresh();
    if (sync > 0) {
        --sync;
        return mining_result::Waiting;
    }
    if (cooldown > 0) {
        --cooldown;
        return mining_result::Waiting;
    }
    if (!holding) {
        holding = true;
        refresh();
        if (!click(true)) {
            release();
            cooldown = 2;
            if (++retries > mining_retry_limit) failed = true;
            return mining_result::Waiting;
        }
        refresh();
        age = quiet = 0;
        last_progress = 0.f;
    }
    ++age;
    const float raw = p->gameMode->destroyProgress;
    progress = std::isfinite(raw) ? std::clamp(raw, 0.f, 1.f) : 0.f;
    if (std::abs(progress-last_progress) > .00001f) quiet = 0;
    else ++quiet;
    last_progress = progress;
    const float rate = p->gameMode->getDestroyRate(region->getBlock(target));
    const int expected_ticks = std::isfinite(rate) && rate > 0.f
        ? int(std::min(12000.f, std::ceil(1.f / rate))) : 200;

    // The destroy rate is only an estimate, so give the server plenty of time.
    // No progress for a full second is a different story: restart that click.
    const bool frozen = quiet >= quiet_progress_limit;
    const bool overdue = age > std::max(80, expected_ticks * 4 + 40);
    if (frozen || overdue) {
        release();
        // Don't route our own stopDestroyBlock call back into the active mining hook.
        active.store(nullptr, std::memory_order_release);
        p->gameMode->stopDestroyBlock(target);
        active.store(this, std::memory_order_release);
        cooldown = 2;
        age = quiet = 0;
        ++retries;
        Game::DisplayClientMessage("[mining] %d %d %d: progress=%d%% retries=%d", target.x, target.y, target.z, int(progress*100), retries);
        if (retries > mining_retry_limit) failed = true;
    }
    return failed ? mining_result::Failed : mining_result::Mining;
}
std::string native_miner::diagnostic() const {
    return "native="+std::to_string(int(progress*100))+"% held="+(holding ? "yes" : "no")+
        " wait="+std::to_string(sync+cooldown)+" restart="+std::to_string(retries);
}
bool native_miner::owns(GameMode* mode) {
    auto* m = current();
    return m && m->valid() && m->player->gameMode == mode;
}
bool native_miner::hook_target(GameMode* mode, BlockPos& pos, uint8_t& out_face) {
    auto* m = current();
    if (!m || !owns(mode)) return true;
    if (!m->holding || pathfinder::is_air_like(m->region->getBlock(m->target)) ||
       !m->safe_target()) return false;
    pos = m->target;
    out_face = m->face;
    return true;
}
void native_miner::apply_final_aim(Packet* packet) {
    auto* m = current();
    if (!m || !packet || packet->getId() != PacketID::PlayerAuthInput) return;
    auto* auth = static_cast<PlayerAuthInputPacket*>(packet);
    std::lock_guard lock(m->aim_mutex);
    auth->rotation = m->rotation;
    auth->headYaw = m->rotation.y;
}
