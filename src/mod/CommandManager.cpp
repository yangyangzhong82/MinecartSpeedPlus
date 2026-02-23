#include "mod/CommandManager.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cctype>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "Config/ConfigManager.h"
#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/actor/Actor.h"
#include "mod/MinecartController.h"

namespace my_mod {

namespace {

constexpr std::string_view kDefaultRouteId    = "default";
constexpr float            kDefaultBindRadius = 4.0f;

int secondsToTicks(float seconds) {
    float safeSeconds = std::max(seconds, 0.05f);
    return std::max(1, static_cast<int>(std::lround(safeSeconds * 20.0f)));
}

float normalizeRadius(float radius) { return std::max(radius, 0.2f); }

float normalizeBindRadius(float radius) { return radius > 0.0f ? radius : kDefaultBindRadius; }

std::string normalizeRouteId(std::string_view routeId) {
    if (routeId.empty()) {
        return std::string(kDefaultRouteId);
    }
    return std::string(routeId);
}

bool isRouteIdValid(std::string_view routeId) {
    if (routeId.empty()) {
        return false;
    }
    for (char ch : routeId) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || ch == '_' || ch == '-' || ch == '.')) {
            return false;
        }
    }
    return true;
}

struct SpeedParam {
    float speed;
};

struct AddPointHereParam {
    float radius;
    float seconds;
};

struct AddPointAtParam {
    int   dimensionId;
    float x;
    float y;
    float z;
    float radius;
    float seconds;
};

struct AddPointAtExParam {
    int   dimensionId;
    float x;
    float y;
    float z;
    float radius;
    float seconds;
    int   horizontalOnly;
};

struct RemovePointParam {
    int index;
};

struct ToggleParam {
    int value;
};

struct RadiusParam {
    float radius;
};

struct CooldownParam {
    int ticks;
};

struct RouteIdParam {
    std::string routeId;
};

struct RouteIdToggleParam {
    std::string routeId;
    int         value;
};

struct CartBindParam {
    std::string routeId;
};

struct CartBindRadiusParam {
    std::string routeId;
    float       radius;
};

struct CartRadiusParam {
    float radius;
};

bool tryParseToggle(CommandOutput& output, int value, bool& outValue) {
    if (value != 0 && value != 1) {
        output.error("value 只能是 0 或 1");
        return false;
    }
    outValue = value != 0;
    return true;
}

void saveAndReport(CommandOutput& output) {
    if (ConfigManager::getInstance().save()) {
        output.success("配置已保存");
    } else {
        output.error("配置保存失败，请查看日志");
    }
}

void normalizeRouteMeta(Config& cfg) {
    if (cfg.minecartDefaultRouteId.empty()) {
        cfg.minecartDefaultRouteId = std::string(kDefaultRouteId);
    }
    if (cfg.minecartEditingRouteId.empty()) {
        cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
    }

    for (auto& route : cfg.minecartRoutes) {
        if (route.routeId.empty()) {
            route.routeId = cfg.minecartDefaultRouteId;
        }
    }

    auto hasRouteId = [&](std::string_view routeId) -> bool {
        std::string normalized = normalizeRouteId(routeId);
        for (auto const& route : cfg.minecartRoutes) {
            if (normalizeRouteId(route.routeId) == normalized) {
                return true;
            }
        }
        return false;
    };

    if (!cfg.minecartRoutes.empty()) {
        if (!hasRouteId(cfg.minecartDefaultRouteId)) {
            cfg.minecartDefaultRouteId = normalizeRouteId(cfg.minecartRoutes.front().routeId);
        }
        if (!hasRouteId(cfg.minecartEditingRouteId)) {
            cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
        }
    } else {
        cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
    }
}

MinecartRouteLine* findRouteById(Config& cfg, std::string_view routeId) {
    std::string target = normalizeRouteId(routeId);
    for (auto& route : cfg.minecartRoutes) {
        if (normalizeRouteId(route.routeId) == target) {
            return &route;
        }
    }
    return nullptr;
}

MinecartRouteLine const* findRouteById(Config const& cfg, std::string_view routeId) {
    std::string target = normalizeRouteId(routeId);
    for (auto const& route : cfg.minecartRoutes) {
        if (normalizeRouteId(route.routeId) == target) {
            return &route;
        }
    }
    return nullptr;
}

size_t countActivePoints(MinecartRouteLine const& route) {
    return static_cast<size_t>(std::count_if(route.points.begin(), route.points.end(), [](MinecartStopPoint const& p) {
        return p.enabled;
    }));
}

MinecartRouteLine& getOrCreateEditingRoute(Config& cfg) {
    normalizeRouteMeta(cfg);
    cfg.minecartEditingRouteId = normalizeRouteId(cfg.minecartEditingRouteId);
    if (auto* route = findRouteById(cfg, cfg.minecartEditingRouteId)) {
        return *route;
    }

    MinecartRouteLine route;
    route.routeId = cfg.minecartEditingRouteId;
    route.enabled = true;
    cfg.minecartRoutes.emplace_back(std::move(route));
    return cfg.minecartRoutes.back();
}

void printCurrentConfig(CommandOutput& output) {
    auto& cfg = ConfigManager::getInstance().get();
    normalizeRouteMeta(cfg);
    output.success(
        "自动驾驶={}, 速度={:.3f}, 路径停靠={}, 线路数={}, 当前编辑线路={}",
        cfg.minecartAutoPilotEnabled ? "开" : "关",
        cfg.minecartAutoDriveSpeed,
        cfg.minecartRouteStopEnabled ? "开" : "关",
        cfg.minecartRoutes.size(),
        cfg.minecartEditingRouteId
    );
}

void printRouteConfig(CommandOutput& output) {
    auto& cfg = ConfigManager::getInstance().get();
    normalizeRouteMeta(cfg);
    output.success(
        "路线配置: 启用={}, 顺序运行={}, 单向={}, 终点清车={}, 自动发空车={}, 玩家触发半径={:.1f}, 车辆检测半径={:.1f}, 冷却={}tick",
        cfg.minecartRouteStopEnabled ? "开" : "关",
        cfg.minecartRouteSequentialEnabled ? "开" : "关",
        cfg.minecartRouteSingleDirection ? "开" : "关",
        cfg.minecartRouteClearMinecartAtEnd ? "开" : "关",
        cfg.minecartStationAutoDispatchEnabled ? "开" : "关",
        cfg.minecartStationDetectRadius,
        cfg.minecartStationCartCheckRadius,
        cfg.minecartStationDispatchCooldownTicks
    );
    output.success(
        "默认线路={}, 当前编辑线路={}, 未绑定走默认线路={}, 线路总数={}",
        cfg.minecartDefaultRouteId,
        cfg.minecartEditingRouteId,
        cfg.minecartUnboundUseDefaultRoute ? "开" : "关",
        cfg.minecartRoutes.size()
    );
}

void listRouteLines(CommandOutput& output) {
    auto& cfg = ConfigManager::getInstance().get();
    normalizeRouteMeta(cfg);

    if (cfg.minecartRoutes.empty()) {
        output.success("当前没有线路，请使用 msp route line add <routeId> 创建");
        return;
    }

    output.success("线路列表（共 {} 条）", cfg.minecartRoutes.size());
    for (size_t i = 0; i < cfg.minecartRoutes.size(); ++i) {
        auto const& route = cfg.minecartRoutes[i];
        auto const  routeId = normalizeRouteId(route.routeId);
        output.success(
            "#{} [{}] routeId={} points={} activePoints={}{}{}",
            i + 1,
            route.enabled ? "开" : "关",
            routeId,
            route.points.size(),
            countActivePoints(route),
            routeId == cfg.minecartDefaultRouteId ? " [默认]" : "",
            routeId == cfg.minecartEditingRouteId ? " [编辑中]" : ""
        );
    }
}

void listPointsOfRoute(CommandOutput& output, MinecartRouteLine const& route) {
    auto const routeId = normalizeRouteId(route.routeId);
    if (route.points.empty()) {
        output.success("线路 [{}] 当前没有停靠点", routeId);
        return;
    }

    output.success("线路 [{}] 停靠点（共 {} 个）", routeId, route.points.size());
    for (size_t i = 0; i < route.points.size(); ++i) {
        auto const& p = route.points[i];
        output.success(
            "#{} [{}] dim={} 坐标=({:.2f}, {:.2f}, {:.2f}) 半径={:.2f} 停车={}tick({:.2f}s) 仅水平={}",
            i + 1,
            p.enabled ? "开" : "关",
            p.dimensionId,
            p.x,
            p.y,
            p.z,
            p.radius,
            p.stopTicks,
            p.stopTicks / 20.0f,
            p.horizontalOnly ? 1 : 0
        );
    }
}

void listCurrentRoutePoints(CommandOutput& output) {
    auto& cfg = ConfigManager::getInstance().get();
    normalizeRouteMeta(cfg);

    auto const routeId = normalizeRouteId(cfg.minecartEditingRouteId);
    auto const* route  = findRouteById(cfg, routeId);
    if (!route) {
        output.error("当前编辑线路 [{}] 不存在，请先创建线路", routeId);
        return;
    }

    listPointsOfRoute(output, *route);
}

MinecartStopPoint makePoint(
    int   dimensionId,
    float x,
    float y,
    float z,
    float radius,
    float seconds,
    bool  horizontalOnly
) {
    MinecartStopPoint point;
    point.enabled        = true;
    point.dimensionId    = dimensionId;
    point.x              = x;
    point.y              = y;
    point.z              = z;
    point.radius         = normalizeRadius(radius);
    point.stopTicks      = secondsToTicks(seconds);
    point.horizontalOnly = horizontalOnly;
    return point;
}

void appendPoint(CommandOutput& output, MinecartStopPoint point) {
    auto& cfg = ConfigManager::getInstance().get();
    auto& route = getOrCreateEditingRoute(cfg);

    cfg.minecartRouteStopEnabled = true;
    route.points.emplace_back(point);
    MinecartController::getInstance().resetRouteRuntimeState();

    output.success(
        "已在线路 [{}] 添加停靠点 #{}: dim={} ({:.2f}, {:.2f}, {:.2f}), 半径={:.2f}, 停车={}tick({:.2f}s), 仅水平={}",
        normalizeRouteId(route.routeId),
        route.points.size(),
        point.dimensionId,
        point.x,
        point.y,
        point.z,
        point.radius,
        point.stopTicks,
        point.stopTicks / 20.0f,
        point.horizontalOnly ? 1 : 0
    );
    saveAndReport(output);
}

Actor* requireActor(CommandOrigin const& origin, CommandOutput& output) {
    auto* actor = origin.getEntity();
    if (!actor) {
        output.error("该命令需要玩家或实体执行，控制台无法使用");
        return nullptr;
    }
    return actor;
}

bool routeExists(Config const& cfg, std::string_view routeId) { return findRouteById(cfg, routeId) != nullptr; }

} // namespace

CommandManager& CommandManager::getInstance() {
    static CommandManager instance;
    return instance;
}

bool CommandManager::registerCommands() {
    using ll::command::CommandRegistrar;

    auto& cmd = CommandRegistrar::getInstance(false).getOrCreateCommand(
        "msp",
        "MinecartSpeedPlus 命令",
        CommandPermissionLevel::GameDirectors
    );

    cmd.overload().execute([](CommandOrigin const&, CommandOutput& output) { printCurrentConfig(output); });

    cmd.overload().text("list").execute([](CommandOrigin const&, CommandOutput& output) {
        listCurrentRoutePoints(output);
    });

    cmd.overload<SpeedParam>().text("speed").required("speed").execute(
        [](CommandOrigin const&, CommandOutput& output, SpeedParam const& param) {
            if (param.speed <= 0.0f) {
                output.error("速度必须大于 0");
                return;
            }

            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartAutoDriveSpeed   = param.speed;
            cfg.minecartAutoPilotEnabled = true;
            output.success("已设置矿车巡航速度为 {:.3f}", cfg.minecartAutoDriveSpeed);
            saveAndReport(output);
        }
    );

    cmd.overload<AddPointHereParam>()
        .text("point")
        .text("add")
        .required("radius")
        .required("seconds")
        .execute([](CommandOrigin const& origin, CommandOutput& output, AddPointHereParam const& param) {
            auto* actor = requireActor(origin, output);
            if (!actor) {
                return;
            }

            Vec3 pos = actor->getPosition();
            auto point = makePoint(
                static_cast<int>(actor->getDimensionId()),
                pos.x,
                pos.y,
                pos.z,
                param.radius,
                param.seconds,
                true
            );
            appendPoint(output, point);
        });

    cmd.overload<AddPointAtParam>()
        .text("point")
        .text("addat")
        .required("dimensionId")
        .required("x")
        .required("y")
        .required("z")
        .required("radius")
        .required("seconds")
        .execute([](CommandOrigin const&, CommandOutput& output, AddPointAtParam const& param) {
            auto point = makePoint(
                param.dimensionId,
                param.x,
                param.y,
                param.z,
                param.radius,
                param.seconds,
                true
            );
            appendPoint(output, point);
        });

    cmd.overload<AddPointAtExParam>()
        .text("point")
        .text("addat")
        .required("dimensionId")
        .required("x")
        .required("y")
        .required("z")
        .required("radius")
        .required("seconds")
        .required("horizontalOnly")
        .execute([](CommandOrigin const&, CommandOutput& output, AddPointAtExParam const& param) {
            auto point = makePoint(
                param.dimensionId,
                param.x,
                param.y,
                param.z,
                param.radius,
                param.seconds,
                param.horizontalOnly != 0
            );
            appendPoint(output, point);
        });

    cmd.overload().text("point").text("list").execute(
        [](CommandOrigin const&, CommandOutput& output) { listCurrentRoutePoints(output); }
    );

    cmd.overload<RemovePointParam>().text("point").text("remove").required("index").execute(
        [](CommandOrigin const&, CommandOutput& output, RemovePointParam const& param) {
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            auto routeId = normalizeRouteId(cfg.minecartEditingRouteId);
            auto* route = findRouteById(cfg, routeId);
            if (!route) {
                output.error("当前编辑线路 [{}] 不存在", routeId);
                return;
            }

            if (param.index <= 0 || param.index > static_cast<int>(route->points.size())) {
                output.error("索引越界，当前范围: 1 ~ {}", route->points.size());
                return;
            }

            size_t idx = static_cast<size_t>(param.index - 1);
            auto   old = route->points[idx];
            route->points.erase(route->points.begin() + static_cast<std::ptrdiff_t>(idx));
            MinecartController::getInstance().resetRouteRuntimeState();

            output.success(
                "已删除线路 [{}] 停靠点 #{}: dim={} ({:.2f}, {:.2f}, {:.2f})",
                routeId,
                param.index,
                old.dimensionId,
                old.x,
                old.y,
                old.z
            );
            saveAndReport(output);
        });

    cmd.overload().text("point").text("clear").execute([](CommandOrigin const&, CommandOutput& output) {
        auto& cfg = ConfigManager::getInstance().get();
        normalizeRouteMeta(cfg);
        auto routeId = normalizeRouteId(cfg.minecartEditingRouteId);
        auto* route = findRouteById(cfg, routeId);
        if (!route) {
            output.error("当前编辑线路 [{}] 不存在", routeId);
            return;
        }

        route->points.clear();
        MinecartController::getInstance().resetRouteRuntimeState();
        output.success("已清空线路 [{}] 全部停靠点", routeId);
        saveAndReport(output);
    });

    cmd.overload().text("route").execute(
        [](CommandOrigin const&, CommandOutput& output) { printRouteConfig(output); }
    );

    cmd.overload<ToggleParam>()
        .text("route")
        .text("enabled")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartRouteStopEnabled = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置 route.enabled = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<ToggleParam>()
        .text("route")
        .text("sequential")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartRouteSequentialEnabled = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置 route.sequential = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<ToggleParam>()
        .text("route")
        .text("oneway")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartRouteSingleDirection = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置 route.oneway = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<ToggleParam>()
        .text("route")
        .text("clearend")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartRouteClearMinecartAtEnd = value;
            output.success("已设置 route.clearend = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<ToggleParam>()
        .text("route")
        .text("dispatch")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartStationAutoDispatchEnabled = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置 route.dispatch = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<RadiusParam>()
        .text("route")
        .text("detectradius")
        .required("radius")
        .execute([](CommandOrigin const&, CommandOutput& output, RadiusParam const& param) {
            if (param.radius <= 0.0f) {
                output.error("半径必须大于 0");
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartStationDetectRadius = param.radius;
            output.success("已设置 route.detectradius = {:.2f}", cfg.minecartStationDetectRadius);
            saveAndReport(output);
        });

    cmd.overload<RadiusParam>()
        .text("route")
        .text("cartcheckradius")
        .required("radius")
        .execute([](CommandOrigin const&, CommandOutput& output, RadiusParam const& param) {
            if (param.radius <= 0.0f) {
                output.error("半径必须大于 0");
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartStationCartCheckRadius = param.radius;
            output.success("已设置 route.cartcheckradius = {:.2f}", cfg.minecartStationCartCheckRadius);
            saveAndReport(output);
        });

    cmd.overload<CooldownParam>()
        .text("route")
        .text("cooldown")
        .required("ticks")
        .execute([](CommandOrigin const&, CommandOutput& output, CooldownParam const& param) {
            if (param.ticks <= 0) {
                output.error("ticks 必须大于 0");
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartStationDispatchCooldownTicks = param.ticks;
            output.success("已设置 route.cooldown = {} tick", cfg.minecartStationDispatchCooldownTicks);
            saveAndReport(output);
        });

    cmd.overload<ToggleParam>()
        .text("route")
        .text("unbounddefault")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, ToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }
            auto& cfg = ConfigManager::getInstance().get();
            cfg.minecartUnboundUseDefaultRoute = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置 route.unbounddefault = {}", value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload().text("route").text("line").text("list").execute(
        [](CommandOrigin const&, CommandOutput& output) { listRouteLines(output); }
    );

    cmd.overload<RouteIdParam>()
        .text("route")
        .text("line")
        .text("add")
        .required("routeId")
        .execute([](CommandOrigin const&, CommandOutput& output, RouteIdParam const& param) {
            std::string routeId = normalizeRouteId(param.routeId);
            if (!isRouteIdValid(routeId)) {
                output.error("routeId 只允许字母、数字、下划线、短横线、点");
                return;
            }

            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            if (routeExists(cfg, routeId)) {
                output.error("线路 [{}] 已存在", routeId);
                return;
            }

            MinecartRouteLine route;
            route.routeId = routeId;
            route.enabled = true;
            cfg.minecartRoutes.emplace_back(std::move(route));

            if (cfg.minecartRoutes.size() == 1) {
                cfg.minecartDefaultRouteId = routeId;
                cfg.minecartEditingRouteId = routeId;
            }

            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已创建线路 [{}]", routeId);
            saveAndReport(output);
        });

    cmd.overload<RouteIdParam>()
        .text("route")
        .text("line")
        .text("remove")
        .required("routeId")
        .execute([](CommandOrigin const&, CommandOutput& output, RouteIdParam const& param) {
            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);

            auto it = std::find_if(cfg.minecartRoutes.begin(), cfg.minecartRoutes.end(), [&](MinecartRouteLine const& route) {
                return normalizeRouteId(route.routeId) == routeId;
            });
            if (it == cfg.minecartRoutes.end()) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            cfg.minecartRoutes.erase(it);
            MinecartController::getInstance().clearRouteBindingsByRouteId(routeId);
            MinecartController::getInstance().resetRouteRuntimeState();

            if (cfg.minecartRoutes.empty()) {
                cfg.minecartDefaultRouteId = std::string(kDefaultRouteId);
                cfg.minecartEditingRouteId = std::string(kDefaultRouteId);
            } else {
                if (!routeExists(cfg, cfg.minecartDefaultRouteId)) {
                    cfg.minecartDefaultRouteId = normalizeRouteId(cfg.minecartRoutes.front().routeId);
                }
                if (!routeExists(cfg, cfg.minecartEditingRouteId)) {
                    cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
                }
            }

            output.success("已删除线路 [{}]", routeId);
            saveAndReport(output);
        });

    cmd.overload<RouteIdParam>()
        .text("route")
        .text("line")
        .text("use")
        .required("routeId")
        .execute([](CommandOrigin const&, CommandOutput& output, RouteIdParam const& param) {
            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            if (!routeExists(cfg, routeId)) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            cfg.minecartEditingRouteId = routeId;
            output.success("已切换当前编辑线路为 [{}]", routeId);
            saveAndReport(output);
        });

    cmd.overload<RouteIdParam>()
        .text("route")
        .text("line")
        .text("default")
        .required("routeId")
        .execute([](CommandOrigin const&, CommandOutput& output, RouteIdParam const& param) {
            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            if (!routeExists(cfg, routeId)) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            cfg.minecartDefaultRouteId = routeId;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置默认线路为 [{}]", routeId);
            saveAndReport(output);
        });

    cmd.overload<RouteIdToggleParam>()
        .text("route")
        .text("line")
        .text("enable")
        .required("routeId")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, RouteIdToggleParam const& param) {
            bool value = false;
            if (!tryParseToggle(output, param.value, value)) {
                return;
            }

            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            auto* route = findRouteById(cfg, routeId);
            if (!route) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            route->enabled = value;
            MinecartController::getInstance().resetRouteRuntimeState();
            output.success("已设置线路 [{}] = {}", routeId, value ? "开" : "关");
            saveAndReport(output);
        });

    cmd.overload<CartBindParam>()
        .text("cart")
        .text("bind")
        .required("routeId")
        .execute([](CommandOrigin const& origin, CommandOutput& output, CartBindParam const& param) {
            auto* actor = requireActor(origin, output);
            if (!actor) {
                return;
            }

            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            if (!routeExists(cfg, routeId)) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            if (!MinecartController::getInstance().bindNearestMinecartToRoute(*actor, routeId, kDefaultBindRadius)) {
                output.error("附近 {:.1f} 格内未找到矿车", kDefaultBindRadius);
                return;
            }

            output.success("已将最近矿车绑定到线路 [{}]", routeId);
        });

    cmd.overload<CartBindRadiusParam>()
        .text("cart")
        .text("bind")
        .required("routeId")
        .required("radius")
        .execute([](CommandOrigin const& origin, CommandOutput& output, CartBindRadiusParam const& param) {
            auto* actor = requireActor(origin, output);
            if (!actor) {
                return;
            }

            std::string routeId = normalizeRouteId(param.routeId);
            auto& cfg = ConfigManager::getInstance().get();
            normalizeRouteMeta(cfg);
            if (!routeExists(cfg, routeId)) {
                output.error("线路 [{}] 不存在", routeId);
                return;
            }

            float radius = normalizeBindRadius(param.radius);
            if (!MinecartController::getInstance().bindNearestMinecartToRoute(*actor, routeId, radius)) {
                output.error("附近 {:.1f} 格内未找到矿车", radius);
                return;
            }

            output.success("已将最近矿车绑定到线路 [{}]（半径 {:.1f}）", routeId, radius);
        });

    cmd.overload().text("cart").text("unbind").execute([](CommandOrigin const& origin, CommandOutput& output) {
        auto* actor = requireActor(origin, output);
        if (!actor) {
            return;
        }

        if (!MinecartController::getInstance().unbindNearestMinecartRoute(*actor, kDefaultBindRadius)) {
            output.error("附近 {:.1f} 格内未找到矿车", kDefaultBindRadius);
            return;
        }

        output.success("已解绑最近矿车的线路绑定");
    });

    cmd.overload<CartRadiusParam>()
        .text("cart")
        .text("unbind")
        .required("radius")
        .execute([](CommandOrigin const& origin, CommandOutput& output, CartRadiusParam const& param) {
            auto* actor = requireActor(origin, output);
            if (!actor) {
                return;
            }

            float radius = normalizeBindRadius(param.radius);
            if (!MinecartController::getInstance().unbindNearestMinecartRoute(*actor, radius)) {
                output.error("附近 {:.1f} 格内未找到矿车", radius);
                return;
            }

            output.success("已解绑最近矿车的线路绑定（半径 {:.1f}）", radius);
        });

    cmd.overload().text("cart").text("info").execute([](CommandOrigin const& origin, CommandOutput& output) {
        auto* actor = requireActor(origin, output);
        if (!actor) {
            return;
        }

        std::optional<std::string> routeId;
        if (!MinecartController::getInstance().getNearestMinecartRoute(*actor, kDefaultBindRadius, routeId)) {
            output.error("附近 {:.1f} 格内未找到矿车", kDefaultBindRadius);
            return;
        }

        if (routeId) {
            output.success("最近矿车已绑定线路 [{}]", *routeId);
        } else {
            auto const& cfg = ConfigManager::getInstance().get();
            if (cfg.minecartUnboundUseDefaultRoute) {
                output.success("最近矿车未绑定线路，将使用默认线路 [{}]", cfg.minecartDefaultRouteId);
            } else {
                output.success("最近矿车未绑定线路，且未绑定矿车不会走默认线路");
            }
        }
    });

    cmd.overload<CartRadiusParam>()
        .text("cart")
        .text("info")
        .required("radius")
        .execute([](CommandOrigin const& origin, CommandOutput& output, CartRadiusParam const& param) {
            auto* actor = requireActor(origin, output);
            if (!actor) {
                return;
            }

            float radius = normalizeBindRadius(param.radius);
            std::optional<std::string> routeId;
            if (!MinecartController::getInstance().getNearestMinecartRoute(*actor, radius, routeId)) {
                output.error("附近 {:.1f} 格内未找到矿车", radius);
                return;
            }

            if (routeId) {
                output.success("最近矿车已绑定线路 [{}]（半径 {:.1f}）", *routeId, radius);
            } else {
                auto const& cfg = ConfigManager::getInstance().get();
                if (cfg.minecartUnboundUseDefaultRoute) {
                    output.success("最近矿车未绑定线路，将使用默认线路 [{}]（半径 {:.1f}）", cfg.minecartDefaultRouteId, radius);
                } else {
                    output.success("最近矿车未绑定线路，且未绑定矿车不会走默认线路（半径 {:.1f}）", radius);
                }
            }
        });

    return true;
}

} // namespace my_mod
