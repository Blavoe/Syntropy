#include "syntropy_miner.h"
#include "syntropy_path.h"

#include <cmath>

namespace {
constexpr int mining_retry_limit = 4;
constexpr int quiet_progress_limit = 20;
}

bool Syntropy_miner::valid() const {
    auto* p = Game::getLocalPlayer();
    if (!p || p != player || !p->stateVector || !Game::clientInstance || !p->level || p->level != level ||
        !p->gameMode || !p->playerInventory || !p->isAlive() ||
        Game::clientInstance->getRegion() != region) return false;
    auto* d = p->getDimensionTypeComponent();
    return d && d->type == dimension;
}
bool Syntropy_miner::click(bool down) {
    auto* ci = Game::clientInstance;
    auto* game = ci ? ci->mcGame : nullptr;
    const bool old = game ? game->mouseGrabbed : false;
    if (game) game->mouseGrabbed = true;
    const bool sent = Game::primaryClick(down);
    if (game) game->mouseGrabbed = old;
    return sent;
}
void Syntropy_miner::release() {
    const bool was_held = holding;
    holding = false;
    Game::setLeftClickDown(false);
    if (was_held) click(false);
}
void Syntropy_miner::stop(LocalPlayer* p) {
    if (current() != this) {
        player = nullptr;
        holding = false;
        hand.reset();
        return;
    }
    active.store(nullptr, std::memory_order_release);
    release();
    if (p == player && valid()) p->gameMode->stopDestroyBlock(target);
    player = nullptr;
    hand.reset();
}
bool Syntropy_miner::safe_target() const {
    const auto water = from_water ? Syntropy_path::water_contact(player, region) : std::nullopt;
    return Syntropy_path::can_safely_break(region, target, allow_containers, water);
}
bool Syntropy_miner::begin(LocalPlayer* p, const BlockPos& pos, int tool, bool containers, bool wet) {
    if (current() && current() != this) return false;
    stop(p);
    if (!p || !p->level || !p->getDimensionTypeComponent() || !Game::clientInstance || !p->playerInventory || tool < 0 || tool > 8) return false;
    const auto side = Syntropy_path::mining_face(Game::clientInstance->getRegion(), p->getEyePos(), pos, 4.25f);
    if (!side) return false;
    player = p;
    level = p->level;
    region = Game::clientInstance->getRegion();
    dimension = p->getDimensionTypeComponent()->type;
    target = pos;
    slot = tool;
    allow_containers = containers;
    from_water = wet;
    age = quiet = retries = cooldown = 0;
    progress = best_progress = 0.f;
    failed = stalled = made_progress = false;
    face = *side;
    hand_status = inventory_util::hand_state::waiting;
    if (!hand.begin(slot)) {
        player = nullptr;
        return false;
    }
    active.store(this, std::memory_order_release);
    refresh();
    return true;
}
void Syntropy_miner::refresh() {
    if (current() != this) return;
    if (!valid()) {
        stop(nullptr);
        return;
    }
    if (Syntropy_path::is_air_like(region->getBlock(target))) {
        release();
        return;
    }
    // release the click if the tool changed or the cut is no longer safe
    if (!hand.current() || !safe_target()) {
        release();
        return;
    }
    auto eye = player->getEyePos();
    const auto aim = Syntropy_path::face_point(target, face);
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
Syntropy_miner::mining_result Syntropy_miner::tick(LocalPlayer* p) {
    if (current() != this || p != player || !valid() || failed) return mining_result::Failed;
    if (stalled) return mining_result::Stalled;
    if (Syntropy_path::is_air_like(region->getBlock(target))) {
        release();
        return mining_result::Air;
    }
    if (!safe_target()) {
        release();
        return mining_result::Failed;
    }
    const auto side = Syntropy_path::mining_face(region, p->getEyePos(), target, 4.25f);
    if (!side) {
        release();
        return mining_result::Failed;
    }
    face = *side;
    hand_status = hand.poll();
    if (hand_status != inventory_util::hand_state::ready) {
        release();
        if (hand_status == inventory_util::hand_state::changed) return mining_result::ToolChanged;
        if (hand_status == inventory_util::hand_state::failed) {
            failed = true;
            return mining_result::Failed;
        }
        return mining_result::Waiting;
    }
    refresh();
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
        best_progress = 0.f;
    }
    ++age;
    const float raw = p->gameMode->destroyProgress;
    progress = std::isfinite(raw) ? std::clamp(raw, 0.f, 1.f) : 0.f;
    // a reset from the server isnt more progress on this face
    if (progress > best_progress+.00001f) {
        made_progress = true;
        quiet = 0;
        best_progress = progress;
    } else ++quiet;
    const float rate = p->gameMode->getDestroyRate(region->getBlock(target));
    expected_ticks = std::isfinite(rate) && rate > 0.f
        ? int(std::min(12000.f, std::ceil(1.f / rate))) : 200;

    // destroy rate is an estimate, only retry after progress goes quiet or takes too long
    const bool frozen = quiet >= quiet_progress_limit;
    const bool overdue = age > std::max(80, expected_ticks * 4 + 40);
    if (frozen || overdue) {
        release();
        // drop ownership before our own stop call reaches the hook
        active.store(nullptr, std::memory_order_release);
        p->gameMode->stopDestroyBlock(target);
        active.store(this, std::memory_order_release);
        cooldown = 2;
        age = quiet = 0;
        ++retries;
        // no progress gets one clean restart, repeating the same cut cant prove the route works
        if (retries > (made_progress ? mining_retry_limit : 1)) stalled = true;
    }
    return stalled ? mining_result::Stalled : mining_result::Mining;
}
std::string Syntropy_miner::diagnostic() const {
    return "native="+std::to_string(int(progress*100))+"% held="+(holding ? "yes" : "no")+
        " hand="+(hand_status == inventory_util::hand_state::ready ? "ready" : "waiting")+
        " cooldown="+std::to_string(cooldown)+" restart="+std::to_string(retries);
}
bool Syntropy_miner::owns(GameMode* mode) {
    auto* m = current();
    return m && m->valid() && m->player->gameMode == mode;
}
bool Syntropy_miner::hook_target(GameMode* mode, BlockPos& pos, uint8_t& out_face) {
    auto* m = current();
    if (!m || !owns(mode)) return true;
    if (!m->holding || !m->hand.current() || m->hand_status != inventory_util::hand_state::ready || Syntropy_path::is_air_like(m->region->getBlock(m->target)) ||
       !m->safe_target()) return false;
    pos = m->target;
    out_face = m->face;
    return true;
}
void Syntropy_miner::apply_final_aim(Packet* packet) {
    auto* m = current();
    if (!m || !m->hand.current() || !packet || packet->getId() != PacketID::PlayerAuthInput) return;
    auto* auth = static_cast<PlayerAuthInputPacket*>(packet);
    std::lock_guard lock(m->aim_mutex);
    auth->rotation = m->rotation;
    auth->headYaw = m->rotation.y;
}
