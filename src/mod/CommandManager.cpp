#include "mod/CommandManager.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <iterator>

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

int secondsToTicks(float seconds) {
    float safeSeconds = std::max(seconds, 0.05f);
    return std::max(1, static_cast<int>(std::lround(safeSeconds * 20.0f)));
}

float normalizeRadius(float radius) { return std::max(radius, 0.2f); }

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

void saveAndReport(CommandOutput& output) {
    if (ConfigManager::getInstance().save()) {
        output.success("配置已保存");
    } else {
        output.error("配置保存失败，请查看日志");
    }
}

void printCurrentConfig(CommandOutput& output) {
    auto const& cfg = ConfigManager::getInstance().get();
    output.success(
        "自动驾驶={}, 速度={:.3f}, 路径停靠={}, 停靠点数量={}",
        cfg.minecartAutoPilotEnabled ? "开" : "关",
        cfg.minecartAutoDriveSpeed,
        cfg.minecartRouteStopEnabled ? "开" : "关",
        cfg.minecartStopPoints.size()
    );
}

void listPoints(CommandOutput& output) {
    auto const& points = ConfigManager::getInstance().get().minecartStopPoints;
    if (points.empty()) {
        output.success("当前没有停靠点");
        return;
    }

    output.success("停靠点列表（共 {} 个）:", points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        auto const& p = points[i];
        output.success(
            "#{} [{}] dim={} pos=({:.2f}, {:.2f}, {:.2f}) r={:.2f} stop={}tick({:.2f}s) horizontalOnly={}",
            i + 1,
            p.enabled ? "on" : "off",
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
    cfg.minecartRouteStopEnabled = true;
    cfg.minecartStopPoints.emplace_back(point);
    MinecartController::getInstance().resetRouteRuntimeState();

    output.success(
        "已添加停靠点 #{}: dim={} ({:.2f}, {:.2f}, {:.2f}), 半径={:.2f}, 停车={}tick({:.2f}s), horizontalOnly={}",
        cfg.minecartStopPoints.size(),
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

    cmd.overload().text("list").execute([](CommandOrigin const&, CommandOutput& output) { listPoints(output); });

    cmd.overload<SpeedParam>().text("speed").required("speed").execute(
        [](CommandOrigin const&, CommandOutput& output, SpeedParam const& param) {
            if (param.speed <= 0.0f) {
                output.error("速度必须大于 0");
                return;
            }

            auto& cfg                  = ConfigManager::getInstance().get();
            cfg.minecartAutoDriveSpeed = param.speed;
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
            auto* actor = origin.getEntity();
            if (!actor) {
                output.error("point add 需要由玩家/实体执行，控制台请使用 point addat");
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
        [](CommandOrigin const&, CommandOutput& output) { listPoints(output); }
    );

    cmd.overload<RemovePointParam>().text("point").text("remove").required("index").execute(
        [](CommandOrigin const&, CommandOutput& output, RemovePointParam const& param) {
            auto& points = ConfigManager::getInstance().get().minecartStopPoints;
            if (param.index <= 0 || param.index > static_cast<int>(points.size())) {
                output.error("索引越界，当前范围: 1 ~ {}", points.size());
                return;
            }

            size_t idx = static_cast<size_t>(param.index - 1);
            auto   old = points[idx];
            points.erase(points.begin() + static_cast<std::ptrdiff_t>(idx));
            MinecartController::getInstance().resetRouteRuntimeState();

            output.success(
                "已删除停靠点 #{}: dim={} ({:.2f}, {:.2f}, {:.2f})",
                param.index,
                old.dimensionId,
                old.x,
                old.y,
                old.z
            );
            saveAndReport(output);
        });

    cmd.overload().text("point").text("clear").execute([](CommandOrigin const&, CommandOutput& output) {
        auto& points = ConfigManager::getInstance().get().minecartStopPoints;
        points.clear();
        MinecartController::getInstance().resetRouteRuntimeState();
        output.success("已清空全部停靠点");
        saveAndReport(output);
    });

    return true;
}

} // namespace my_mod
