#pragma once

#include <optional>
#include <unordered_map>
#include <vector>

#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/world/LevelTickEvent.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorUniqueID.h"

class Minecart;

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
    bool processRouteStop(Minecart& cart);

private:
    struct CartRouteState {
        int                 remainingStopTicks = 0;
        int                 activePointIndex   = -1;
        std::vector<bool>   insideLastTick;
        Vec3                resumeDirection{0.0f, 0.0f, 0.0f};
        bool                hasResumeDirection = false;
    };

    MinecartController() = default;

    bool                                  mEnabled = false;
    int                                   mTickCounter{};
    ll::event::ListenerPtr                mLevelTickListener;
    std::unordered_map<ActorUniqueID, Vec3> mLastDirections;
    std::unordered_map<ActorUniqueID, CartRouteState> mRouteStates;
};

} // namespace my_mod
