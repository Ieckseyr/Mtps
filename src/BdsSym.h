#pragma once
// BdsSym.h - BDS 内部（MCNAPI）函数的运行期解析
//
// 为什么需要它: 26.60 的 LeviLamina.lib 只导出 LL 自己那层 API，BDS 内部符号
// （`MCNAPI`，例如 `TickingAreasManager::_addArea`）不再出现在导入库里 —— 直接调用会在
// 链接期报 LNK2019。LeviLamina 的符号解析器（ll::memory::Symbol，走 bedrock_runtime_data
// 里的符号表）仍然能按 mangled name 找到它们，所以改成"运行期解析 + 空指针降级"：
// 解析不到就不启用这项能力（日志里明确说一声），其余功能照常。
#include <string>

#include <mc/util/Bounds.h>
#include <mc/world/level/dimension/DimensionType.h>
#include <mc/world/level/ticking/AddTickingAreaStatus.h>
#include <mc/world/level/ticking/TickingAreaLoadMode.h>
#include <mc/world/level/ticking/TickingAreasManager.h>

class LevelStorage;

namespace mtps::bdssym {

// 幂等；第一次调用时解析全部符号并打一行日志
void init();

// 是否解析到了常加载区域 API（false = 只能靠 createNewChunk 兜底）
bool tickingAreaAvailable();

// 上次解析的诊断文本（日志 / 管理菜单用）
std::string statusText();

// TickingAreasManager::_addArea 的调用包装（符号没解析到就返回 Undefined）
::AddTickingAreaStatus callAddArea(
    ::TickingAreasManager&                mgr,
    ::DimensionType                       dim,
    std::string const&                    name,
    ::Bounds const&                       bounds,
    bool                                  isCircle,
    ::TickingAreasManager::AreaLimitCheck limitCheck,
    bool                                  persistent,
    ::TickingAreaLoadMode                 mode,
    ::LevelStorage&                       storage
);

} // namespace mtps::bdssym
