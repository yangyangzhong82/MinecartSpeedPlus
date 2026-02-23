#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/world/LevelTickEvent.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorUniqueID.h"

class Actor;
class Minecart;
class Level;

namespace my_mod {

class MinecartController {
public:
    static MinecartController& getInstance();

    bool enable();
    bool disable();
    void resetRouteRuntimeState();

    void onLevelTick(ll::event::world::LevelTickEvent& event);

    void rememberDirection(ActorUniqueID const& id, Vec3 const& direction);
    std::optional<Vec3> tryGetRememberedDirection(ActorUniqueID const& id) const;
    void bindCartToRoute(ActorUniqueID const& id, std::string const& routeId);
    void unbindCartRoute(ActorUniqueID const& id);
    std::optional<std::string> tryGetBoundRouteId(ActorUniqueID const& id) const;
    void clearRouteBindingsByRouteId(std::string const& routeId);
    bool bindNearestMinecartToRoute(Actor& actor, std::string const& routeId, float radius, ActorUniqueID* outId = nullptr);
    bool unbindNearestMinecartRoute(Actor& actor, float radius, ActorUniqueID* outId = nullptr);
    bool getNearestMinecartRoute(
        Actor&                 actor,
        float                  radius,
        std::optional<std::string>& outRouteId,
        ActorUniqueID*         outId = nullptr
    ) const;
    bool processRouteStop(Minecart& cart);

private:
    struct CartRouteState {
        int                 remainingStopTicks = 0;
        int                 activePointIndex   = -1;
        std::vector<bool>   insideLastTick;
        Vec3                resumeDirection{0.0f, 0.0f, 0.0f};
        bool                hasResumeDirection = false;
        bool                routeInitialized   = false;
        int                 lastRoutePos       = -1;
        int                 routeDirection     = 1;
        std::string         routeId;
    };

    MinecartController() = default;
    void onStationDispatchTick(Level& level);

    bool                                      mEnabled = false;
    int                                       mTickCounter{};
    ll::event::ListenerPtr                    mLevelTickListener;
    std::unordered_map<ActorUniqueID, Vec3>   mLastDirections;
    std::unordered_map<ActorUniqueID, CartRouteState> mRouteStates;
    std::unordered_map<ActorUniqueID, std::string>    mCartRouteBindings;
    std::unordered_map<std::string, int>              mStationDispatchCooldowns;
};

} // namespace my_mod
