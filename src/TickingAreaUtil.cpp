#include "RandomTeleportInternal.h"
#include "BdsSym.h"

#include <mc/util/Bounds.h>
#include <mc/world/Pos.h>
#include <mc/world/level/ChunkPos.h>
#include <mc/world/level/chunk/ChunkSource.h>
#include <mc/world/level/dimension/Dimension.h>

#include <ll/api/mod/NativeMod.h>
#include <ll/api/service/Bedrock.h>

#include <mc/deps/core/utility/MCRESULT.h>
#include <mc/server/ServerLevel.h>
#include <mc/server/commands/CommandContext.h>
#include <mc/server/commands/CommandPermissionLevel.h>
#include <mc/server/commands/CurrentCmdVersion.h>
#include <mc/server/commands/MinecraftCommands.h>
#include <mc/server/commands/ServerCommandOrigin.h>
#include <mc/world/Minecraft.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/ticking/ITickingArea.h>
#include <mc/world/level/ticking/PendingArea.h>
#include <mc/world/level/ticking/TickingAreaDescription.h>
#include <mc/world/level/ticking/AddTickingAreaStatus.h>
#include <mc/world/level/ticking/TickingAreaLoadMode.h>
#include <mc/world/level/ticking/TickingAreaList.h>
#include <mc/world/level/ticking/TickingAreasManager.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_set>

namespace mtps {

static std::atomic<uint64_t> gAreaSeq{0};
std::string makeAreaName(std::string const& playerName) {
    std::string out{RTP_AREA_PREFIX};
    for (char c : playerName) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        out += ok ? c : '_';
    }
    out += '_';
    out += std::to_string(gAreaSeq.fetch_add(1));
    return out;
}

// 能不能建常加载区域。26.60 上引擎 API（_addArea）解析不到, 实际可用的是"原版 /tickingarea
// 命令"这条回退 —— 只要服务端命令系统在（BDS 专服恒在）就算可用。真正登记失败由 addRtpArea
// 的返回值体现, 调用方据 areaValid 自行降级（不等邻域、区块就绪就传）。
bool rtpAreaAvailable() {
    return true;
}

// 请求处理区块（每 tick 都会被调, 所以不打日志）
bool requestChunkLoad(int dimid, int blockX, int blockZ) {
    auto level = ll::service::getLevel();
    if (!level) return false;
    auto dim = level->getDimension((::DimensionType)dimid).lock();
    if (!dim) return false;

    auto const cp     = ::ChunkPos(blockX >> 4, blockZ >> 4);
    // 26.60: Dimension 上不再有 getChunkSource(), 区块源从主区块源的 BlockSource 上取
    auto&      source = (*dim).getBlockSourceFromMainChunkSource().getChunkSource();
    if (source.getExistingChunk(cp)) return true;
    return source.createNewChunk(cp, ::ChunkSource::LoadMode::Deferred, /*readOnly*/ false) != nullptr;
}

// 以控制台(Owner)身份执行一条原版命令。只能在主线程（tick / 命令回调）调用。
//
// 26.60 实测（2026-11-20 副本服探针, .audit/rtp-probe）:
//   · createNewChunk(Deferred) 对从未生成的区块**返回非空但永远不会推进** —— 连判 160 tick
//     始终 Unloaded。也就是说 26.60 上"靠 createNewChunk 推区块"这条路是死路,
//     随机传送的生成路径必然 200 tick 超时, 换点重随, 最后"没有找到安全位置"。
//   · TickingAreasManager::_addArea 的符号在 26.60 上解析不到（连 LeviLamina.lib 里有的
//     对照符号都解析不到, 说明这条运行期解析路子在 26.60 上整体不可用）。
//   · 同一块地改由**原版 /tickingarea 命令**登记常加载区域, 20 tick 内就到 Loaded。
// 所以常加载区域改走命令: 引擎自己的命令路径, 不依赖任何 MCNAPI 符号。
bool runServerCommand(int dimid, std::string const& cmd) {
    auto minecraft = ll::service::getMinecraft();
    auto level     = ll::service::getLevel();
    if (!minecraft || !level) return false;
    try {
        auto& commands = *(*minecraft).mCommands;
        auto& server   = static_cast<ServerLevel&>(*level);
        auto  origin   = std::make_unique<ServerCommandOrigin>(
            "MtpsRtp", server, CommandPermissionLevel::Owner, (::DimensionType)dimid
        );
        CommandContext context{cmd, std::move(origin), (int)CurrentCmdVersion::Latest};
        return commands.executeCommand(context, false).mSuccess;
    } catch (...) {
        return false;
    }
}

//常加载区域
AddTickingAreaStatus addRtpArea(Level& level, int dimid, std::string const& name,
                                int blockX, int blockZ, int radiusChunks) {
    // 单位注意: Bounds 的 x/z 是**区块**坐标（/tickingarea 的 circle 半径也是区块, 上限 4）, y 是方块。
    // 之前按方块填 (±64) 在区块解释下等于半径 129 区块 = 16641 个区块的巨型区域, 引擎先忙着生成
    // 外围、中心区块迟迟不到 → 表现为"登记成功但一直 Unloaded"。
    int const ccx = blockX >> 4;
    int const ccz = blockZ >> 4;
    int const r   = std::min(std::max(radiusChunks, 1), kMaxAreaRadiusChunks);

    // ① 引擎 API（非持久化、不写 LevelStorage）。26.60 上解析不到, 其它 LL 版本可能还在。
    if (bdssym::tickingAreaAvailable()) {
        int const side = 2 * r + 1;

        ::Bounds bounds{};
        bounds.mMin    = ::Pos{ccx - r, 64, ccz - r};
        bounds.mMax    = ::Pos{ccx + r, 64, ccz + r};
        bounds.mDim    = ::Pos{side, 1, side};
        bounds.mSide   = side;
        bounds.mArea   = side * side;
        bounds.mVolume = side * side;

        auto const st = bdssym::callAddArea(
            level.getTickingAreasMgr(), (::DimensionType)dimid, name, bounds, /*isCircle*/ true,
            TickingAreasManager::AreaLimitCheck::None, /*isPersistent*/ false,
            ::TickingAreaLoadMode::Preload, level.getLevelStorage()
        );
        if (st == ::AddTickingAreaStatus::Success) return st;
    }

    // ② 原版命令回退（26.60 的实际可用路径）。命令建的区域是**持久化**的, 所以删除也必须走
    //    命令（见 removeRtpArea）, 否则记录留在 LevelStorage 里, 下次开服引擎会把它读回来。
    std::string cmd = "tickingarea add circle " + std::to_string(ccx * 16 + 8) + " 64 "
                    + std::to_string(ccz * 16 + 8) + " " + std::to_string(r) + " " + name;
    return runServerCommand(dimid, cmd) ? ::AddTickingAreaStatus::Success
                                        : ::AddTickingAreaStatus::Undefined;
}

// debug测加载速度
ITickingArea* findRtpArea(Level& level, int dimid, std::string const& name) {
    try {
        auto& mgr = level.getTickingAreasMgr();
        auto  it  = mgr.mActiveAreas->find((::DimensionType)dimid);
        if (it == mgr.mActiveAreas->end() || !it->second) return nullptr;
        for (auto& a : *it->second->mTickingAreas) {
            if (a && a->getName() == name) return a.get();
        }
    } catch (...) {}
    return nullptr;
}

// debug检查是否处于加载阶段
bool areaStillPending(Level& level, int dimid, std::string const& name) {
    try {
        auto& mgr = level.getTickingAreasMgr();
        auto  it  = mgr.mPendingAreas->find((::DimensionType)dimid);
        if (it == mgr.mPendingAreas->end()) return false;
        for (auto& pa : it->second) {
            if (auto* n = pa.mName.operator->(); n != nullptr && *n == name) return true;
        }
    } catch (...) {}
    return false;
}

// 移除随机传送的加载区域
// 命令建的区域是**持久化**的（写进 LevelStorage）: 只从内存列表里摘掉的话, 下次开服引擎会把
// 它连同记录一起读回来, 于是每跑一次就多留一块常加载区域。所以先走命令删（命令会连带删掉
// LevelStorage 里的记录）, 再从内存列表兜底摘一遍（区域已被引擎移走/维度不符时命令会失败）。
// 26.60: removePendingAreaByName / findStandaloneAreasNamed / removeAreas 都是 MCNAPI 符号,
// 导入库里没有, 不能直接调。
void removeRtpArea(Level& level, int dimid, std::string const& name) {
    if (!name.empty() && name.rfind(RTP_AREA_PREFIX, 0) == 0) {
        runServerCommand(dimid, "tickingarea remove " + name);
    }
    try {
        auto& mgr    = level.getTickingAreasMgr();
        auto& active = *mgr.mActiveAreas;
        if (auto it = active.find((::DimensionType)dimid); it != active.end() && it->second) {
            auto& list = *it->second->mTickingAreas;
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [&](std::shared_ptr<ITickingArea> const& a) {
                                          if (!a) return false;
                                          try { return a->getName() == name; } catch (...) { return false; }
                                      }),
                       list.end());
        }
        // pending 表兜底（正常情况下临时区域不会进这里, 但清理一下更稳）
        auto& pending = *mgr.mPendingAreas;
        if (auto pit = pending.find((::DimensionType)dimid); pit != pending.end()) {
            auto& vec = pit->second;
            vec.erase(std::remove_if(vec.begin(), vec.end(),
                                     [&](PendingArea const& pa) {
                                         try {
                                             auto* n = pa.mName.operator->();
                                             return n != nullptr && *n == name;
                                         } catch (...) { return false; }
                                     }),
                      vec.end());
        }
    } catch (std::exception const& e) {
        RTP_DBG("[RTP][区域] 移除 {} 失败: {}", name, e.what());
    } catch (...) {
        RTP_DBG("[RTP][区域] 移除 {} 失败: 未知异常", name);
    }
}
// 兜底清除上次运行崩溃/异常残留的区域。
// 必须走命令删: 命令建的区域在 LevelStorage 里有记录, 只摘内存列表的话下次开服还会被读回来
// （而且读回来时会先把那批区块加载一遍, 白白吃性能）。收集名字 → 命令删 → 内存兜底。
void purgeStaleRtpAreas(Level& level) {
    std::vector<std::pair<int, std::string>> stale;
    try {
        auto& mgr = level.getTickingAreasMgr();
        for (auto& [dim, list] : *mgr.mActiveAreas) {
            if (!list) continue;
            for (auto const& area : *list->mTickingAreas) {
                if (!area) continue;
                try {
                    auto const& n = area->getName();
                    if (n.rfind(RTP_AREA_PREFIX, 0) == 0) stale.emplace_back((int)dim, n);
                } catch (...) {}
            }
        }
        for (auto& [dim, vec] : *mgr.mPendingAreas) {
            for (auto const& pa : vec) {
                try {
                    auto* n = pa.mName.operator->();
                    if (n != nullptr && n->rfind(RTP_AREA_PREFIX, 0) == 0) {
                        stale.emplace_back((int)dim, *n);
                    }
                } catch (...) {}
            }
        }
    } catch (...) {}
    if (stale.empty()) return;

    // 先命令删（会改引擎列表, 所以名字已经收集完了）
    std::unordered_set<std::string> seen;
    int removed = 0;
    for (auto const& [dim, name] : stale) {
        if (!seen.insert(std::to_string(dim) + "|" + name).second) continue;
        runServerCommand(dim, "tickingarea remove " + name);
        removed++;
    }
    // 内存兜底（命令没删掉的, 至少别让它继续吃性能）
    try {
        auto& mgr = level.getTickingAreasMgr();
        for (auto& [dim, list] : *mgr.mActiveAreas) {
            if (!list) continue;
            auto& areas = *list->mTickingAreas;
            areas.erase(std::remove_if(areas.begin(), areas.end(),
                                       [&](std::shared_ptr<ITickingArea> const& area) {
                                           if (!area) return false;
                                           try {
                                               return area->isStandalone()
                                                   && area->getName().rfind(RTP_AREA_PREFIX, 0) == 0;
                                           } catch (...) { return false; }
                                       }),
                        areas.end());
        }
        for (auto& [dim, vec] : *mgr.mPendingAreas) {
            vec.erase(std::remove_if(vec.begin(), vec.end(),
                                     [&](PendingArea const& pa) {
                                         try {
                                             auto* n = pa.mName.operator->();
                                             return n != nullptr && n->rfind(RTP_AREA_PREFIX, 0) == 0;
                                         } catch (...) { return false; }
                                     }),
                      vec.end());
        }
    } catch (...) {}
    if (removed > 0) {
        rtpLogger().info("[RTP] 已清理 {} 个上次运行残留的常加载区域", removed);
    }
}

} // namespace mtps
