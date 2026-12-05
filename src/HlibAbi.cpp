#include "HlibAbi.h"

#include <hologramlib/HologramLib.h>

#include <ll/api/io/Logger.h>
#include <ll/api/mod/NativeMod.h>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#endif

namespace mtps {
namespace hlibabi {

namespace {

// 运行库最低可用版本（低于它的老库没有下面这些能力域，尾部虚表槽会缺）
constexpr uint32_t kMinVersion = 0x012900;

// ⚠️ 虚表布局在 1.36/1.37 之间变过两次。
// HologramLib 1.36.0（0x012A00）删掉了 ILocatorBar / ILocatorBarExt 两个域，IHologramLib
// 从 27 号槽起整体前移 2 位（sidebar() 34→32、actorEffects() 33→31 …）；
// 1.37.0（0x012B00）又把 27/32 号槽以空接口 IReservedDomain 放回，槽位顺序恢复成与
// 0x012900 完全一致（库的 AbiCompat 也明确「只认 version()，不再按槽号猜布局」）。
//
// 本插件目前只用到 shapes()（1 号槽，三版布局一致），所以布局未知时仍可放行；
// 但**任何 27 号槽之后的取接口调用必须先看 layout() 选对槽位**。
// （Layout 枚举在 HlibAbi.h 里，供其它 TU 使用）
constexpr uint32_t kAbiLocatorBarPresent = 0x012900;
constexpr uint32_t kAbiLocatorBarRemoved = 0x012A00;
constexpr uint32_t kAbiReservedSlotsRestored = 0x012B00; // 27/32 空槽放回，顺序同 0x012900

constexpr Layout detectLayout(uint32_t v) noexcept {
    switch (v) {
    case kAbiLocatorBarPresent:
    case kAbiReservedSlotsRestored:
        return Layout::LocatorBarPresent;
    case kAbiLocatorBarRemoved:
        return Layout::LocatorBarRemoved;
    default:
        return Layout::Unknown;
    }
}

constexpr char const* layoutName(Layout l) noexcept {
    switch (l) {
    case Layout::LocatorBarPresent:
        return "locatorBar 保留槽（27/32 空接口，顺序同 0x012900）";
    case Layout::LocatorBarRemoved:
        return "locatorBar 域已移除（1.36 布局）";
    default:
        return "未知布局";
    }
}

// HologramLib.dll 唯一被 Mtps 用到的导出符号（静态成员 getInstance, 返回 IHologramLib&）
constexpr char const* kGetInstanceSymbol = "?getInstance@IHologramLib@hologramlib@@SAAEAV12@XZ";

using GetInstanceFn = hologramlib::IHologramLib& (*)();

// 解析成功后缓存; 失败不缓存（对方稍后才就绪也能接上）
hologramlib::IHologramLib* gLib{nullptr};
Layout                     gLayout{Layout::Unknown};
bool                       gVersionLogged{false};

} // namespace

Layout layout() { return gLayout; }

bool available() {
    if (gLib) return true;

    auto* h = ::GetModuleHandleW(L"HologramLib.dll");
    if (!h) return false;
    auto const get = reinterpret_cast<GetInstanceFn>(::GetProcAddress(h, kGetInstanceSymbol));
    if (!get) return false;

    auto&      lib = get();
    uint32_t const ver = lib.version();
    if (ver < kMinVersion) {
        if (!gVersionLogged) {
            gVersionLogged = true;
            ll::mod::NativeMod::current()->getLogger().error(
                "[HLib] HologramLib 版本过低: 当前 0x{:06X}, 本插件按 0x{:06X} 编译 → 拒绝连接",
                ver,
                kMinVersion
            );
        }
        return false;
    }

    auto const lay = detectLayout(ver);
    gLib    = &lib;
    gLayout = lay;
    if (lay == Layout::Unknown) {
        // 只用到 1 号槽的 shapes()，未知布局也能用；但必须让人看见这个风险
        ll::mod::NativeMod::current()->getLogger().warn(
            "[HLib] HologramLib 版本 0x{:06X} 不在已知布局表内（{}）。"
            "当前只用 shapes()（1 号槽）故放行；若要用 27 号槽之后的接口，先在 HlibAbi 里补槽位表",
            ver,
            layoutName(lay)
        );
    } else {
        ll::mod::NativeMod::current()->getLogger().info(
            "[HLib] HologramLib 已连接 (版本 0x{:06X}, {})",
            ver,
            layoutName(lay)
        );
    }
    return true;
}

hologramlib::IHologramLib* lib() { return available() ? gLib : nullptr; }

} // namespace hlibabi
} // namespace mtps
