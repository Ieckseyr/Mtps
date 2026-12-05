// BdsSym.cpp - BDS 内部函数（MCNAPI）的 mangled-name 运行期解析
#include "BdsSym.h"

#include "RandomTeleportInternal.h"   // rtpLogger

#include <ll/api/memory/Symbol.h>

#include <mc/util/Bounds.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/dimension/DimensionType.h>
#include <mc/world/level/ticking/AddTickingAreaStatus.h>
#include <mc/world/level/ticking/TickingAreaLoadMode.h>
#include <mc/world/level/ticking/TickingAreasManager.h>

#include <atomic>
#include <mutex>

namespace mtps::bdssym {

namespace {

// _addArea(DimensionType, string const&, Bounds const&, bool, AreaLimitCheck, bool,
//          TickingAreaLoadMode, LevelStorage&) —— 成员函数的 mangled name 与 26.51 一致,
// 26.60 只改了导出表（不再导出 MCNAPI），签名没变。
constexpr char const* kAddAreaSym =
    "?_addArea@TickingAreasManager@@QEAA?AW4AddTickingAreaStatus@@UDimensionType@@"
    "AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@AEBUBounds@@_N"
    "W4AreaLimitCheck@1@3W4TickingAreaLoadMode@@AEAVLevelStorage@@@Z";

using AddAreaFn = ::AddTickingAreaStatus (*)(
    ::TickingAreasManager*, ::DimensionType, std::string const&, ::Bounds const&, bool,
    ::TickingAreasManager::AreaLimitCheck, bool, ::TickingAreaLoadMode, ::LevelStorage&);

std::atomic<AddAreaFn>  sAddArea{nullptr};
std::atomic<bool>       sInited{false};
std::mutex              sInitMutex;
std::string             sStatus{"未初始化"};

} // namespace

void init() {
    if (sInited.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(sInitMutex);
    if (sInited.load(std::memory_order_relaxed)) return;

    // 不同 LL 版本 / 不同符号源接受的写法不一样, 逐个试（每试一次才几微秒, 只在启用时一次）
    constexpr char const* kCandidates[] = {
        kAddAreaSym,
        "?_addArea@TickingAreasManager@@QEAA?AW4AddTickingAreaStatus@@UDimensionType@@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@AEBUBounds@@_NW4AreaLimitCheck@1@3W4TickingAreaLoadMode@@AEAVLevelStorage@@@Z",
        "?addArea@TickingAreasManager@@",
        "TickingAreasManager::_addArea",
        "_addArea",
    };
    void* addArea = nullptr;
    char const* usedName = nullptr;
    for (auto const* cand : kCandidates) {
        try {
            addArea = ::ll::memory::SymbolView{std::string_view{cand}}.resolve(/*disableErrorOutput*/ true);
        } catch (...) {
            addArea = nullptr;
        }
        if (addArea) { usedName = cand; break; }
    }
    sAddArea.store(reinterpret_cast<AddAreaFn>(addArea), std::memory_order_release);

    if (addArea) {
        sStatus = "常加载区域: 引擎 API 已解析（_addArea, 非持久化）";
        rtpLogger().info("[RTP] TickingAreasManager::_addArea 运行期解析成功（26.60 导入库不再导出 MCNAPI）");
    } else {
        // 26.60 实测: 这条运行期解析整体不可用（连 LeviLamina.lib 里确实存在的对照符号也解析不到）。
        // 但随机传送不靠它了 —— addRtpArea 会自动回退到原版 /tickingarea 命令（实测可用, 见
        // TickingAreaUtil.cpp）。所以这里是"信息"不是"警告": 功能没降级。
        sStatus = "常加载区域: 引擎 API 解析不到（26.60 正常）→ 改走原版 /tickingarea 命令登记";
        rtpLogger().info("[RTP] TickingAreasManager::_addArea 解析不到（26.60 上整条运行期解析路不可用）"
                         "→ 常加载区域改走原版 /tickingarea 命令, 生成路径不受影响");
    }
    (void)usedName;
    sInited.store(true, std::memory_order_release);
}

bool tickingAreaAvailable() {
    init();
    return sAddArea.load(std::memory_order_acquire) != nullptr;
}

std::string statusText() {
    init();
    return sStatus;
}

// 给 TickingAreaUtil 用的内部入口（不对外暴露函数指针类型）
::AddTickingAreaStatus callAddArea(::TickingAreasManager& mgr, ::DimensionType dim,
                                   std::string const& name, ::Bounds const& bounds, bool isCircle,
                                   ::TickingAreasManager::AreaLimitCheck limitCheck, bool persistent,
                                   ::TickingAreaLoadMode mode, ::LevelStorage& storage) {
    init();
    auto fn = sAddArea.load(std::memory_order_acquire);
    if (!fn) return ::AddTickingAreaStatus::Undefined;
    return fn(&mgr, dim, name, bounds, isCircle, limitCheck, persistent, mode, storage);
}

} // namespace mtps::bdssym
