#include "mod/MinecartController.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <sstream>
#include <string_view>

#include "Config/ConfigManager.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/world/LevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/deps/ecs/gamerefs_entity/EntityContext.h"
#include "mc/deps/vanilla_components/StateVectorComponent.h"
#include "mc/entity/utilities/RailMovementUtility.h"
#include "mc/nbt/CompoundTag.h"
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

constexpr std::string_view kDefaultRouteId = "default";

struct RouteView {
    std::string_view                    routeId;
    bool                                enabled;
    std::vector<MinecartStopPoint> const* points;
};

std::string_view routeIdOrDefault(std::string const& routeId) {
    return routeId.empty() ? kDefaultRouteId : std::string_view(routeId);
}

std::string resolveDefaultRouteId(Config const& cfg) {
    if (!cfg.minecartDefaultRouteId.empty()) {
        return cfg.minecartDefaultRouteId;
    }
    if (!cfg.minecartRoutes.empty()) {
        return std::string(routeIdOrDefault(cfg.minecartRoutes.front().routeId));
    }
    return std::string(kDefaultRouteId);
}

std::optional<RouteView> findRouteById(Config const& cfg, std::string_view routeId) {
    for (auto const& route : cfg.minecartRoutes) {
        std::string_view currentId = routeIdOrDefault(route.routeId);
        if (currentId == routeId) {
            return RouteView{currentId, route.enabled, &route.points};
        }
    }
    return std::nullopt;
}

std::vector<RouteView> collectAllRoutes(Config const& cfg) {
    std::vector<RouteView> routes;
    routes.reserve(cfg.minecartRoutes.size());
    for (auto const& route : cfg.minecartRoutes) {
        routes.push_back(RouteView{routeIdOrDefault(route.routeId), route.enabled, &route.points});
    }
    return routes;
}

std::vector<int> collectActiveRoutePointIndices(std::vector<MinecartStopPoint> const& points) {
    std::vector<int> route;
    route.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        if (points[i].enabled) {
            route.emplace_back(static_cast<int>(i));
        }
    }
    return route;
}

int findRoutePosition(std::vector<int> const& route, int pointIndex) {
    auto it = std::find(route.begin(), route.end(), pointIndex);
    if (it == route.end()) {
        return -1;
    }
    return static_cast<int>(std::distance(route.begin(), it));
}

std::string makeStationKey(std::string_view routeId, int dimensionId, int routePos) {
    return std::string(routeId) + "|" + std::to_string(dimensionId) + "|" + std::to_string(routePos);
}

std::optional<Minecart*> findNearestMinecart(Actor& actor, float radius) {
    float safeRadius = normalizePositive(radius, 4.0f);
    Vec3  range{safeRadius, safeRadius, safeRadius};
    AABB  box{actor.getPosition() - range, actor.getPosition() + range};

    auto carts = actor.getDimensionBlockSource().getEntities(box, 0.0f, ActorType::Minecart, false);

    Minecart* nearest       = nullptr;
    float     nearestDistSq = std::numeric_limits<float>::max();
    for (Actor* candidate : carts) {
        if (!candidate || !candidate->hasCategory(ActorCategory::Minecart)) {
            continue;
        }
        float distSq = (candidate->getPosition() - actor.getPosition()).lengthSquared();
        if (distSq <= safeRadius * safeRadius && distSq < nearestDistSq) {
            nearest       = static_cast<Minecart*>(candidate);
            nearestDistSq = distSq;
        }
    }
    if (!nearest) {
        return std::nullopt;
    }
    return nearest;
}

bool isPointWithinRadius(Vec3 const& pos, MinecartStopPoint const& point, float radius) {
    Vec3 delta{pos.x - point.x, pos.y - point.y, pos.z - point.z};
    delta.y = 0.0f;
    return delta.lengthSquared() <= radius * radius;
}

bool hasNearbyMinecartAtPoint(BlockSource& region, MinecartStopPoint const& point, float radius) {
    Vec3 range{radius, radius, radius};
    Vec3 center{point.x, point.y, point.z};
    AABB box{center - range, center + range};
    auto carts = region.getEntities(box, 0.0f, ActorType::Minecart, false);
    for (Actor* actor : carts) {
        if (!actor || !actor->hasCategory(ActorCategory::Minecart)) {
            continue;
        }
        return true;
    }
    return false;
}

std::optional<Minecart*> spawnEmptyMinecart(BlockSource& region, Vec3 const& spawnPos, Vec3 const& initialDelta) {
    std::ostringstream snbt;
    snbt << "{identifier:\"minecraft:minecart\",Pos:[" << spawnPos.x << "," << spawnPos.y << "," << spawnPos.z
         << "],Motion:[" << initialDelta.x << "," << initialDelta.y << "," << initialDelta.z
         << "],Rotation:[0.0f,0.0f]}";

    auto nbt = CompoundTag::fromSnbt(snbt.str());
    if (!nbt) {
        return std::nullopt;
    }

    auto actorRef = region.spawnActor(nbt.value());
    if (!actorRef) {
        return std::nullopt;
    }

    Actor& actor = actorRef.value();
    if (!actor.hasCategory(ActorCategory::Minecart)) {
        actor.remove();
        return std::nullopt;
    }

    return static_cast<Minecart*>(&actor);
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
    mCartRouteBindings.clear();
    mStationDispatchCooldowns.clear();
    mEnabled = false;
    logger.info("Minecart auto pilot disabled");
    return true;
}

void MinecartController::resetRouteRuntimeState() {
    mRouteStates.clear();
    mStationDispatchCooldowns.clear();
}

bool MinecartController::processRouteStop(Minecart& cart) {
    auto const& cfg = ConfigManager::getInstance().get();
    auto const  id  = cart.getOrCreateUniqueID();

    if (!cfg.minecartRouteStopEnabled || cfg.minecartRoutes.empty()) {
        mRouteStates.erase(id);
        return false;
    }

    std::optional<std::string> boundRouteId = tryGetBoundRouteId(id);
    std::optional<RouteView>   routeView;

    if (boundRouteId) {
        routeView = findRouteById(cfg, *boundRouteId);
    }

    if (!routeView) {
        if (boundRouteId) {
            mCartRouteBindings.erase(id);
        }
        if (!cfg.minecartUnboundUseDefaultRoute) {
            mRouteStates.erase(id);
            return false;
        }

        std::string defaultRouteId = resolveDefaultRouteId(cfg);
        routeView = findRouteById(cfg, defaultRouteId);
    }

    if (!routeView || !routeView->enabled || routeView->points->empty()) {
        mRouteStates.erase(id);
        return false;
    }

    auto const& points = *routeView->points;
    auto        route  = collectActiveRoutePointIndices(points);
    if (route.empty()) {
        mRouteStates.erase(id);
        return false;
    }

    auto& state = mRouteStates[id];
    if (state.routeId != routeView->routeId || state.insideLastTick.size() != points.size()) {
        state.routeId           = std::string(routeView->routeId);
        state.insideLastTick.assign(points.size(), false);
        state.remainingStopTicks = 0;
        state.activePointIndex   = -1;
        state.hasResumeDirection = false;
        state.routeInitialized   = false;
        state.lastRoutePos       = -1;
        state.routeDirection     = 1;
    }
    if (state.lastRoutePos < 0 || state.lastRoutePos >= static_cast<int>(route.size())) {
        state.routeInitialized = false;
        state.lastRoutePos     = -1;
        state.routeDirection   = 1;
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

    for (size_t i = 0; i < points.size(); ++i) {
        auto const& point = points[i];
        bool inside = isInsideStopPoint(pos, dim, point);
        bool enter  = inside && !state.insideLastTick[i];
        state.insideLastTick[i] = inside;

        if (!enter) {
            continue;
        }

        if (cfg.minecartRouteSequentialEnabled) {
            int routePos = findRoutePosition(route, static_cast<int>(i));
            if (routePos >= 0) {
                if (!state.routeInitialized) {
                    state.routeInitialized = true;
                    state.lastRoutePos     = routePos;
                    state.routeDirection   = 1;
                } else {
                    int  nextForwardPos = state.lastRoutePos + 1;
                    int  nextBackwardPos = state.lastRoutePos - 1;
                    bool validHop       = false;

                    if (cfg.minecartRouteSingleDirection) {
                        if (routePos == nextForwardPos) {
                            validHop = true;
                            state.routeDirection = 1;
                        }
                    } else {
                        if (routePos == nextForwardPos) {
                            validHop = true;
                            state.routeDirection = 1;
                        } else if (routePos == nextBackwardPos) {
                            validHop = true;
                            state.routeDirection = -1;
                        }
                    }

                    if (!validHop) {
                        setMinecartDelta(cart, Vec3::ZERO());
                        return true;
                    }

                    state.lastRoutePos = routePos;

                    bool atTerminal = state.routeDirection >= 0
                                    ? routePos == static_cast<int>(route.size()) - 1
                                    : routePos == 0;
                    if (atTerminal && cfg.minecartRouteClearMinecartAtEnd) {
                        cart.remove();
                        mRouteStates.erase(id);
                        mLastDirections.erase(id);
                        mCartRouteBindings.erase(id);
                        return true;
                    }
                    if (atTerminal) {
                        state.routeInitialized = false;
                        state.lastRoutePos     = -1;
                        state.routeDirection   = 1;
                    }
                }
            }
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

void MinecartController::onStationDispatchTick(Level& level) {
    auto const& cfg = ConfigManager::getInstance().get();

    for (auto it = mStationDispatchCooldowns.begin(); it != mStationDispatchCooldowns.end();) {
        if (--it->second <= 0) {
            it = mStationDispatchCooldowns.erase(it);
        } else {
            ++it;
        }
    }

    if (!cfg.minecartAutoPilotEnabled || !cfg.minecartRouteStopEnabled || !cfg.minecartStationAutoDispatchEnabled) {
        return;
    }

    auto routes = collectAllRoutes(cfg);
    if (routes.empty()) {
        return;
    }

    float detectRadius    = normalizePositive(cfg.minecartStationDetectRadius, 6.0f);
    float cartCheckRadius = normalizePositive(cfg.minecartStationCartCheckRadius, 6.0f);
    int   cooldownTicks   = normalizePositive(cfg.minecartStationDispatchCooldownTicks, 100);

    level.forEachPlayer([&](Player& player) {
        if (player.isSpectator()) {
            return true;
        }
        if (cfg.minecartIgnoreSimulatedPlayer && player.isSimulated()) {
            return true;
        }

        int   dim       = static_cast<int>(player.getDimensionId());
        Vec3  playerPos = player.getPosition();
        auto& region    = player.getDimensionBlockSource();

        bool dispatched = false;
        for (auto const& routeView : routes) {
            if (dispatched) {
                break;
            }
            if (!routeView.enabled || !routeView.points || routeView.points->empty()) {
                continue;
            }

            auto const& points = *routeView.points;
            auto        route  = collectActiveRoutePointIndices(points);
            if (route.size() < 2) {
                continue;
            }

            for (size_t routePos = 0; routePos < route.size(); ++routePos) {
                int pointIndex = route[routePos];
                auto const& station = points[static_cast<size_t>(pointIndex)];
                if (station.dimensionId != dim) {
                    continue;
                }
                if (!isPointWithinRadius(playerPos, station, detectRadius)) {
                    continue;
                }

                std::string stationKey = makeStationKey(routeView.routeId, dim, static_cast<int>(routePos));
                if (mStationDispatchCooldowns.contains(stationKey)) {
                    continue;
                }
                if (hasNearbyMinecartAtPoint(region, station, cartCheckRadius)) {
                    continue;
                }

                int prevRoutePos = static_cast<int>(routePos) - 1;
                if (prevRoutePos < 0) {
                    if (cfg.minecartRouteSingleDirection) {
                        continue;
                    }
                    prevRoutePos = static_cast<int>(routePos) + 1;
                    if (prevRoutePos >= static_cast<int>(route.size())) {
                        continue;
                    }
                }

                int prevPointIndex = route[static_cast<size_t>(prevRoutePos)];
                auto const& prevPoint = points[static_cast<size_t>(prevPointIndex)];
                if (prevPoint.dimensionId != dim) {
                    continue;
                }
                if (hasNearbyMinecartAtPoint(region, prevPoint, cartCheckRadius)) {
                    continue;
                }

                Vec3 spawnPos{prevPoint.x, prevPoint.y + 0.1f, prevPoint.z};
                Vec3 targetPos{station.x, station.y, station.z};
                Vec3 direction = flattenHorizontal(targetPos - spawnPos);
                if (direction.lengthSquared() < 1.0e-6f) {
                    continue;
                }
                direction = direction.normalized();

                float speed = normalizePositive(cfg.minecartAutoDriveSpeed, 0.18f);
                Vec3  initialDelta = direction * speed;
                initialDelta.y = 0.0f;

                auto spawned = spawnEmptyMinecart(region, spawnPos, initialDelta);
                if (!spawned) {
                    continue;
                }

                Minecart* cart = *spawned;
                auto      cartId = cart->getOrCreateUniqueID();
                setMinecartDelta(*cart, initialDelta);
                rememberDirection(cartId, direction);
                bindCartToRoute(cartId, std::string(routeView.routeId));

                auto& state = mRouteStates[cartId];
                state.remainingStopTicks = 0;
                state.activePointIndex   = -1;
                state.hasResumeDirection = false;
                state.routeInitialized   = cfg.minecartRouteSequentialEnabled;
                state.lastRoutePos       = cfg.minecartRouteSequentialEnabled ? prevRoutePos : -1;
                state.routeDirection     = static_cast<int>(routePos) >= prevRoutePos ? 1 : -1;
                state.routeId            = std::string(routeView.routeId);
                state.insideLastTick.assign(points.size(), false);
                state.insideLastTick[static_cast<size_t>(prevPointIndex)] = true;

                mStationDispatchCooldowns[stationKey] = cooldownTicks;
                dispatched = true;
                break;
            }
        }
        return true;
    });
}

void MinecartController::onLevelTick(ll::event::world::LevelTickEvent& event) {
    auto const& cfg = ConfigManager::getInstance().get();
    if (cfg.minecartStationAutoDispatchEnabled) {
        onStationDispatchTick(event.level());
    }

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

void MinecartController::bindCartToRoute(ActorUniqueID const& id, std::string const& routeId) {
    if (routeId.empty()) {
        mCartRouteBindings.erase(id);
        return;
    }

    mCartRouteBindings[id] = routeId;
    if (auto it = mRouteStates.find(id); it != mRouteStates.end()) {
        it->second.routeInitialized = false;
        it->second.lastRoutePos     = -1;
        it->second.routeDirection   = 1;
        it->second.routeId          = routeId;
        it->second.insideLastTick.clear();
    }
}

void MinecartController::unbindCartRoute(ActorUniqueID const& id) {
    mCartRouteBindings.erase(id);
    if (auto it = mRouteStates.find(id); it != mRouteStates.end()) {
        it->second.routeInitialized = false;
        it->second.lastRoutePos     = -1;
        it->second.routeDirection   = 1;
        it->second.routeId.clear();
        it->second.insideLastTick.clear();
    }
}

std::optional<std::string> MinecartController::tryGetBoundRouteId(ActorUniqueID const& id) const {
    if (auto it = mCartRouteBindings.find(id); it != mCartRouteBindings.end()) {
        return it->second;
    }
    return std::nullopt;
}

void MinecartController::clearRouteBindingsByRouteId(std::string const& routeId) {
    if (routeId.empty()) {
        return;
    }

    for (auto it = mCartRouteBindings.begin(); it != mCartRouteBindings.end();) {
        if (it->second == routeId) {
            auto stateIt = mRouteStates.find(it->first);
            if (stateIt != mRouteStates.end()) {
                stateIt->second.routeInitialized = false;
                stateIt->second.lastRoutePos     = -1;
                stateIt->second.routeDirection   = 1;
                stateIt->second.routeId.clear();
                stateIt->second.insideLastTick.clear();
            }
            it = mCartRouteBindings.erase(it);
        } else {
            ++it;
        }
    }
}

bool MinecartController::bindNearestMinecartToRoute(
    Actor&          actor,
    std::string const& routeId,
    float           radius,
    ActorUniqueID*  outId
) {
    if (routeId.empty()) {
        return false;
    }

    auto nearest = findNearestMinecart(actor, radius);
    if (!nearest) {
        return false;
    }

    ActorUniqueID id = (*nearest)->getOrCreateUniqueID();
    bindCartToRoute(id, routeId);
    if (outId) {
        *outId = id;
    }
    return true;
}

bool MinecartController::unbindNearestMinecartRoute(Actor& actor, float radius, ActorUniqueID* outId) {
    auto nearest = findNearestMinecart(actor, radius);
    if (!nearest) {
        return false;
    }

    ActorUniqueID id = (*nearest)->getOrCreateUniqueID();
    unbindCartRoute(id);
    if (outId) {
        *outId = id;
    }
    return true;
}

bool MinecartController::getNearestMinecartRoute(
    Actor&                 actor,
    float                  radius,
    std::optional<std::string>& outRouteId,
    ActorUniqueID*         outId
) const {
    auto nearest = findNearestMinecart(actor, radius);
    if (!nearest) {
        return false;
    }

    ActorUniqueID id = (*nearest)->getOrCreateUniqueID();
    outRouteId       = tryGetBoundRouteId(id);
    if (outId) {
        *outId = id;
    }
    return true;
}

} // namespace my_mod
