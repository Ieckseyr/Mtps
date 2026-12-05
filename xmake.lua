add_rules("mode.debug", "mode.release")

local function find_local_repo()
    local candidates = {
        -- 服务器根目录的离线仓库（26.60 SDK，预构建 levilamina 26.60.0）
        path.join(os.projectdir(), "..", "..", ".llsdk", "liteldev-repo"),
        path.join(os.projectdir(), ".xmake", os.host(), os.arch(), "repositories", "liteldev-repo"),
        path.join(os.projectdir(), "..", "MeowMenu", ".xmake", os.host(), os.arch(), "repositories", "liteldev-repo"),
        path.join(os.projectdir(), "..", "MeowPAPI", ".xmake", os.host(), os.arch(), "repositories", "liteldev-repo"),
        path.join(os.projectdir(), "..", "MeowSidebar", ".xmake", os.host(), os.arch(), "repositories", "liteldev-repo"),
    }
    for _, p in ipairs(candidates) do
        if os.exists(path.join(p, "packages", "l", "levilamina", "versions", "26_60_0.lua")) then return p end
    end
    return nil
end
local local_repo = find_local_repo()
if local_repo then
    add_repositories("liteldev-repo " .. local_repo)
else
    add_repositories("liteldev-repo https://github.com/LiteLDev/xmake-repo.git")
end

if is_config("target_type", "server") then
    add_requires("levilamina 26.60.0", {configs = {target_type = "server"}})
else
    add_requires("levilamina 26.60.0", {configs = {target_type = "client"}})
end

add_requires("levibuildscript")
add_requires("zlib")
add_requires("zstd")

-- 26.60 的 LeviLamina SDK 头里带 dllimport 的模板定义，MSVC 会报 C2491；
-- 与 LeviLamina 本体一致改用 clang-cl（缓存里的依赖包也是这套工具链）
if is_plat("windows") then
    set_toolchains("clang-cl")
end

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

target("Mtps")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker")
    add_cxflags("/EHa", "/utf-8", "/W4", "/Zm2000", "/wd4100", "/wd4244", "/wd4267", "/wd4189", "/wd4996", {force = true})
    add_defines("NOMINMAX", "UNICODE", "_AMD64_", "LL_MEMORY_OPERATORS")
    add_packages("levilamina", "zlib", "zstd")
    set_kind("shared")
    set_languages("c++23")
    set_symbols("debug")

    -- HologramLib 为运行期软依赖（HlibAbi 动态解析）: 只用内嵌的公开头 src/hologramlib/HologramLib.h,
    -- 不再链接 HologramLib.lib, Mtps.dll 不导入 HologramLib.dll
    -- version.lib: BDS 版本检测的 exe FileVersion 后备路径用（GetFileVersionInfoSize 等）
    add_syslinks("version")

    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_includedirs("src")

    -- cubiomes-bedrock：按种子推算群系与近似地表高度（预落点池用），与 ZXDash 底图同一个库，
    -- 保证"MTPS 判定的群系"和"地图上看到的底图"一致。
    -- BiomeSampler.cpp 是唯一引这些头的翻译单元，不得再引 MC/LL 头（enum Dimension 会重定义冲突）
    add_files(
        "third_party/cubiomes/generator.c",
        "third_party/cubiomes/biomenoise.c",
        "third_party/cubiomes/noise.c",
        "third_party/cubiomes/layers.c",
        "third_party/cubiomes/biomes.c",
        "third_party/cubiomes/util.c",
        "third_party/cubiomes/mt.c")
    add_includedirs("third_party/cubiomes")

    if is_config("target_type", "server") then
        add_defines("LL_PLAT_S")
    else
        add_defines("LL_PLAT_C")
    end

    after_build(function (target)
        local output_dir = "$(projectdir)/bin/Mtps/"
        os.mkdir(output_dir)
        os.cp(target:targetfile(), output_dir)
        local pdb_file = path.join(path.directory(target:targetfile()), "Mtps.pdb")
        if os.exists(pdb_file) then
            os.cp(pdb_file, output_dir)
        end
        os.cp(target:targetfile(), "$(projectdir)/")
        if os.exists(pdb_file) then
            os.cp(pdb_file, "$(projectdir)/")
        end
    end)
