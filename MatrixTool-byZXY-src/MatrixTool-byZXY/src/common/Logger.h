// 三层日志系统（单线程 UI 模型；所有公开接口不向外抛异常，磁盘失败静默降级为内存环）。
//
// 三层职责（NOTE：不要混层）：
//   第 1 层 full.log   ：后台完整日志。内存环形缓冲（最近 2000 条）+ 每 500ms 批量落盘；
//                        每帧只写内存环（TRACE 级 isProcessAlive 证据），禁止每帧刷盘。
//                        格式：[HH:mm:ss.fff][级别][来源模块] 内容，级别 TRACE/INFO/WARN/ERROR。
//   第 2 层 actions.log：只记用户动作（按钮/菜单/热键/Tab/组切换），带自增事件 ID。
//                        格式：[HH:mm:ss.fff][#事件ID][动作名][参数摘要] → 成功/失败: 结果 [耗时ms]。
//   第 3 层 errors/    ：每次“新错误”生成一份快照：错误原文 + 关联事件 ID + 归因/证据/建议 +
//                        完整日志 [T-1000ms, T] 切片（+1s 后置切片本轮 TODO 未实现）。
//                        去重：同一 errorKey 持续存在只抓一次；错误恢复后（markErrorRecovered）可再抓。
//
// 落盘位置（用户已定）：<EXE 所在目录>/logs/  —— full.log、actions.log、errors/快照_*.log。
//   每次落盘/建快照前都会 ensureDirectories()（SHCreateDirectoryExW + 回退递归创建），
//   绝不会因为 logs / logs/errors 目录不存在而写失败。
//
// 体积控制：
//   * full.log 单文件上限约 5MB；单次运行内滚动保留最近 5 份（full.log + full.log.1..4）。
//   * 每次启动（initialize 首次调用）**只重置第 1 层**：删除上次运行的 full.log 及
//     full.log.<数字> 滚动备份，本次运行的 full.log 从空白开始；
//     actions.log 与 errors/ 快照跨启动保留（用户已定：事件日志、错误日志不管）。
//   * errors 快照超过 200 份时删除最旧的。
//   * actions.log 体积小，长留（不滚动）。
//
// 自动修复的安全边界（见 ErrorAnalyzer）：本模块只负责写日志 / 快照 / 导出，
// 绝不触碰目标进程内存、不注入、不改矩阵/地址。
#pragma once

#include "common/WinCommon.h"

#include <cstdint>
#include <string>
#include <vector>

namespace logging {

enum class Level { Trace = 0, Info = 1, Warn = 2, Error = 3 };
const wchar_t* LevelName(Level level);

// 单次 MemoryReader::isProcessAlive() 的原始证据（“判死那一刻”用于区分三种根因）：
//   ① GetExitCodeProcess 失败被当退出：handleValid=1, ok=0, lastError=5（或其它非 0）
//   ② 进程句柄被提前关闭/置空      ：handleValid=0 / handleValue=0
//   ③ 上层逻辑覆盖了正确结果        ：ok=1, exitCode=259(STILL_ACTIVE) 却仍被上层判死
struct AliveEvidence {
    uint64_t handleValue = 0;   // 进程句柄值（0x%p 等价，十六进制整数保存）
    uint32_t pid = 0;
    bool handleValid = false;   // process_ != nullptr
    bool apiCalled = false;     // 是否调用了 GetExitCodeProcess
    bool ok = false;            // GetExitCodeProcess 返回的 BOOL
    uint32_t exitCode = 0;      // ec（仅 ok=1 时有效；原始值总会保留）
    uint32_t lastError = 0;     // GetExitCodeProcess 之后立即读取的 GetLastError()
    bool alive = false;         // 本次判定结果（ok && exitCode == STILL_ACTIVE）
    bool hasPrevious = false;
    bool previousAlive = false;
    bool transitioned = false;  // 状态跳变（alive true↔false）
    uint64_t tickMs = 0;        // GetTickCount64()
};

// 一行 key=value 文本，写入 full 日志与错误快照的“判定时刻证据”。
std::wstring DescribeAliveEvidence(const AliveEvidence& ev);

// full 日志环里的一条记录。
struct FullEntry {
    uint64_t seq = 0;
    uint64_t tickMs = 0;
    Level level = Level::Info;
    std::wstring source;
    std::wstring message;
    std::wstring line; // 已格式化：[HH:mm:ss.fff][INFO][SRC] message
};

// 错误快照请求（由 AppController / MemoryReader 组装；归因来自 ErrorAnalyzer）。
struct ErrorSnapshotRequest {
    std::wstring errorKey;          // 去重键（空则用 errorText）
    std::wstring errorText;         // 错误原文
    std::wstring trigger;           // 触发位置（函数/分支）
    std::wstring diagnosisTitle;    // 归因结论（未知错误时为“未知错误（暂无匹配规则）”）
    std::wstring diagnosisEvidence; // 归因依据的证据
    std::wstring suggestion;        // 解决建议
    std::wstring autoFixNote;       // 自动修复动作结果（可空）
    std::wstring extraEvidence;     // 附加证据块（alive evidence / config path 等）
};

class Logger {
public:
    static Logger& instance();

    // 解析 <EXE 目录>/logs 与 logs/errors，并递归创建目录。幂等；失败不抛异常（写 error）。
    bool initialize(std::wstring* error = nullptr);
    bool ensureDirectories(std::wstring* error = nullptr);
    // 退出前最后一次 flush（幂等）。
    void shutdown();

    // ---- 第 1 层 full ----
    // 每次调用只写内存环 + 追加到待落盘缓冲；不会同步刷盘。磁盘出错静默降级。
    void log(Level level, const wchar_t* source, const std::wstring& message);
    void trace(const wchar_t* source, const std::wstring& message) { log(Level::Trace, source, message); }
    void info(const wchar_t* source, const std::wstring& message) { log(Level::Info, source, message); }
    void warn(const wchar_t* source, const std::wstring& message) { log(Level::Warn, source, message); }
    void error(const wchar_t* source, const std::wstring& message) { log(Level::Error, source, message); }

    // 由 500ms 定时器调用：距上次落盘 ≥500ms 且有待写内容时才真正写盘（批量）。
    void tick();
    // 强制立即落盘（错误快照前、存活状态跳变、退出时调用；不要每帧调用）。
    void flush();

    // 最近 [now - windowMs, now] 的完整日志切片（按时间顺序；按 tickMs 过滤）。
    std::vector<FullEntry> sliceLastMs(uint64_t windowMs) const;
    std::vector<FullEntry> recentEntries(size_t maxCount) const;
    size_t ringSize() const { return ring_.size(); }

    // ---- 第 2 层 actions ----
    uint64_t beginAction(const std::wstring& actionName, const std::wstring& params = L"");
    void endAction(uint64_t eventId, bool success, const std::wstring& resultSummary);
    // 立即记录一条已完成动作（用于简单切换/点击/热键）；返回事件 ID。
    uint64_t logAction(const std::wstring& actionName, const std::wstring& params, bool success,
                       const std::wstring& resultSummary, uint64_t elapsedMs = 0);
    // 当前尚未结束的动作 ID（栈顶；没有返回 0）；用于把错误关联到“当时正在执行的动作”。
    uint64_t currentActionId() const;
    std::wstring lastActionSummary() const; // 最近一次开始/结束的动作摘要（含 #ID）
    uint64_t lastActionId() const { return lastActionId_; }

    // ---- 第 3 层 errors ----
    // 同一 errorKey 持续存在只写一次快照；返回 true 表示新建了快照。
    bool recordErrorSnapshot(const ErrorSnapshotRequest& req, std::wstring* pathOut = nullptr);
    // 清除去重标记：错误恢复后允许同一 errorKey 下次再抓快照。errorKey 为空表示清除任意当前键。
    void markErrorRecovered(const std::wstring& errorKey = L"");
    std::wstring activeErrorKey() const { return activeErrorKey_; }
    const std::wstring& logDir() const { return logDir_; }
    std::wstring errorsDir() const { return errorsDir_; }

    // ---- 导出 ----
    // 把 full.log*、actions.log、errors/*.log 与“导出说明.txt”打成 ZIP（store 不压缩，自写最小 ZIP），
    // 方便反馈排查。目标目录不存在会自动创建。不抛异常。
    bool exportLogsZip(const std::wstring& zipPath, std::wstring& error);

    // 供 LogViewerDialog 使用的工具：错误快照文件列表（按文件名倒序=最新在前），完整路径。
    std::vector<std::wstring> listErrorSnapshots() const;

private:
    Logger() = default;
    ~Logger() = default;
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    struct PendingAction {
        uint64_t id = 0;
        std::wstring name;
        std::wstring params;
        uint64_t startTick = 0;
    };

    void ensurePathsResolved();
    // 启动重置：仅删除 full.log 与 full.log.<纯数字> 滚动备份；不碰 actions.log 与 errors/。
    void resetFullLogForNewRun();
    void appendFullLockedUtf8(const std::wstring& line);
    void flushInternal();
    bool rotateFullLogIfNeeded(size_t incomingBytes);
    bool appendToFile(const std::wstring& path, const std::string& bytes, bool addBomIfNew, std::wstring* error);
    std::wstring nextSnapshotFileName() const;
    void cleanupOldSnapshots();

    bool pathsResolved_ = false;
    bool initialized_ = false;
    std::wstring exeDir_;
    std::wstring logDir_;
    std::wstring errorsDir_;

    // full 层
    std::vector<FullEntry> ring_;
    uint64_t nextSeq_ = 1;
    std::string pendingFullUtf8_;   // 待批量落盘的 UTF-8 文本（含 \r\n）
    size_t pendingLines_ = 0;
    uint64_t lastFlushTick_ = 0;
    bool diskDegraded_ = false;     // 磁盘失败后的静默降级标记（仅提示用，不写日志以免递归）
    bool fullLogReset_ = false;     // 本次进程是否已执行启动重置（initialize 幂等：只清一次）

    // actions 层
    uint64_t nextActionId_ = 1;
    uint64_t lastActionId_ = 0;
    std::wstring lastActionSummary_;
    std::vector<PendingAction> pendingActions_; // 栈：支持嵌套（如“选择进程”动作内再点选择器按钮）

    // errors 层
    std::wstring activeErrorKey_;
    uint64_t snapshotCollision_ = 0;
};

// RAII 动作计时器：构造 beginAction，析构时若未手动 ok()/fail() 则按“完成(成功)”结束。
// 用法：logging::ActionScope act(L"点击[显示覆盖层]"); ... act.ok(L"已显示") / act.fail(error);
class ActionScope {
public:
    explicit ActionScope(const std::wstring& actionName, const std::wstring& params = L"");
    ~ActionScope();
    ActionScope(const ActionScope&) = delete;
    ActionScope& operator=(const ActionScope&) = delete;

    uint64_t id() const { return id_; }
    void ok(const std::wstring& resultSummary = L"完成");
    void fail(const std::wstring& resultSummary);

private:
    void finishInternal(bool success, const std::wstring& summary);
    uint64_t id_ = 0;
    bool finished_ = false;
};

} // namespace logging
