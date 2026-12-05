// LiteReaderTest.cpp - 离线自检: 轻量点查（openLite）与全量索引（open）结果必须一致
//
// 只用 BedrockLevelReader 本身（不引 MC/LL 头），可以直接用 clang-cl 编译成独立 exe。
// 用法: lite_reader_test.exe <db目录>
#include "BedrockLevelReader.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <db dir>\n", argv[0]);
        return 2;
    }
    std::unordered_set<std::string> danger = {"lava", "flowing_lava", "cactus", "fire", "magma"};

    // ① 全量索引（基准）
    BedrockLevelReader full(argv[1]);
    auto const t0 = std::chrono::steady_clock::now();
    bool const okFull = full.open();
    auto const msFull = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
    std::printf("[full] open=%d %lldms index=%zu %s\n", (int)okFull, (long long)msFull,
                full.indexSize(), full.diagInfo().c_str());
    if (!okFull) return 1;

    // ② 轻量索引
    BedrockLevelReader lite(argv[1]);
    auto const t1 = std::chrono::steady_clock::now();
    bool const okLite = lite.openLite();
    auto const msLite = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t1).count();
    std::printf("[lite] open=%d %lldms %s\n", (int)okLite, (long long)msLite, lite.diagInfo().c_str());
    if (!okLite) return 1;

    // ③ 抽样对比: 同一批 chunk 的表面数据
    std::mt19937_64 rng(12345);
    int checked = 0, same = 0, liteHasMore = 0, liteHasLess = 0;
    for (int i = 0; i < 40; i++) {
        int cx = 0, cz = 0;
        if (!lite.sampleChunk(0, rng(), cx, cz)) continue;
        // 附近再取几块（有数据的概率更高）
        for (int d = 0; d < 4; d++) {
            int const tx = cx + (int)(rng() % 5) - 2;
            int const tz = cz + (int)(rng() % 5) - 2;
            auto const a = full.scanChunkSurface(tx, tz, 0);
            auto const b = lite.scanChunkSurface(tx, tz, 0);
            int diffA = 0, diffB = 0;
            bool mismatch = false;
            for (int c = 0; c < 256; c++) {
                if (a.height[c] != INT16_MIN) diffA++;
                if (b.height[c] != INT16_MIN) diffB++;
                if (a.height[c] != b.height[c] || a.block[c] != b.block[c]
                    || a.waterDepth[c] != b.waterDepth[c]) {
                    mismatch = true;
                }
            }
            checked++;
            if (!mismatch) same++;
            else if (diffB > diffA) liteHasMore++;
            else liteHasLess++;
            if (mismatch && checked <= 5) {
                std::printf("[diff] chunk(%d,%d) full列=%d lite列=%d\n", tx, tz, diffA, diffB);
                for (int c = 0, shown = 0; c < 256 && shown < 3; c++) {
                    if (a.height[c] != b.height[c] || a.block[c] != b.block[c]) {
                        std::printf("   col(%d,%d) full=%s@%d depth=%d | lite=%s@%d depth=%d\n",
                                    c / 16, c % 16, a.block[c].c_str(), (int)a.height[c],
                                    (int)a.waterDepth[c], b.block[c].c_str(), (int)b.height[c],
                                    (int)b.waterDepth[c]);
                        shown++;
                    }
                }
            }
        }
    }
    std::printf("[compare] 检查 %d 块: 一致 %d, 不一致 full多列 %d / lite多列 %d\n",
                checked, same, liteHasLess, liteHasMore);

    // ④ 落点计算对比: 用全量索引的 buildLandings（限 2000 块）与 lite 单点算
    auto const t2 = std::chrono::steady_clock::now();
    bool const built = full.buildLandings({"lava", "flowing_lava", "cactus", "fire", "magma"},
                                          nullptr, 2000);
    auto const msBuild = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t2).count();
    std::printf("[full] buildLandings=%d %lldms 条目=%zu\n", (int)built, (long long)msBuild,
                full.landingCount());

    int cmp = 0, cmpSame = 0;
    auto const& table = full.landings(0);
    for (size_t i = 0; i < table.size() && cmp < 200; i += (table.size() / 200) + 1) {
        auto const& want = table[i];
        BedrockLevelReader::Landing got{};
        auto const  t3  = std::chrono::steady_clock::now();
        bool const  ok  = lite.landingForChunk(want.cx, want.cz, 0, danger, got);
        long long const us = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - t3).count();
        cmp++;
        bool eq = ok && got.state == want.state && (want.state != BedrockLevelReader::LAND_SAFE
                                                    || (got.y == want.y && got.lx == want.lx
                                                        && got.lz == want.lz));
        if (eq) cmpSame++;
        else if (cmp <= 5) {
            std::printf("[landing-diff] chunk(%d,%d) full state=%d y=%d (%d,%d) | lite ok=%d state=%d "
                        "y=%d (%d,%d) %lldus\n",
                        want.cx, want.cz, (int)want.state, want.y, want.lx, want.lz, (int)ok,
                        (int)got.state, got.y, got.lx, got.lz, us);
        }
        if (cmp <= 3) std::printf("[landing-time] chunk(%d,%d) 单点耗时 %lldus\n", want.cx, want.cz, us);
    }
    std::printf("[landing-compare] 对比 %d 块: 一致 %d\n", cmp, cmpSame);
    return (same == checked && cmpSame == cmp) ? 0 : 1;
}
