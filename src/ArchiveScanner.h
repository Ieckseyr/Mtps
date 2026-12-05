#pragma once
// ArchiveScanner: RTP 存档直读的后台封装（.ldb 索引 → 落点预计算, 都在后台线程）。
// 就绪前 RTP 走原有同步路径, 所以预热期功能不受影响, 只是逐步变快。
// 只能查到"已生成且已落盘"的区块; 运行中未保存的由 RTP 的内存层覆盖。
#include "BedrockLevelReader.h"

#include <memory>
#include <mutex>
#include <atomic>
#include <string>
#include <thread>

namespace mtps {

class ArchiveScanner {
public:
    static ArchiveScanner& getInstance();

    // enable 时调用: 启动后台线程建索引 + 建落点表（幂等）
    void startAsync();
    // disable 时调用: 中断并停线程关 reader（关服时 RTP stopAll 后调用）
    void shutdown();

    // 索引是否已建立（open / openLite 完成且成功）
    bool ready() const { return mReady.load(std::memory_order_acquire); }
    // 落点预计算表是否已就绪（就绪后 RTP 查询零 IO）
    bool landingsReady() const;
    size_t landingCount() const;

    // ── 轻量模式（默认）──────────────────────────────────────────────────────
    // 只建"文件级"索引（每个 .ldb 读 footer + index block），不扫数据块。
    // 落点不再预计算成整表, 而是按需点算 —— 开服开销从"几分钟"降到"毫秒"。
    bool liteMode() const { return mLiteMode.load(std::memory_order_acquire); }

    // 随机抽一个"存档里确实存在"的 chunk（lite）。cost ≈ 读一个数据块。
    bool sampleChunkCoords(int dim, uint64_t seed, int& cx, int& cz);

    // 直接点算一个 chunk 的安全落点（lite；cost ≈ 读 1~2 个数据块）
    bool computeLanding(int cx, int cz, int dim, BedrockLevelReader::Landing& out);

    // 该 chunk 在存档里是否有数据（lite 点查, 带缓存）
    bool hasChunk(int cx, int cz, int dim);

    // 落点表是否覆盖了存档里的**全部** chunk（full 且没被 maxLandings 截断）。
    // false 时"表里查不到"不等于"存档里没有", 调用方不能再把 miss 当成 NoData。
    bool landingsComplete() const;

    // 该维度在存档里到底有没有数据（lite 用抽样回答; full 用表条数）
    bool dimHasData(int dim);

    // 查一个 chunk 的表面数据（256 列: 方块名/高度/水深）; 未就绪或无数据返回空结果
    BedrockLevelReader::ChunkSurface scanChunk(int cx, int cz, int dim);

    // 落点表查询（每 chunk 一次内存二分）; false = 该 chunk 不在表中（走同步兜底）
    bool lookupLanding(int cx, int cz, int dim, BedrockLevelReader::Landing& out);

    // 该维度表里的 chunk 数（0 = 存档里这一维度没生成过东西）
    size_t landingCountForDim(int dim) const;

    // 该维度落点表的快照（拷一份，免得调用方和 shutdown 的生命周期纠缠）
    std::vector<BedrockLevelReader::Landing> snapshotLandings(int dim);

    // 抽一个"半径内且已有安全落点"的已生成 chunk（零 IO, 拒绝采样）
    bool pickSafeLandingInRange(int originBX, int originBZ, int radiusBlocks, int dim,
                                uint64_t seed, BedrockLevelReader::Landing& out, int tries = 128);

    // 诊断信息（open 耗时/索引规模等, 日志用）
    std::string diagInfo() const;

private:
    ArchiveScanner() = default;
    ~ArchiveScanner() { shutdown(); }
    ArchiveScanner(ArchiveScanner const&)            = delete;
    ArchiveScanner& operator=(ArchiveScanner const&) = delete;

    // db 目录定位: server.properties level-name → worlds/<名>/db
    static std::string resolveDbPath();

    // 落点表缓存: 指纹相同（世界没变）就直接读缓存, 省掉整轮扫描 + 重算
    static std::string ldbFingerprint();          // db 目录下 .ldb 的名字+大小+mtime 的哈希
    static std::string cacheFilePath();           // Meowdata/Mtps/landings.cache
    bool               tryLoadLandingsCache(std::string const& dbPath);

    std::unique_ptr<BedrockLevelReader> mReader;
    std::unique_ptr<std::thread>        mOpenThread;
    std::mutex                          mMutex;   // shutdown 与后台线程互斥
    std::atomic<bool>                   mReady{false};
    std::atomic<bool>                   mStopping{false};
    std::atomic<bool>                   mLiteMode{false};
    // 每个维度"至少有一个 chunk"的探测结果（lite 模式没法用表条数回答）
    mutable std::atomic<int8_t>         mDimHasData[3]{{-1}, {-1}, {-1}};
};

} // namespace mtps
