// Mtps.cpp - 插件入口: 命令注册 / 事件监听 / NPC 交互路由 / tick 驱动
#include "Mtps.h"

#include "ArchiveScanner.h"
#include "BdsSym.h"
#include "Config.h"
#include "DataStore.h"
#include "LandingPoolService.h"
#include "Menu.h"
#include "Pinyin.h"
#include "PoolWarmer.h"
#include "NpcTeleport.h"
#include "NpcSkin.h"
#include "HlibAbi.h"
#include "RandomTeleport.h"
#include "TpaRally.h"
#include "TpUtil.h"

#include <hologramlib/HologramLib.h>

#include "MtpsPapi.h"

#include <windows.h>   // __try/__except + GetExceptionCode

#include <algorithm>
#include <filesystem>
#include <cctype>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/player/PlayerJoinEvent.h>
#include <ll/api/event/world/ServerLevelTickEvent.h>
#include <ll/api/mod/NativeMod.h>
#include <ll/api/mod/RegisterHelper.h>
#include <ll/api/service/Bedrock.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandPermissionLevel.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/level/Level.h>

#include <cctype>
#include <set>

// LeviLamina 26.40 事件 ID 对齐补丁: 26.40 把事件类挪进 inline namespace, 而 EventId 基于
// 类型名反射 —— Clang 省略 inline ns、MSVC 保留, 两侧 hash 不一致, MSVC 插件收不到任何
// ll::event 事件(RTP 无响应 / TPS 恒 0)。这里显式特化 getEventId 对齐 Clang 侧的名字。
namespace ll::event {
template <>
constexpr EventIdView getEventId<::ll::event::world::ServerLevelTickEvent> =
    EventIdView{"ll::event::ServerLevelTickEvent"};
} // namespace ll::event

namespace mtps {

using ll::command::CommandRegistrar;
using ll::command::CommandHandle;

namespace {

Player* playerOf(CommandOrigin const& origin) {
    auto* entity = origin.getEntity();
    return (entity && entity->isPlayer()) ? static_cast<Player*>(entity) : nullptr;
}

Player* checkOp(CommandOrigin const& origin, CommandOutput& output) {
    auto* player = playerOf(origin);
    if (!player) {
        output.error("§c需要玩家执行");
        return nullptr;
    }
    if ((int)player->getCommandPermissionLevel() < 1) {
        output.error("§c权限不足（需OP）");
        return nullptr;
    }
    return player;
}

// ── 出错探针 ──────────────────────────────────────────────────────────────
// LL 的指令接口在云上会抛异常, 但 /EHa 的 catch(...) 拿不到异常码, 日志只能写"出错"。
// 这里用一个不含 C++ 对象的独立函数 + __except 把真实的 SEH 码抓出来:
//   0xC0000005 访问冲突 / 0xC06D007E 延迟加载找不到模块 / 0xC06D007F 找不到导出 /
//   0xE06D7363 C++ 异常（具体文本由调用方 catch 到 what()）/ 0 = 正常
static unsigned long probeGuard(void (*fn)(void*), void* ctx) {
    __try {
        fn(ctx);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return (unsigned long)GetExceptionCode();
    }
}

// 把异常码翻成能直接看的字
static char const* probeCodeText(unsigned long code) {
    switch (code) {
        case 0:          return "正常";
        case 0xC0000005: return "0xC0000005 访问冲突";
        case 0xC06D007E: return "0xC06D007E 延迟加载: 找不到模块";
        case 0xC06D007F: return "0xC06D007F 延迟加载: 找不到导出函数";
        case 0xE06D7363: return "0xE06D7363 C++ 异常";
        case 0xC000001D: return "0xC000001D 非法指令";
        case 0xC0000094: return "0xC0000094 整数除零";
        default:         return "未知码";
    }
}

// 重载配置与数据（/mtps reload 的子参数实现）
void commandReload(CommandOutput& output) {
    DataStore::getInstance().saveAll();     // 先落盘, 免得丢掉还在合并窗口里的改动
    bool cfgOk  = Config::getInstance().reload();
    bool dataOk = DataStore::getInstance().loadAll();
    skins::refresh();                       // 皮肤目录可能新增了文件, 重新扫一遍
    papi::registerAll();                    // 格式可能变了, 重新注册占位符
    output.success(std::string("Mtps 重载完成: 配置=") + (cfgOk ? "成功" : "失败") +
                   " 数据=" + (dataOk ? "成功" : "失败") + " PAPI=" + papi::statusText());
}

} // namespace

// 命令参数结构（命名空间级, 避免局部 struct 触发 MSVC ICE）。
// 必须在匿名命名空间之外: clang(26.60 起用 clang-cl 构建) 下 pfr 反射要求参数类型有链接,
// 否则报 "fake_object<...> ... its type does not have linkage"（MeowPAPI 的 PageParam 同款）
struct ActionP {
    std::string action{""};
};

Mtps& Mtps::getInstance() {
    static Mtps instance;
    return instance;
}

bool Mtps::load() {
    // 整段兜异常: 数据文件是从旧版本/JS 版继承来的, 字段类型不符会让 nlohmann 抛异常。
    // 异常穿出去的话 LeviLamina 只会打"无法加载 Mtps", 什么原因都看不到 —— 这里至少把
    // 原因写进日志（DataStore 内部还会点名具体是哪个 json）。
    try {
        // 配置 + 数据加载
        if (!Config::getInstance().load()) {
            getSelf().getLogger().error("配置加载失败（Meowdata/Mtps/Config.json 打不开或格式不对）");
            return false;
        }
        if (!DataStore::getInstance().loadAll()) {
            getSelf().getLogger().warn("部分数据文件加载失败（可能为首次运行, 或文件被占用）");
        }
        // 拼音表（可选）: Meowdata/Mtps/pinyin.txt, 供传送点模糊搜索按拼音/首字母匹配
        loadPinyinTable();
        if (pinyinTableLoaded()) {
            getSelf().getLogger().info("拼音表已加载, 传送点搜索支持拼音/首字母匹配");
        } else {
            getSelf().getLogger().info("未找到 Meowdata/Mtps/pinyin.txt, 传送点搜索的拼音匹配已跳过");
        }
    } catch (std::exception const& e) {
        getSelf().getLogger().error("加载数据时抛出异常: {}", e.what());
        return false;
    } catch (...) {
        getSelf().getLogger().error("加载数据时抛出未知异常");
        return false;
    }
    return true;
}

// 启用阶段的兜底: 这一路要调引擎和 HologramLib, 出问题(含访问冲突, 工程用的是 /EHa)时
// 至少把原因写进日志并让插件干净地停用, 而不是把服务器带崩
bool Mtps::enable() {
    try {
        return enableInner();
    } catch (std::exception const& e) {
        getSelf().getLogger().error("启用失败（异常）: {}", e.what());
        return false;
    } catch (...) {
        getSelf().getLogger().error("启用失败（未知异常/访问冲突）；"
                                    "上面最近的 [指令] 行就是出错的那一步");
        return false;
    }
}

bool Mtps::enableInner() {
    // HologramLib 为软依赖（运行期动态解析, 不参与链接）: 未安装 / 版本不符时
    // 只禁用 NPC传送点/悬浮字/皮肤, 其余功能不受影响。
    // 版本要求 1.19.1（多播 ghost 交互 + NPC 皮肤 blob API）, 握手在 hlibabi::available() 内。
    if (hlibabi::available()) {
        uint32_t const ver = hlibabi::lib()->version();

        // 启用各步骤都留一行日志: 这一路要调引擎和 HologramLib, 万一某步把访问冲突带出来,
        // 有步骤日志才能一眼看出是哪一步（踩过一次: 只看到"载体已创建"然后进程就没了）
        if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 1/6 HologramLib 版本=0x{:06X}, 开始扫皮肤目录", ver);

        // 皮肤: 先把 npc_skins 目录（以及 Config.skins.extraDirs, 默认含 MHR 的皮肤目录）
        // 扫一遍注册好 —— 后面创建 NPC 要按 skinId 去注册表里取, 取不到就创建不出来
        skins::refresh();
        if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 2/6 皮肤就绪, 开始创建 NPC/实体载体");

        // 创建 NPC 传送点（HologramLib IPlayerNpc + 常显悬浮字 + 皮肤 blob 恢复）
        NpcTeleport::getInstance().init();
        if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 3/6 载体就绪, 注册 ghost 交互监听");

        // Ghost 交互多播监听（NPC 域: 右键 NPC 触发传送）
        mGhostToken = hlibabi::lib()->addGhostInteractListener(
            [](hologramlib::GhostInteractEvent const& ev) {
                // 1=右键交互 2=左键攻击 4=交互更新（某些客户端蹲下右键发的是 4）;
                // 是否触发由点位开关与编辑工具决定, 都在 NpcTeleport 内判断
                if (ev.action != 1 && ev.action != 2 && ev.action != 4) return;
                // 两种载体（假玩家NPC / 虚假实体）走同一个入口, 内部自己按 id 路由
                NpcTeleport::getInstance().onInteract(ev.domain, ev.playerName, ev.id, ev.action);
            }
        );
        if (mGhostToken == 0) {
            getSelf().getLogger().warn("Ghost 交互多播监听注册失败, NPC 传送交互不可用");
        }
        if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 4/6 交互监听就绪, 注册指令");
    } else {
        getSelf().getLogger().warn(
            "HologramLib 未加载或版本不符(需要 >= 0x011901), NPC传送点/悬浮字/皮肤功能已禁用; 其余功能不受影响"
        );
    }

    // 指令注册单独兜一层: 命令注册表没就绪 / 版本不匹配都会在这里出访问冲突,
    // 不该让整个插件跟着停用 —— 记下条数, 等服务器 tick 起来后再重试几次
    try {
        mRegisteredCommands = registerCommands();
    } catch (...) {
        mRegisteredCommands = 0;
    }
    if (mRegisteredCommands == 0) {
        mCommandRetryLeft = 10;   // 每秒重试一次, 最多 10 次
        getSelf().getLogger().warn("[启用] 指令注册未成功, 稍后自动重试（期间传送功能照常, 只是指令暂时不可用）");
    }

    // tick 驱动: 随机传送扫描 + TPA 超时清理 + 召集超时
    mTickListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::ServerLevelTickEvent>(
        [this](ll::event::ServerLevelTickEvent const&) {
            static bool sFirstTick = true; // 首次触发日志: 验证事件 ID 补丁生效
            if (sFirstTick) {
                sFirstTick = false;
                getSelf().getLogger().info("tick 事件已触发（事件 ID 对齐补丁生效）");
            }
            mTicks++;
            // 兜一层异常（工程是 /EHa, 连 SEH 一起兜）: tick 是每个 tick 都跑的热路径,
            // 这里漏出去一个异常就是整个服务器进程退出（踩过一次: 延迟加载解析失败抛 0xC06D007E）
            try {
                RandomTeleport::getInstance().tick();
                PoolWarmer::getInstance().tick();   // 预落点后台预热（自带让路与限速）
                NpcTeleport::getInstance().tick();   // 虚假实体"逐客户端看向自己"
                TpaRally::getInstance().tick();
                tpGuardTick();   // 记录各玩家维度变化（跨维度切换中禁止传送, 防幽灵状态刷物）
                if (mCommandRetryLeft > 0) retryRegisterCommands();   // 启用时没注册上指令 → 每秒补一次
                DataStore::getInstance().tick();   // 到期把脏数据文件合并落盘（每 3 秒最多一次）
            } catch (std::exception const& e) {
                if (mTicks % 100 == 1) getSelf().getLogger().error("[tick] 抛出异常, 本 tick 跳过: {}", e.what());
            } catch (...) {
                if (mTicks % 100 == 1) getSelf().getLogger().error("[tick] 抛出未知异常（含访问冲突）, 本 tick 跳过");
            }
        }
    );
    if (!mTickListener) {
        getSelf().getLogger().error("tick 监听器注册失败! 随机传送/TPA 超时清理将无法工作");
    }

    if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 5/6 指令与 tick 监听就绪, 注册 PAPI 与存档索引");

    // BDS 内部（MCNAPI）符号: 26.60 起 LeviLamina.lib 不再导出它们, 改运行期解析。
    // 这里提前解析一次, 失败也只是"常加载区域不可用"(降级), 所以只打日志不阻断启用。
    bdssym::init();
    getSelf().getLogger().info("[RTP] {}", bdssym::statusText());

    // RTP 存档直读: 后台线程建轻量索引（只读 footer + index block, 毫秒级; 大存档也不卡开服）
    ArchiveScanner::getInstance().startAsync();

    // 预落点池: 后台线程按世界种子用 cubiomes 补齐预落点，之后进入"静默补货"模式。
    // 只补缺口 —— 已落盘的点直接复用; 就绪前随机传送走原有四级数据源。
    startLandingPoolService();

    // 预热: 把池里的"待生成"点逐个在后台生成出来（限速 + 有玩家传送时让路，见 PoolWarmer.h）
    PoolWarmer::getInstance().start();

    // PAPI 占位符: 走 MeowPAPI 的 C ABI 注册（不链接它的静态库）
    papi::registerAll();
    getSelf().getLogger().info("PAPI: {}", papi::statusText());

    if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 6/6 PAPI 就绪: {}", papi::statusText());
    getSelf().getLogger().info("Mtps C++ 版已启用（随机传送四级数据源: 内存/落点表/存档直读/区块视野生成）");
    mEnabled = true;
    return true;
}


// 指令注册（从 enableInner 拆出来单独兜异常）: 命令注册表此刻没就绪 / LL 版本不匹配时,
// 不该让整个插件停用 —— 失败就把条数留成 0, 由 tick 侧重试几次。
int Mtps::registerCommands() {
    using Perm = CommandPermissionLevel;
    if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 4.1/6 取 CommandRegistrar");
    auto& reg = CommandRegistrar::getInstance(false);
    if (Config::getInstance().debug()) getSelf().getLogger().info("[启用] 4.2/6 CommandRegistrar 就绪, 开始逐条注册指令");
    auto& cfg = Config::getInstance();

    // 打清楚"到底读的哪份配置、从哪个工作目录读的": 面板/启动器改过工作目录时, 读到的
    // 就不是你在编辑的那份 Config.json, 症状正是"指令名全是空 / 改了没反应"
    {
        std::error_code ec;
        getSelf().getLogger().info("[指令] 工作目录={}, 配置={}（存在={}）",
                                   std::filesystem::current_path(ec).string(),
                                   Config::configPath().string(),
                                   std::filesystem::exists(Config::configPath()) ? "是" : "否");
        for (char const* k : {"menu", "warp", "private", "reload"}) {
            getSelf().getLogger().info("[指令] commands.{} = [{}]", k, cfg.getCommand(k));
        }
    }

    // 指令名会直接进命令解析器, 所以这里自己先校验一遍字符集; 不合法就跳过并告警
    auto cmdName = [this, &cfg](char const* key) -> std::string {
        std::string const n = cfg.getCommand(key);
        if (n.empty()) return {};
        bool ok = (std::isalpha((unsigned char)n[0]) != 0) || n[0] == '_';
        for (char c : n) {
            if (std::isalnum((unsigned char)c) == 0 && c != '_') { ok = false; break; }
        }
        if (!ok) {
            getSelf().getLogger().warn("commands.{} 的指令名 \"{}\" 不合法（只能用字母/数字/下划线）, 已跳过", key, n);
            return {};
        }
        // 长度提醒只针对"用户自己起的名字": JS 版那套默认名（mywarp/pubwarp/tpadmin…）
        // 本来就超过 4 个字母, 每次开服刷 9 行告警没有意义
        if (n.size() > 4 && n != Config::defaultConfig()["commands"].value(key, std::string{})) {
            getSelf().getLogger().warn("指令 /{} (commands.{}) 超过 4 个字母, 建议改短", n, key);
        }
        return n;
    };
    // desc 里的 {cmd} 会换成 "/实际指令名", 免得提示文案写死名字
    // 重名直接跳过并告警: 指令名现在是用户可编辑的, 两个功能挤在同一个名字上会互相抢重载
    std::set<std::string> usedNames;
    auto mkcmd = [&](char const* key, std::string desc, Perm perm) -> CommandHandle* {
        std::string const n = cmdName(key);
        if (n.empty()) return nullptr;
        if (!usedNames.insert(n).second) {
            getSelf().getLogger().warn("指令名 /{} 被多个 commands.* 同时使用, 已跳过 commands.{}", n, key);
            return nullptr;
        }
        if (auto p = desc.find("{cmd}"); p != std::string::npos) desc.replace(p, 5, "/" + n);

        // 同名指令已经存在 → 跳过。典型情况: 老服的 JS 版 Mtps 还在跑, 它的 /mtps /warp 等
        // 已经注册过了; 这时再往原版注册表里塞同名的会把访问冲突直接带出来（之前整个
        // "注册指令"步骤就是崩在这）。跳过 + 明确提示, 让用户决定停用哪一边。
        // 查重本身也兜住: 万一这步在某个版本上不可用, 不能连带把后面十几条指令全废了
        bool exists = false;
        {
            struct Probe { std::string name; bool* out; std::string* what; };
            Probe pr{n, &exists};
            std::string what;
            Probe       pr2{n, &exists, &what};
            unsigned long const code = probeGuard([](void* c) {
                auto* p2 = (Probe*)c;
                try {
                    if (auto registry = ll::service::getCommandRegistry(false); registry) {
                        *p2->out = (registry->findCommand(p2->name) != nullptr);
                    }
                } catch (std::exception const& e) {
                    if (p2->what) *p2->what = e.what();
                } catch (...) {
                    if (p2->what) *p2->what = "(非 std 异常)";
                }
            }, &pr2);
            if (code != 0 || !what.empty()) {
                getSelf().getLogger().warn("[指令] 查询 /{} 时出错（{}{}{}）, 按未占用继续", n,
                                           probeCodeText(code),
                                           what.empty() ? "" : "; 异常文本: ", what);
            }
        }
        if (exists) {
            getSelf().getLogger().warn(
                "指令 /{} 已被占用（JS 版 Mtps 或其它插件注册过）, 本次跳过 commands.{};"
                " 想用 C++ 版的指令请先停用 JS 版", n, key);
            return nullptr;
        }

        getSelf().getLogger().info("[指令] 注册 /{} (commands.{}) ...", n, key);
        CommandHandle* h = nullptr;
        try {
            h = &reg.getOrCreateCommand(n, desc, perm);
        } catch (...) {
            getSelf().getLogger().error("[指令] /{} 注册时出错（多半是同名指令冲突）, 已跳过这条", n);
            return nullptr;
        }
        if (cfg.debug()) getSelf().getLogger().info("[指令] /{} 句柄就绪, 装配参数", n);
        return h;
    };
    int registered = 0;

    // 主菜单
    if (auto* cmd = mkcmd("menu", "传送系统主菜单（重载配置用 /mtps reload）", Perm::Any)) {
        registered++;
        // 逐段打点: 云上就是崩在这一条指令的"装配参数"里 —— 分开打点才能知道是
        // overload（建参数/注册枚举）、optional（把这些参数挂进这条指令）还是 execute（注册执行体）崩的。
        // 注意别为了探测而多调一次 overload: 那会给同一条指令挂两份参数集。
        // 这一整段（建参数集 → 挂到指令 → 注册执行体）就是云上崩掉的地方:
        // 前后各打一行, 崩了就说明是这段（Overload 是右值, 拆开写会多挂一份参数集, 不能拆）
        if (Config::getInstance().debug()) getSelf().getLogger().info("[指令] /mtps 开始装配参数");
        cmd->overload<ActionP>().optional("action").execute(
            [](CommandOrigin const& origin, CommandOutput& output, ActionP const& p) {
                // 子参数: 重载。JS 版的重载就挂在 /mtps 下面（不是独立指令）, 名字仍可在
                // Config.commands.reload 改（默认 reload, 旧配置里的 rld 会被自动换成它）
                auto toLower = [](std::string v) {
                    for (char& c : v) c = (char)std::tolower((unsigned char)c);
                    return v;
                };
                auto trim = [](std::string v) {
                    auto const notSpace = [](unsigned char c) { return !std::isspace(c); };
                    v.erase(v.begin(), std::find_if(v.begin(), v.end(), notSpace));
                    v.erase(std::find_if(v.rbegin(), v.rend(), notSpace).base(), v.end());
                    return v;
                };
                std::string const sub = toLower(trim(p.action));
                if (!sub.empty() && sub == toLower(trim(Config::getInstance().getCommand("reload")))) {
                    // 重载是管理动作: 玩家需要 OP（控制台不受限, 本来就只能管理员开）
                    if (auto* pl = playerOf(origin); pl && (int)pl->getCommandPermissionLevel() < 1) {
                        output.error("§c权限不足（需OP）");
                        return;
                    }
                    commandReload(output);
                    return;
                }
                auto* player = playerOf(origin);
                if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
                menu::openMainMenu(*player);
            });
    }
        if (Config::getInstance().debug()) getSelf().getLogger().info("[指令] /mtps 装配参数完成");

    // 传送点系统
    if (auto* cmd = mkcmd("warp", "传送点系统", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openWarpMenu(*player);
        });
    }
    // 我的传送点
    if (auto* cmd = mkcmd("private", "我的传送点（可用: {cmd} 编号 直达）", Perm::Any)) {
        registered++;
        cmd->overload<ActionP>().optional("action").execute(
            [](CommandOrigin const& origin, CommandOutput& output, ActionP const& p) {
                auto* player = playerOf(origin);
                if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
                menu::openPrivateWarpMenu(*player, p.action);
            });
    }
    // 玩家互传
    if (auto* cmd = mkcmd("tpa", "玩家互传", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openTpaSelectForm(*player);
        });
    }
    // 随机传送
    if (auto* cmd = mkcmd("random", "随机传送（可用: {cmd} 编号 直达预设）", Perm::Any)) {
        registered++;
        cmd->overload<ActionP>().optional("action").execute(
            [](CommandOrigin const& origin, CommandOutput& output, ActionP const& p) {
                auto* player = playerOf(origin);
                if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
                menu::openRandomTeleportMenu(*player, p.action);
            });
    }
    // 公共传送点
    if (auto* cmd = mkcmd("public", "公共传送点（可用: {cmd} 编号 直达）", Perm::Any)) {
        registered++;
        cmd->overload<ActionP>().optional("action").execute(
            [](CommandOrigin const& origin, CommandOutput& output, ActionP const& p) {
                auto* player = playerOf(origin);
                if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
                menu::openPublicWarpQuickList(*player, p.action);
            });
    }
    // 免申请传送点
    if (auto* cmd = mkcmd("noapproval", "免申请传送点（可用: {cmd} 编号 直达）", Perm::Any)) {
        registered++;
        cmd->overload<ActionP>().optional("action").execute(
            [](CommandOrigin const& origin, CommandOutput& output, ActionP const& p) {
                auto* player = playerOf(origin);
                if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
                menu::openNoApprovalWarpsList(*player, p.action);
            });
    }

    // 发起召集（已在召集中的发起者再执行 = 取消）
    if (auto* cmd = mkcmd("rally", "发起/取消召集传送", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::startRally(*player);
        });
    }
    // 请求管理
    if (auto* cmd = mkcmd("requests", "请求管理", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openRequestManageForm(*player);
        });
    }
    // 个人设置
    if (auto* cmd = mkcmd("settings", "个人设置", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openPersonalSettingsForm(*player);
        });
    }
    // 黑名单管理
    if (auto* cmd = mkcmd("blacklist", "黑名单管理（名单里的玩家不能向我发起传送）", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openBlacklistForm(*player);
        });
    }
    // 同意 / 拒绝（同意也用于响应召集）
    if (auto* cmd = mkcmd("accept", "同意传送请求 / 加入召集", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::acceptTeleportRequest(*player);
        });
    }
    if (auto* cmd = mkcmd("refuse", "拒绝传送请求", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::refuseTeleportRequest(*player);
        });
    }
    // 重载配置与数据（控制台/后台也能执行）
    // 系统管理
    if (auto* cmd = mkcmd("admin", "Mtps 系统管理", Perm::GameDirectors)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openAdminSettingsMenu(*player);
        });
    }
    // NPC 传送点管理
    if (auto* cmd = mkcmd("blocktp", "NPC传送点管理", Perm::GameDirectors)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openBlockTpMenu(*player);
        });
    }
    // 玩家传送点浏览
    if (auto* cmd = mkcmd("browser", "玩家传送点浏览", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openPublicWarpBrowser(*player);
        });
    }
    // 跨服传送
    if (auto* cmd = mkcmd("crossserver", "跨服传送", Perm::Any)) {
        registered++;
        cmd->overload().execute([](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = playerOf(origin);
            if (!player) { output.error("§c此命令仅限玩家执行！"); return; }
            menu::openCrossServerList(*player);
        });
    }

    getSelf().getLogger().info("已注册 {} 个指令（名字来自 Config.commands, 留空即不注册）", registered);
    return registered;
}
// 指令注册的重试: 只在"一条都没注册上"时才重试（那种情况说明注册表本身还没就绪,
// 重试是安全的）; 中途崩的说明已经部分注册过, 再注册会重复加重载, 就不折腾了。
void Mtps::retryRegisterCommands() {
    if ((mTicks % 20) != 0) return;   // 每秒一次
    mCommandRetryLeft--;
    int n = 0;
    try {
        n = registerCommands();
    } catch (...) {
        n = 0;
    }
    if (n > 0) {
        mRegisteredCommands = n;
        mCommandRetryLeft   = 0;
        getSelf().getLogger().info("[启用] 指令注册补上了: {} 条", n);
    } else if (mCommandRetryLeft <= 0) {
        getSelf().getLogger().error("[启用] 指令注册始终失败（引擎命令注册表不可用或 LeviLamina 版本不匹配）;"
                                    " 传送等功能不受影响, 但 /命令 用不了");
    }
}

bool Mtps::disable() {
    // 移除 ghost 多播监听（HologramLib 未加载时库侧本就没有监听, 直接清 token）
    if (mGhostToken != 0) {
        if (auto* hlib = hlibabi::lib()) hlib->removeGhostInteractListener(mGhostToken);
        mGhostToken = 0;
    }
    if (mTickListener) {
        ll::event::EventBus::getInstance().removeListener(mTickListener);
        mTickListener = nullptr;
    }
    // 关服兜底: 悬停中的随机传送玩家送回原点（防止高空位置被存档）
    RandomTeleport::getInstance().stopAll();
    // 预落点池: 停后台补齐线程（必须在 stopAll 之后 —— 先停 RTP 查询再收池，避免并发读写）
    stopLandingPoolService();
    PoolWarmer::getInstance().stop();   // 撤回预热占用的常加载区域
    // 存档直读索引: 停后台线程 + 关闭文件句柄（必须在 stopAll 之后, 先停 RTP 查询再销毁 reader）
    ArchiveScanner::getInstance().shutdown();
    DataStore::getInstance().saveAll();
    // PAPI 反注册: ABI 提供了 UnregisterByPlugin, 卸载前摘掉回调, 避免指向已卸载的代码
    papi::unregisterAll();
    mEnabled = false;
    return true;
}

} // namespace mtps

LL_REGISTER_MOD(mtps::Mtps, mtps::Mtps::getInstance());
