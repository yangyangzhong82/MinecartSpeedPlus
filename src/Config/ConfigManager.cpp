#include "ConfigManager.h"

#include <fstream>
#include <functional>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ConfigSerialization.h"
#include "I18n/I18n.h"
#include "mod/Entry.h"
#include "mod/Gloabl.h"

namespace my_mod {

namespace {

constexpr std::string_view kDefaultRouteId = "default";

void normalizeRouteConfig(Config& cfg) {
    if (cfg.minecartDefaultRouteId.empty()) {
        cfg.minecartDefaultRouteId = std::string(kDefaultRouteId);
    }
    if (cfg.minecartEditingRouteId.empty()) {
        cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
    }

    std::unordered_set<std::string> routeIds;
    routeIds.reserve(cfg.minecartRoutes.size());

    for (auto& route : cfg.minecartRoutes) {
        std::string base = route.routeId.empty() ? cfg.minecartDefaultRouteId : route.routeId;
        std::string id   = base;
        int         idx  = 2;
        while (routeIds.contains(id)) {
            id = base + "_" + std::to_string(idx++);
        }
        route.routeId = id;
        routeIds.insert(id);
    }

    auto hasRouteId = [&](std::string const& routeId) -> bool {
        for (auto const& route : cfg.minecartRoutes) {
            if (route.routeId == routeId) {
                return true;
            }
        }
        return false;
    };

    if (!cfg.minecartRoutes.empty()) {
        if (!hasRouteId(cfg.minecartDefaultRouteId)) {
            cfg.minecartDefaultRouteId = cfg.minecartRoutes.front().routeId;
        }
        if (!hasRouteId(cfg.minecartEditingRouteId)) {
            cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
        }
    } else {
        cfg.minecartEditingRouteId = cfg.minecartDefaultRouteId;
    }
}

} // namespace

ConfigManager& ConfigManager::getInstance() {
    static ConfigManager instance;
    return instance;
}

ConfigManager::ConfigManager() : mConfig(std::make_unique<Config>()) {}

ConfigManager::~ConfigManager() = default;

bool ConfigManager::load(const std::string& path) {
    mConfigPath = path;
    std::ifstream file(path);
    if (!file.is_open()) {
        logger.info(tr("config.not_found", path));
        normalizeRouteConfig(*mConfig);
        return save();
    }

    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();

    nlohmann::json userJson;
    try {
        userJson = nlohmann::json::parse(content, nullptr, true, true);
        *mConfig = userJson.get<Config>();
    } catch (const nlohmann::json::exception& e) {
        logger.error(tr("config.parse_error", e.what()));
        return false;
    }

    normalizeRouteConfig(*mConfig);

    nlohmann::json defaultJson = Config{};
    std::function<void(
        const nlohmann::json&,
        const nlohmann::json&,
        std::string,
        std::vector<std::string>&
    )>
        findMissingKeys = [&](const nlohmann::json& defaults,
                              const nlohmann::json& user,
                              std::string           prefix,
                              std::vector<std::string>& missing) {
            for (const auto& item : defaults.items()) {
                if (!user.contains(item.key())) {
                    missing.push_back(prefix + item.key());
                } else if (item.value().is_object() && user.at(item.key()).is_object()) {
                    findMissingKeys(item.value(), user.at(item.key()), prefix + item.key() + ".", missing);
                }
            }
        };

    std::vector<std::string> missingKeys;
    findMissingKeys(defaultJson, userJson, "", missingKeys);

    if (!missingKeys.empty()) {
        auto& modLogger = Entry::getInstance().getSelf().getLogger();
        modLogger.warn(tr("config.missing_keys"));
        modLogger.warn(tr("config.missing_keys_hint"));
        for (const auto& key : missingKeys) {
            modLogger.warn(tr("config.missing_key_item", key));
        }
        modLogger.warn(tr("config.regenerate_hint"));
    }

    Entry::getInstance().getSelf().getLogger().setLevel(mConfig->logLevel);
    return true;
}

bool ConfigManager::save() {
    try {
        std::ofstream file(mConfigPath, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            Entry::getInstance().getSelf().getLogger().error(tr("config.save_error", "open file failed"));
            return false;
        }

        normalizeRouteConfig(*mConfig);

        auto boolText = [](bool value) { return value ? "true" : "false"; };
        nlohmann::json routesJson = mConfig->minecartRoutes;

        std::ostringstream out;
        out << "{\n"
            << "    // 配置文件版本，请勿手动修改\n"
            << "    \"version\": " << mConfig->version << ",\n\n"
            << "    // 日志等级：0=Trace, 1=Debug, 2=Info, 3=Warn, 4=Error, 5=Fatal\n"
            << "    \"logLevel\": " << static_cast<int>(mConfig->logLevel) << ",\n\n"
            << "    // 语言：zh_CN 或 en_US\n"
            << "    \"language\": \"" << mConfig->language << "\",\n\n"
            << "    // 是否启用矿车无人自动驾驶功能\n"
            << "    \"minecartAutoPilotEnabled\": " << boolText(mConfig->minecartAutoPilotEnabled) << ",\n\n"
            << "    // 是否要求矿车必须“无乘客”才自动驾驶\n"
            << "    \"minecartRequireNoPassenger\": " << boolText(mConfig->minecartRequireNoPassenger) << ",\n\n"
            << "    // 是否在“附近有玩家”时自动停车\n"
            << "    \"minecartStopWhenPlayerNearby\": " << boolText(mConfig->minecartStopWhenPlayerNearby) << ",\n\n"
            << "    // 玩家检测时是否忽略模拟玩家（假人）\n"
            << "    \"minecartIgnoreSimulatedPlayer\": " << boolText(mConfig->minecartIgnoreSimulatedPlayer) << ",\n\n"
            << "    // 玩家检测半径（方块）\n"
            << "    \"minecartPlayerDetectRadius\": " << mConfig->minecartPlayerDetectRadius << ",\n\n"
            << "    // 无玩家时矿车自动驾驶速度（建议 0.05 ~ 0.4）\n"
            << "    \"minecartAutoDriveSpeed\": " << mConfig->minecartAutoDriveSpeed << ",\n\n"
            << "    // 普通铁轨速度覆盖（<= 0 表示使用 minecartAutoDriveSpeed）\n"
            << "    \"minecartRailSpeedNormal\": " << mConfig->minecartRailSpeedNormal << ",\n\n"
            << "    // 动力铁轨速度覆盖（<= 0 表示使用 minecartAutoDriveSpeed）\n"
            << "    \"minecartRailSpeedPowered\": " << mConfig->minecartRailSpeedPowered << ",\n\n"
            << "    // 探测铁轨速度覆盖（<= 0 表示使用 minecartAutoDriveSpeed）\n"
            << "    \"minecartRailSpeedDetector\": " << mConfig->minecartRailSpeedDetector << ",\n\n"
            << "    // 激活铁轨速度覆盖（<= 0 表示使用 minecartAutoDriveSpeed）\n"
            << "    \"minecartRailSpeedActivator\": " << mConfig->minecartRailSpeedActivator << ",\n\n"
            << "    // 过弯速度上限（<= 0 表示不限制）\n"
            << "    \"minecartCurveSpeedLimit\": " << mConfig->minecartCurveSpeedLimit << ",\n\n"
            << "    // 转向判定最低速度（建议 0.05 ~ 0.15）\n"
            << "    \"minecartTurnDetectMinSpeed\": " << mConfig->minecartTurnDetectMinSpeed << ",\n\n"
            << "    // 主导轴判定倍率（> 1，越大越不敏感）\n"
            << "    \"minecartTurnDominantAxisRatio\": " << mConfig->minecartTurnDominantAxisRatio << ",\n\n"
            << "    // 判定转向后，非主导轴残余速度保留比例（0~1，越小抑制越强）\n"
            << "    \"minecartTurnResidualKeepRatio\": " << mConfig->minecartTurnResidualKeepRatio << ",\n\n"
            << "    // 记录矿车方向的最低速度阈值（低于该值不更新方向）\n"
            << "    \"minecartRememberMinSpeed\": " << mConfig->minecartRememberMinSpeed << ",\n\n"
            << "    // 当前速度低于该阈值时，才会尝试自动重新启动\n"
            << "    \"minecartStartWhenSpeedBelow\": " << mConfig->minecartStartWhenSpeedBelow << ",\n\n"
            << "    // 无玩家在线时，是否给矿车补充 ticking area（跨区块持续运行）\n"
            << "    \"minecartKeepTickingWithoutPlayers\": " << boolText(mConfig->minecartKeepTickingWithoutPlayers)
            << ",\n\n"
            << "    // ticking area 刷新间隔（tick，20 tick = 1 秒）\n"
            << "    \"minecartTickingAreaRefreshTicks\": " << mConfig->minecartTickingAreaRefreshTicks << ",\n\n"
            << "    // 是否启用路径停靠点：进入指定点后停车 stopTicks，再自动启动\n"
            << "    \"minecartRouteStopEnabled\": " << boolText(mConfig->minecartRouteStopEnabled) << ",\n\n"
            << "    // 路径是否按站点顺序运行\n"
            << "    \"minecartRouteSequentialEnabled\": " << boolText(mConfig->minecartRouteSequentialEnabled)
            << ",\n\n"
            << "    // 是否只允许单方向运行（禁止逆行）\n"
            << "    \"minecartRouteSingleDirection\": " << boolText(mConfig->minecartRouteSingleDirection) << ",\n\n"
            << "    // 到达终点站后是否自动清除矿车\n"
            << "    \"minecartRouteClearMinecartAtEnd\": " << boolText(mConfig->minecartRouteClearMinecartAtEnd)
            << ",\n\n"
            << "    // 玩家靠近站点时，是否从上一站自动发出空矿车\n"
            << "    \"minecartStationAutoDispatchEnabled\": " << boolText(mConfig->minecartStationAutoDispatchEnabled)
            << ",\n\n"
            << "    // 触发自动发车的玩家检测半径（方块）\n"
            << "    \"minecartStationDetectRadius\": " << mConfig->minecartStationDetectRadius << ",\n\n"
            << "    // 站点附近已有矿车时，不再发车；该值为检测半径（方块）\n"
            << "    \"minecartStationCartCheckRadius\": " << mConfig->minecartStationCartCheckRadius << ",\n\n"
            << "    // 同一站点自动发车冷却（tick）\n"
            << "    \"minecartStationDispatchCooldownTicks\": " << mConfig->minecartStationDispatchCooldownTicks
            << ",\n\n"
            << "    // 默认线路 ID（未绑定矿车会使用该线路）\n"
            << "    \"minecartDefaultRouteId\": \"" << mConfig->minecartDefaultRouteId << "\",\n\n"
            << "    // 当前编辑线路 ID（point 命令作用对象）\n"
            << "    \"minecartEditingRouteId\": \"" << mConfig->minecartEditingRouteId << "\",\n\n"
            << "    // 未绑定路线的矿车是否自动走默认线路\n"
            << "    \"minecartUnboundUseDefaultRoute\": " << boolText(mConfig->minecartUnboundUseDefaultRoute)
            << ",\n\n"
            << "    // 多线路配置（每条线路含 routeId 与 points）\n"
            << "    // points 字段结构：enabled/dimensionId/x/y/z/radius/stopTicks/horizontalOnly\n"
            << "    \"minecartRoutes\": " << routesJson.dump(4) << "\n"
            << "}\n";

        file << out.str();
        file.close();
    } catch (const std::exception& e) {
        Entry::getInstance().getSelf().getLogger().error(tr("config.save_error", e.what()));
        return false;
    }
    return true;
}

Config& ConfigManager::get() { return *mConfig; }

const Config& ConfigManager::get() const { return *mConfig; }

} // namespace my_mod
