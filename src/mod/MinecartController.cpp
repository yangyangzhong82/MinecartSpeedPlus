#include "mod/MinecartController.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string_view>

#include "Config/ConfigManager.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/world/LevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/deps/ecs/gamerefs_entity/EntityContext.h"
#include "mc/deps/vanilla_components/StateVectorComponent.h"
#include "mc/entity/utilities/RailMovementUtility.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorCategory.h"
#include "mc/world/actor/ActorType.h"
#include "mc/world/actor/item/Minecart.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/RailDirection.h"
#include "mc/world/level/ticking/TickingAreasManager.h"
#include "mc/world/phys/AABB.h"
#include "mod/Gloabl.h"

namespace my_mod {

namespace {

float normalizePositive(float value, float fallback) { return value > 0.0f ? value : fallback; }

int normalizePositive(int value, int fallback) { return value > 0 ? value : fallback; }

Vec3 flattenHorizontal(Vec3 const& value) { return {value.x, 0.0f, value.z}; }

enum class RailType {
    Normal,
    Powered,
    Detector,
    Activator,
};

RailType classifyRailType(std::string_view blockTypeName, bool powerTrackHint = false) {
    if (
        blockTypeName == "minecraft:golden_rail" || blockTypeName == "golden_rail"
        || blockTypeName == "minecraft:powered_rail" || blockTypeName == "powered_rail"
    ) {
        return RailType::Powered;
    }
    if (blockTypeName == "minecraft:detector_rail" || blockTypeName == "detector_rail") {
        return RailType::Detector;
    }
    if (blockTypeName == "minecraft:activator_rail" || blockTypeName == "activator_rail") {
        return RailType::Activator;
    }
    if (powerTrackHint) {
        return RailType::Powered;
    }
    return RailType::Normal;
}

float getRailOverrideSpeed(Config const& cfg, RailType railType) {
    switch (railType) {
    case RailType::Powered:
        return cfg.minecartRailSpeedPowered;
    case RailType::Detector:
        return cfg.minecartRailSpeedDetector;
    case RailType::Activator:
        return cfg.minecartRailSpeedActivator;
    case RailType::Normal:
    default:
        return cfg.minecartRailSpeedNormal;
    }
}

float resolveDriveSpeed(Config const& cfg, RailType railType) {
    float overrideSpeed = getRailOverrideSpeed(cfg, railType);
    if (overrideSpeed > 0.0f) {
        return overrideSpeed;
    }
    return normalizePositive(cfg.minecartAutoDriveSpeed, 0.18f);
}

RailType getRailTypeAtCart(Minecart& cart) {
    auto&    region = cart.getDimensionBlockSource();
    BlockPos pos{cart.getPosition()};

    Block const& current = region.getBlock(pos);
    if (current.getBlockType().isRailBlock()) {
        return classifyRailType(current.getTypeName());
    }

    BlockPos     belowPos{pos.x, pos.y - 1, pos.z};
    Block const& below = region.getBlock(belowPos);
    if (below.getBlockType().isRailBlock()) {
        return classifyRailType(below.getTypeName());
    }

    return RailType::Normal;
}

bool isCurveRailDirection(int railDirection) {
    switch (static_cast<RailDirection>(railDirection)) {
    case RailDirection::SouthEast:
    case RailDirection::SouthWest:
    case RailDirection::NorthWest:
    case RailDirection::NorthEast:
        return true;
    default:
        return false;
    }
}

bool isDominantX(float absX, float absZ, float minSpeed, float dominantAxisRatio) {
    return absX >= minSpeed && absX >= absZ * dominantAxisRatio;
}

bool isDominantZ(float absX, float absZ, float minSpeed, float dominantAxisRatio) {
    return absZ >= minSpeed && absZ >= absX * dominantAxisRatio;
}

bool didTurnByAxisSpike(Vec3 const& before, Vec3 const& after, float minSpeed, float dominantAxisRatio) {
    float beforeAbsX = std::abs(before.x);
    float beforeAbsZ = std::abs(before.z);
    float afterAbsX  = std::abs(after.x);
    float afterAbsZ  = std::abs(after.z);

    bool beforeX = isDominantX(beforeAbsX, beforeAbsZ, minSpeed, dominantAxisRatio);
    bool beforeZ = isDominantZ(beforeAbsX, beforeAbsZ, minSpeed, dominantAxisRatio);
    bool afterX  = isDominantX(afterAbsX, afterAbsZ, minSpeed, dominantAxisRatio);
    bool afterZ  = isDominantZ(afterAbsX, afterAbsZ, minSpeed, dominantAxisRatio);
    return (beforeX && afterZ) || (beforeZ && afterX);
}

void dampResidualAxisSpeed(Vec3& delta, float residualKeepRatio) {
    float absX = std::abs(delta.x);
    float absZ = std::abs(delta.z);
    if (absX > absZ) {
        delta.z *= residualKeepRatio;
    } else if (absZ > absX) {
        delta.x *= residualKeepRatio;
    }
}

bool isInsideStopPoint(Vec3 const& pos, int dimensionId, MinecartStopPoint const& point) {
    if (!point.enabled || point.dimensionId != dimensionId) {
        return false;
    }

    float radius = normalizePositive(point.radius, 1.5f);
    Vec3  delta{pos.x - point.x, pos.y - point.y, pos.z - point.z};
    if (point.horizontalOnly) {
        delta.y = 0.0f;
    }
    return delta.lengthSquared() <= radius * radius;
}

bool hasNearbyPlayer(Minecart& cart) {
    auto const& cfg = ConfigManager::getInstance().get();

    float radius = normalizePositive(cfg.minecartPlayerDetectRadius, 24.0f);
    Vec3  range{radius, radius, radius};
    AABB  box{cart.getPosition() - range, cart.getPosition() + range};

    auto players = cart.getDimensionBlockSource().getEntities(box, 0.0f, ActorType::Player, false);
    for (Actor* actor : players) {
        if (!actor || !actor->isPlayer()) {
            continue;
        }
        if (!actor->isAlive() || actor->isSpectator()) {
            continue;
        }

        if (cfg.minecartIgnoreSimulatedPlayer) {
            auto* player = static_cast<Player*>(actor);
            if (player->isSimulated()) {
                continue;
            }
        }
        return true;
    }
    return false;
}

void setMinecartDelta(Minecart& cart, Vec3 const& delta) {
    if (auto state = cart.getEntityContext().tryGetComponent<StateVectorComponent>(); state) {
        state->mPosDelta = delta;
        return;
    }
    cart.lerpMotion(delta);
}

void updateRememberedDirection(Minecart& cart) {
    auto const& cfg = ConfigManager::getInstance().get();

    float rememberMinSpeed = normalizePositive(cfg.minecartRememberMinSpeed, 0.02f);
    Vec3  horizontal       = flattenHorizontal(cart.getPosDelta());
    if (horizontal.lengthSquared() < rememberMinSpeed * rememberMinSpeed) {
        return;
    }

    MinecartController::getInstance().rememberDirection(cart.getOrCreateUniqueID(), horizontal.normalized());
}

std::optional<Vec3> getBestMoveDirection(Minecart& cart) {
    auto const& cfg = ConfigManager::getInstance().get();

    float rememberMinSpeed = normalizePositive(cfg.minecartRememberMinSpeed, 0.02f);
    Vec3  horizontal       = flattenHorizontal(cart.getPosDelta());
    if (horizontal.lengthSquared() >= rememberMinSpeed * rememberMinSpeed) {
        return horizontal.normalized();
    }

    return MinecartController::getInstance().tryGetRememberedDirection(cart.getOrCreateUniqueID());
}

} // namespace

LL_TYPE_INSTANCE_HOOK(
    MinecartApplyNaturalSlowdownHook,
    ll::memory::HookPriority::Normal,
    Minecart,
    &Minecart::$applyNaturalSlowdown,
    void,
    BlockSource& region
) {
    updateRememberedDirection(*this);
    origin(region);

    auto const& cfg = ConfigManager::getInstance().get();
    if (!cfg.minecartAutoPilotEnabled) {
        return;
    }

    if (MinecartController::getInstance().processRouteStop(*this)) {
        return;
    }

    if (cfg.minecartRequireNoPassenger && this->getFirstPassenger() != nullptr) {
        return;
    }

    bool nearby = hasNearbyPlayer(*this);
    if (nearby && cfg.minecartStopWhenPlayerNearby) {
        setMinecartDelta(*this, Vec3::ZERO());
        return;
    }

    updateRememberedDirection(*this);

    auto direction = getBestMoveDirection(*this);
    if (!direction) {
        return;
    }

    Vec3 current = this->getPosDelta();
    float driveSpeed = resolveDriveSpeed(cfg, getRailTypeAtCart(*this));
    Vec3  targetDelta = *direction * driveSpeed;
    targetDelta.y = current.y;
    setMinecartDelta(*this, targetDelta);

    MinecartController::getInstance().rememberDirection(this->getOrCreateUniqueID(), *direction);
}

LL_TYPE_STATIC_HOOK(
    RailMovementUtilityCalculateMoveVelocityHook,
    ll::memory::HookPriority::Normal,
    RailMovementUtility,
    &RailMovementUtility::calculateMoveVelocity,
    Vec3,
    Block const&                   block,
    int                            railDirection,
    float                          maxSpeed,
    bool                           hasPassenger,
    Vec3&                          posDelta,
    bool&                          haltTrack,
    bool&                          powerTrack,
    std::function<bool(Vec3&)> const& calculateAllPassengersInputFunc
) {
    auto const& cfg = ConfigManager::getInstance().get();
    float       appliedMaxSpeed = maxSpeed;
    if (!(cfg.minecartAutoPilotEnabled && !(cfg.minecartRequireNoPassenger && hasPassenger))) {
        return origin(
            block,
            railDirection,
            appliedMaxSpeed,
            hasPassenger,
            posDelta,
            haltTrack,
            powerTrack,
            calculateAllPassengersInputFunc
        );
    }

    RailType railType = classifyRailType(block.getTypeName(), powerTrack);
    float    driveSpeed = resolveDriveSpeed(cfg, railType);
    appliedMaxSpeed = std::max(appliedMaxSpeed, driveSpeed);
    if (isCurveRailDirection(railDirection)) {
        float curveLimit = cfg.minecartCurveSpeedLimit;
        if (curveLimit > 0.0f) {
            appliedMaxSpeed = std::min(appliedMaxSpeed, curveLimit);
        }
    }

    Vec3 beforeDelta = posDelta;
    Vec3 result      = origin(
        block,
        railDirection,
        appliedMaxSpeed,
        hasPassenger,
        posDelta,
        haltTrack,
        powerTrack,
        calculateAllPassengersInputFunc
    );

    float turnDetectMinSpeed = normalizePositive(cfg.minecartTurnDetectMinSpeed, 0.08f);
    float turnDominantAxisRatio = cfg.minecartTurnDominantAxisRatio > 1.0f ? cfg.minecartTurnDominantAxisRatio : 1.35f;
    float turnResidualKeepRatio = std::clamp(cfg.minecartTurnResidualKeepRatio, 0.0f, 1.0f);

    if (didTurnByAxisSpike(beforeDelta, result, turnDetectMinSpeed, turnDominantAxisRatio)) {
        dampResidualAxisSpeed(result, turnResidualKeepRatio);
        posDelta = result;
    }
    return result;
}

MinecartController& MinecartController::getInstance() {
    static MinecartController instance;
    return instance;
}

bool MinecartController::enable() {
    if (mEnabled) {
        return true;
    }

    if (MinecartApplyNaturalSlowdownHook::hook() != 0) {
        logger.error("Failed to hook Minecart::applyNaturalSlowdown");
        return false;
    }
    if (RailMovementUtilityCalculateMoveVelocityHook::hook() != 0) {
        logger.error("Failed to hook RailMovementUtility::calculateMoveVelocity");
        MinecartApplyNaturalSlowdownHook::unhook();
        return false;
    }

    mTickCounter = 0;
    mLevelTickListener =
        ll::event::EventBus::getInstance().emplaceListener<ll::event::world::LevelTickEvent>(
            [this](ll::event::world::LevelTickEvent& event) { onLevelTick(event); }
        );
    mEnabled = true;
    logger.info("Minecart auto pilot enabled");
    return true;
}

bool MinecartController::disable() {
    if (!mEnabled) {
        return true;
    }

    auto& bus = ll::event::EventBus::getInstance();
    if (mLevelTickListener) {
        bus.removeListener<ll::event::world::LevelTickEvent>(mLevelTickListener);
        mLevelTickListener.reset();
    }

    if (!MinecartApplyNaturalSlowdownHook::unhook()) {
        logger.warn("Failed to unhook Minecart::applyNaturalSlowdown cleanly");
    }
    if (!RailMovementUtilityCalculateMoveVelocityHook::unhook()) {
        logger.warn("Failed to unhook RailMovementUtility::calculateMoveVelocity cleanly");
    }

    mLastDirections.clear();
    mRouteStates.clear();
    mEnabled = false;
    logger.info("Minecart auto pilot disabled");
    return true;
}

void MinecartController::resetRouteRuntimeState() { mRouteStates.clear(); }

bool MinecartController::processRouteStop(Minecart& cart) {
    auto const& cfg = ConfigManager::getInstance().get();
    auto const  id  = cart.getOrCreateUniqueID();

    if (!cfg.minecartRouteStopEnabled || cfg.minecartStopPoints.empty()) {
        mRouteStates.erase(id);
        return false;
    }

    auto& state = mRouteStates[id];
    if (state.insideLastTick.size() != cfg.minecartStopPoints.size()) {
        state.insideLastTick.assign(cfg.minecartStopPoints.size(), false);
        state.remainingStopTicks = 0;
        state.activePointIndex   = -1;
        state.hasResumeDirection = false;
    }

    if (state.remainingStopTicks > 0) {
        --state.remainingStopTicks;
        setMinecartDelta(cart, Vec3::ZERO());

        if (state.remainingStopTicks == 0 && state.hasResumeDirection) {
            float speed = resolveDriveSpeed(cfg, getRailTypeAtCart(cart));
            Vec3  targetDelta = state.resumeDirection * speed;
            targetDelta.y = cart.getPosDelta().y;
            setMinecartDelta(cart, targetDelta);
            state.activePointIndex   = -1;
            state.hasResumeDirection = false;
        }
        return true;
    }

    Vec3 pos = cart.getPosition();
    int  dim = static_cast<int>(cart.getDimensionId());

    for (size_t i = 0; i < cfg.minecartStopPoints.size(); ++i) {
        auto const& point = cfg.minecartStopPoints[i];
        bool inside = isInsideStopPoint(pos, dim, point);
        bool enter  = inside && !state.insideLastTick[i];
        state.insideLastTick[i] = inside;

        if (!enter) {
            continue;
        }

        state.remainingStopTicks = normalizePositive(point.stopTicks, 60);
        state.activePointIndex   = static_cast<int>(i);
        state.hasResumeDirection = false;

        if (auto dir = getBestMoveDirection(cart); dir) {
            state.resumeDirection    = *dir;
            state.hasResumeDirection = true;
        }

        setMinecartDelta(cart, Vec3::ZERO());
        return true;
    }

    state.activePointIndex = -1;
    return false;
}

void MinecartController::onLevelTick(ll::event::world::LevelTickEvent& event) {
    auto const& cfg = ConfigManager::getInstance().get();
    if (!cfg.minecartAutoPilotEnabled || !cfg.minecartKeepTickingWithoutPlayers) {
        return;
    }

    int refreshTicks = normalizePositive(cfg.minecartTickingAreaRefreshTicks, 100);
    if (++mTickCounter < refreshTicks) {
        return;
    }
    mTickCounter = 0;

    Level& level = event.level();
    if (!level.hasLevelStorage()) {
        return;
    }

    bool hasRealPlayers = false;
    level.forEachPlayer([&](Player& player) {
        if (player.isSpectator()) {
            return true;
        }
        if (cfg.minecartIgnoreSimulatedPlayer && player.isSimulated()) {
            return true;
        }
        hasRealPlayers = true;
        return false;
    });
    if (hasRealPlayers) {
        return;
    }

    level.forEachUser([&](EntityContext& entity) {
        Actor* actor = Actor::tryGetFromEntity(entity, false);
        if (!actor || !actor->hasCategory(ActorCategory::Minecart)) {
            return true;
        }
        level.getTickingAreasMgr().addEntityArea(actor->getDimensionId(), *actor, level.getLevelStorage());
        return true;
    });
}

void MinecartController::rememberDirection(ActorUniqueID const& id, Vec3 const& direction) { mLastDirections[id] = direction; }

std::optional<Vec3> MinecartController::tryGetRememberedDirection(ActorUniqueID const& id) const {
    if (auto it = mLastDirections.find(id); it != mLastDirections.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace my_mod
