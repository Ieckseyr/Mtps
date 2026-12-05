#pragma once
// HlibAbi.h - 与 HologramLib 的运行期软对接（GetModuleHandleW + GetProcAddress, 与 MhrAbi 同款约定）。
//
// 链接期不依赖 HologramLib.dll: 唯一用到的外部符号是 IHologramLib::getInstance()（按修饰名动态解析）,
// 之后的虚调用走双方各自编译的同一份公开头（接口契约"只在尾部追加", vtable 布局兼容）。
// 公开头已内嵌为 src/hologramlib/HologramLib.h, 换库版本时同步更新即可。
//
// HologramLib 未安装 / 版本不符时 available() == false: NPC传送点/悬浮字/皮肤等功能整体禁用,
// Mtps 其余功能不受影响。
#include <cstdint>

namespace hologramlib {
class IHologramLib;
}

namespace mtps {
namespace hlibabi {

// HologramLib 是否可用（已加载且版本满足最低要求）。
// 成功后缓存; 失败不缓存 —— 对方是插件, 加载顺序不定, 稍后才就绪也能接上（与 MhrAbi 同款约定）。
// 版本不符时只打一次 error 日志, 其余失败路径静默（由调用方决定是否提示）。
bool available();

// 取库实例; 不可用时返回 nullptr（调用方必须先过 available() 或自行判空）。
hologramlib::IHologramLib* lib();

// 运行时虚表布局（见 HlibAbi.cpp 的说明）。
// 27 号槽之后的取接口调用必须先按它选槽 —— 26.60.2 删掉 locatorBar 域后，
// sidebar()/actorEffects() 等整体前移 2 位，按老槽位调用会静默打到别的域上。
enum class Layout : std::uint8_t { Unknown = 0, LocatorBarPresent, LocatorBarRemoved };

Layout layout();

} // namespace hlibabi
} // namespace mtps
