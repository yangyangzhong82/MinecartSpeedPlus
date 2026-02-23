#pragma once

#include "ll/api/io/LogLevel.h"
#include <string>
#include <vector>

namespace my_mod {} // namespace my_mod

struct MinecartStopPoint {
    bool  enabled        = true;
    int   dimensionId    = 0;    // 主世界=0, 下界=1, 末地=2
    float x              = 0.0f;
    float y              = 0.0f;
    float z              = 0.0f;
    float radius         = 1.5f;
    int   stopTicks      = 60;   // 60 tick = 3 秒
    bool  horizontalOnly = true; // 仅按 XZ 判断距离
};

struct MinecartRouteLine {
    bool                           enabled = true;
    std::string                    routeId = "default";
    std::vector<MinecartStopPoint> points;
};

struct Config {
    int              version  = 1;
    ll::io::LogLevel logLevel = ll::io::LogLevel::Info;
    std::string      language = "zh_CN";

    bool  minecartAutoPilotEnabled      = true;
    bool  minecartRequireNoPassenger    = true;
    bool  minecartStopWhenPlayerNearby  = true;
    bool  minecartIgnoreSimulatedPlayer = true;
    float minecartPlayerDetectRadius    = 24.0f;
    float minecartAutoDriveSpeed        = 0.18f;
    float minecartRailSpeedNormal       = 0.0f;
    float minecartRailSpeedPowered      = 0.0f;
    float minecartRailSpeedDetector     = 0.0f;
    float minecartRailSpeedActivator    = 0.0f;
    float minecartCurveSpeedLimit       = 0.28f;
    float minecartTurnDetectMinSpeed    = 0.08f;
    float minecartTurnDominantAxisRatio = 1.35f;
    float minecartTurnResidualKeepRatio = 0.18f;
    float minecartRememberMinSpeed      = 0.02f;
    float minecartStartWhenSpeedBelow   = 0.005f;

    bool minecartKeepTickingWithoutPlayers = false;
    int  minecartTickingAreaRefreshTicks   = 100;

    bool  minecartRouteStopEnabled         = false;
    bool  minecartRouteSequentialEnabled   = true;
    bool  minecartRouteSingleDirection     = true;
    bool  minecartRouteClearMinecartAtEnd  = true;
    bool  minecartStationAutoDispatchEnabled = false;
    float minecartStationDetectRadius        = 6.0f;
    float minecartStationCartCheckRadius     = 6.0f;
    int   minecartStationDispatchCooldownTicks = 100;

    std::string minecartDefaultRouteId         = "default";
    std::string minecartEditingRouteId         = "default";
    bool        minecartUnboundUseDefaultRoute = true;

    // 多线路配置：每条线路都有独立 routeId 和站点序列
    std::vector<MinecartRouteLine> minecartRoutes;
};
