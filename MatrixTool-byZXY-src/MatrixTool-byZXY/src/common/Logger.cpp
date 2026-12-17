#include "common/Logger.h"

#include "common/FileUtil.h"
#include "common/StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace logging {

namespace {

constexpr size_t kMaxRingEntries = 2000;            // 内存环：最近 ~2000 条
constexpr uint64_t kFlushIntervalMs = 500;          // 批量落盘间隔
constexpr size_t kMaxFullFileBytes = 5u * 1024u * 1024u; // full.log 单文件上限 ~5MB
constexpr int kFullBackups = 4;                     // full.log.1..4，总保留 5 份
constexpr size_t kMaxErrorSnapshots = 200;          // errors 目录最多保留 200 份
constexpr size_t kMaxPendingBytes = 8u * 1024u * 1024u; // 磁盘长期失败时的待写上限（超出静默丢弃最旧）

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

std::wstring FormatTimeMs(const SYSTEMTIME& st) {
    wchar_t buf[32] = {};
    swprintf_s(buf, L"[%02u:%02u:%02u.%03u]", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

std::wstring FormatDateTimeMs(const SYSTEMTIME& st) {
    wchar_t buf[48] = {};
    swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
               st.wSecond, st.wMilliseconds);
    return buf;
}

std::wstring FormatFileStamp(const SYSTEMTIME& st) {
    wchar_t buf[32] = {};
    swprintf_s(buf, L"%04u%02u%02u-%02u%02u%02u-%03u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds);
    return buf;
}

// ---- 最小 ZIP（store 不压缩）工具 ------------------------------------------------------------
void AppendU16(std::string& s, uint16_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void AppendU32(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
    s.push_back(static_cast<char>((v >> 16) & 0xFF));
    s.push_back(static_cast<char>((v >> 24) & 0xFF));
}

void DosTimeDate(const SYSTEMTIME& st, uint16_t& dosTime, uint16_t& dosDate) {
    const WORD year = (st.wYear < 1980) ? 1980 : st.wYear;
    dosTime = static_cast<uint16_t>((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
    dosDate = static_cast<uint16_t>(((year - 1980) << 9) | (st.wMonth << 5) | st.wDay);
}

uint32_t Crc32(const uint8_t* data, size_t size) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

struct ZipEntry {
    std::string name;          // ZIP 内相对路径（UTF-8）
    std::vector<uint8_t> data;
    uint32_t crc = 0;
    uint32_t offset = 0;
};

} // namespace

const wchar_t* LevelName(Level level) {
    switch (level) {
        case Level::Trace: return L"TRACE";
        case Level::Info: return L"INFO";
        case Level::Warn: return L"WARN";
        case Level::Error: return L"ERROR";
    }
    return L"INFO";
}

std::wstring DescribeAliveEvidence(const AliveEvidence& ev) {
    std::wstring s;
    s += L"handle=" + util::Hex(ev.handleValue);
    s += L" pid=" + std::to_wstring(ev.pid);
    s += L" handleValid=" + std::wstring(ev.handleValid ? L"1" : L"0");
    s += L" apiCalled=" + std::wstring(ev.apiCalled ? L"1" : L"0");
    s += L" ok=" + std::wstring(ev.ok ? L"1" : L"0");
    s += L" ec=" + std::to_wstring(ev.exitCode);
    s += L" lastErr=" + std::to_wstring(ev.lastError);
    if (ev.lastError != 0) s += L"(" + util::FormatWin32Error(ev.lastError) + L")";
    s += L" verdict=" + std::wstring(ev.alive ? L"alive" : L"dead");
    if (ev.hasPrevious) {
        s += L" prev=" + std::wstring(ev.previousAlive ? L"alive" : L"dead");
    }
    if (ev.transitioned) s += L" transition=1";
    return s;
}

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

void Logger::ensurePathsResolved() {
    if (pathsResolved_) return;
    wchar_t exePath[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir;
    if (n > 0 && n < MAX_PATH) dir = util::DirectoryOf(std::wstring(exePath, n));
    if (dir.empty()) dir = L".";
    exeDir_ = dir;
    logDir_ = JoinPath(exeDir_, L"logs");
    errorsDir_ = JoinPath(logDir_, L"errors");
    pathsResolved_ = true;
}

void Logger::resetFullLogForNewRun() {
    try {
        // 仅清理第 1 层：full.log 与 full.log.<纯数字>（滚动备份）。
        // actions.log、errors/ 快照及其它任何文件一律不动。
        const std::wstring pattern = JoinPath(logDir_, L"full.log*");
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            const std::wstring name = fd.cFileName;
            bool shouldDelete = (name == L"full.log");
            if (!shouldDelete) {
                // 只接受 full.log.<数字>：避免误删用户自己放的同前缀文件。
                static const std::wstring kPrefix = L"full.log.";
                if (name.size() > kPrefix.size() && name.compare(0, kPrefix.size(), kPrefix) == 0) {
                    bool allDigits = true;
                    for (size_t i = kPrefix.size(); i < name.size(); ++i) {
                        if (name[i] < L'0' || name[i] > L'9') {
                            allDigits = false;
                            break;
                        }
                    }
                    shouldDelete = allDigits;
                }
            }
            if (shouldDelete) DeleteFileW(JoinPath(logDir_, name).c_str());
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        // NOTE：删除失败（被占用/只读）时静默继续：后续 append 会直接追加到原 full.log，不影响启动。
    } catch (...) {
    }
}

bool Logger::initialize(std::wstring* error) {
    try {
        ensurePathsResolved();
        const bool ok = ensureDirectories(error);
        if (!fullLogReset_) {
            // 每次进程启动只清一次：full.log 从空白开始；initialize 会被 main 与 AppController 各调一次，
            // 由 fullLogReset_ 保证第二次不会误清本次运行已写入的内容。
            resetFullLogForNewRun();
            fullLogReset_ = true;
            log(Level::Info, L"LOG",
                L"本次启动已清理上次运行的 full.log（含 full.log.数字 滚动备份）；actions.log 与 errors/ 保留");
        }
        initialized_ = true;
        lastFlushTick_ = GetTickCount64();
        return ok;
    } catch (...) {
        if (error != nullptr) *error = L"日志系统初始化时发生内部错误";
        return false;
    }
}

bool Logger::ensureDirectories(std::wstring* error) {
    try {
        ensurePathsResolved();
        auto ensureOne = [](const std::wstring& dir, std::wstring& err) -> bool {
            if (dir.empty()) return true;
            DWORD attr = GetFileAttributesW(dir.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;
            // 递归创建：优先 SHCreateDirectoryExW；失败再用 std::filesystem 回退（util::EnsureDirectory）。
            const int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            attr = GetFileAttributesW(dir.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;
            std::wstring fsErr;
            if (util::EnsureDirectory(dir, fsErr)) return true;
            err = L"创建日志目录失败: " + dir + L"（SHCreateDirectoryExW: " +
                  util::FormatWin32Error(static_cast<DWORD>(rc)) + L"；" + fsErr + L"）";
            return false;
        };
        std::wstring err;
        if (!ensureOne(logDir_, err)) {
            if (error != nullptr) *error = err;
            return false;
        }
        if (!ensureOne(errorsDir_, err)) {
            if (error != nullptr) *error = err;
            return false;
        }
        return true;
    } catch (...) {
        if (error != nullptr) *error = L"创建日志目录时发生内部错误";
        return false;
    }
}

void Logger::shutdown() {
    try {
        flush();
    } catch (...) {
    }
}

void Logger::appendFullLockedUtf8(const std::wstring& line) {
    std::string utf8 = util::WideToUtf8(line);
    utf8 += "\r\n";
    // 磁盘长期失败时防止待写缓冲无限增长：溢出就静默丢弃旧缓冲（仅保留内存环），绝不崩溃/刷屏。
    if (pendingFullUtf8_.size() + utf8.size() > kMaxPendingBytes) {
        pendingFullUtf8_.clear();
        pendingLines_ = 0;
        diskDegraded_ = true;
    }
    pendingFullUtf8_ += utf8;
    ++pendingLines_;
}

void Logger::log(Level level, const wchar_t* source, const std::wstring& message) {
    try {
        ensurePathsResolved();
        SYSTEMTIME st{};
        GetLocalTime(&st);
        const std::wstring src = (source != nullptr) ? source : L"APP";
        FullEntry entry;
        entry.seq = nextSeq_++;
        entry.tickMs = GetTickCount64();
        entry.level = level;
        entry.source = src;
        entry.message = message;
        entry.line = FormatTimeMs(st) + L"[" + LevelName(level) + L"][" + src + L"] " + message;

        ring_.push_back(entry);
        if (ring_.size() > kMaxRingEntries) {
            ring_.erase(ring_.begin(), ring_.begin() + static_cast<std::ptrdiff_t>(ring_.size() - kMaxRingEntries));
        }
        appendFullLockedUtf8(entry.line);
    } catch (...) {
        // 日志自身出错绝不影响业务。
    }
}

void Logger::tick() {
    try {
        const uint64_t now = GetTickCount64();
        if (now - lastFlushTick_ < kFlushIntervalMs) return;
        lastFlushTick_ = now;
        if (!pendingFullUtf8_.empty()) flushInternal();
    } catch (...) {
    }
}

void Logger::flush() {
    try {
        lastFlushTick_ = GetTickCount64();
        if (!pendingFullUtf8_.empty()) flushInternal();
    } catch (...) {
    }
}

bool Logger::appendToFile(const std::wstring& path, const std::string& bytes, bool addBomIfNew, std::wstring* error) {
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error != nullptr) *error = util::FormatWin32Error(GetLastError());
        return false;
    }
    bool ok = true;
    if (addBomIfNew) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(file, &size) && size.QuadPart == 0) {
            const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
            DWORD written = 0;
            if (!WriteFile(file, bom, 3, &written, nullptr) || written != 3) ok = false;
        }
    }
    if (ok && !bytes.empty()) {
        DWORD written = 0;
        const DWORD len = static_cast<DWORD>(bytes.size());
        if (!WriteFile(file, bytes.data(), len, &written, nullptr) || written != len) ok = false;
    }
    if (!ok && error != nullptr) *error = util::FormatWin32Error(GetLastError());
    CloseHandle(file);
    return ok;
}

bool Logger::rotateFullLogIfNeeded(size_t incomingBytes) {
    const std::wstring path = JoinPath(logDir_, L"full.log");
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return true; // 尚无文件
    LARGE_INTEGER size{};
    size.HighPart = static_cast<LONG>(fad.nFileSizeHigh);
    size.LowPart = fad.nFileSizeLow;
    if (static_cast<uint64_t>(size.QuadPart) + incomingBytes <= kMaxFullFileBytes) return true;

    auto backupName = [this](int index) { return JoinPath(logDir_, L"full.log." + std::to_wstring(index)); };
    // 滚动保留最近 5 份：full.log + full.log.1..4（.4 最旧，先删）。
    DeleteFileW(backupName(kFullBackups).c_str());
    for (int i = kFullBackups - 1; i >= 1; --i) {
        MoveFileExW(backupName(i).c_str(), backupName(i + 1).c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    MoveFileExW(path.c_str(), backupName(1).c_str(), MOVEFILE_REPLACE_EXISTING);
    // NOTE：即使滚动重命名因权限失败也不在这里重试/报错；继续追加（最多略微超出 5MB），静默降级。
    return true;
}

void Logger::flushInternal() {
    if (pendingFullUtf8_.empty()) return;
    std::wstring dirErr;
    if (!ensureDirectories(&dirErr)) return; // 保持待写缓冲，下次 tick 再试
    if (!rotateFullLogIfNeeded(pendingFullUtf8_.size())) return;
    std::wstring writeErr;
    if (!appendToFile(JoinPath(logDir_, L"full.log"), pendingFullUtf8_, true, &writeErr)) {
        diskDegraded_ = true; // 保留待写缓冲（有上限），下次 tick 重试；不往日志里写错误，避免递归
        return;
    }
    diskDegraded_ = false;
    pendingFullUtf8_.clear();
    pendingLines_ = 0;
}

std::vector<FullEntry> Logger::sliceLastMs(uint64_t windowMs) const {
    std::vector<FullEntry> out;
    try {
        if (ring_.empty()) return out;
        const uint64_t now = GetTickCount64();
        const uint64_t since = (now > windowMs) ? (now - windowMs) : 0;
        for (const FullEntry& e : ring_) {
            if (e.tickMs >= since) out.push_back(e);
        }
    } catch (...) {
    }
    return out;
}

std::vector<FullEntry> Logger::recentEntries(size_t maxCount) const {
    std::vector<FullEntry> out;
    try {
        const size_t start = ring_.size() > maxCount ? ring_.size() - maxCount : 0;
        for (size_t i = start; i < ring_.size(); ++i) out.push_back(ring_[i]);
    } catch (...) {
    }
    return out;
}

// ---- actions ---------------------------------------------------------------------------------

uint64_t Logger::beginAction(const std::wstring& actionName, const std::wstring& params) {
    try {
        ensurePathsResolved();
        PendingAction pa;
        pa.id = nextActionId_++;
        pa.name = actionName;
        pa.params = params;
        pa.startTick = GetTickCount64();
        pendingActions_.push_back(pa);
        lastActionId_ = pa.id;
        lastActionSummary_ = L"#" + std::to_wstring(pa.id) + L" " + actionName +
                             (params.empty() ? L"" : L"（参数: " + params + L"）");
        return pa.id;
    } catch (...) {
        return 0;
    }
}

void Logger::endAction(uint64_t eventId, bool success, const std::wstring& resultSummary) {
    try {
        ensurePathsResolved();
        // 找到对应待结束动作（可能是栈中间：先结束内层再外层，正常是栈顶/嵌套）。
        size_t index = pendingActions_.size();
        for (size_t i = pendingActions_.size(); i > 0; --i) {
            if (pendingActions_[i - 1].id == eventId) {
                index = i - 1;
                break;
            }
        }
        if (index == pendingActions_.size()) return;
        const PendingAction pa = pendingActions_[index];
        pendingActions_.erase(pendingActions_.begin() + static_cast<std::ptrdiff_t>(index));
        const uint64_t elapsed = (GetTickCount64() >= pa.startTick) ? (GetTickCount64() - pa.startTick) : 0;

        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::wstring line = FormatTimeMs(st);
        line += L"[#" + std::to_wstring(pa.id) + L"][" + pa.name + L"]";
        if (!pa.params.empty()) line += L"[" + pa.params + L"]";
        line += success ? L" → 成功" : L" → 失败";
        if (!resultSummary.empty()) line += L": " + resultSummary;
        line += L" [" + std::to_wstring(elapsed) + L"ms]";

        std::string utf8 = util::WideToUtf8(line);
        utf8 += "\r\n";
        std::wstring ignored;
        appendToFile(JoinPath(logDir_, L"actions.log"), utf8, true, &ignored); // 动作日志立即追加；失败静默

        lastActionId_ = pa.id;
        lastActionSummary_ = L"#" + std::to_wstring(pa.id) + L" " + pa.name +
                             (pa.params.empty() ? L"" : L"（参数: " + pa.params + L"）") + L" → " +
                             (success ? L"成功" : L"失败") + (resultSummary.empty() ? L"" : L": " + resultSummary);

        // 同步进 full 环（INFO/ACT），让错误快照的 [T-1000ms, T] 切片也能看到动作轨迹。
        log(Level::Info, L"ACT", lastActionSummary_ + L" [" + std::to_wstring(elapsed) + L"ms]");
    } catch (...) {
    }
}

uint64_t Logger::logAction(const std::wstring& actionName, const std::wstring& params, bool success,
                           const std::wstring& resultSummary, uint64_t elapsedMs) {
    try {
        ensurePathsResolved();
        const uint64_t id = nextActionId_++;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::wstring line = FormatTimeMs(st);
        line += L"[#" + std::to_wstring(id) + L"][" + actionName + L"]";
        if (!params.empty()) line += L"[" + params + L"]";
        line += success ? L" → 成功" : L" → 失败";
        if (!resultSummary.empty()) line += L": " + resultSummary;
        line += L" [" + std::to_wstring(elapsedMs) + L"ms]";

        std::string utf8 = util::WideToUtf8(line);
        utf8 += "\r\n";
        std::wstring ignored;
        appendToFile(JoinPath(logDir_, L"actions.log"), utf8, true, &ignored);

        lastActionId_ = id;
        lastActionSummary_ = L"#" + std::to_wstring(id) + L" " + actionName +
                             (params.empty() ? L"" : L"（参数: " + params + L"）") + L" → " +
                             (success ? L"成功" : L"失败") + (resultSummary.empty() ? L"" : L": " + resultSummary);
        log(Level::Info, L"ACT", lastActionSummary_ + L" [" + std::to_wstring(elapsedMs) + L"ms]");
        return id;
    } catch (...) {
        return 0;
    }
}

uint64_t Logger::currentActionId() const {
    return pendingActions_.empty() ? 0 : pendingActions_.back().id;
}

std::wstring Logger::lastActionSummary() const {
    if (!pendingActions_.empty()) {
        const PendingAction& pa = pendingActions_.back();
        return L"#" + std::to_wstring(pa.id) + L" " + pa.name +
               (pa.params.empty() ? L"" : L"（参数: " + pa.params + L"）") + L"（进行中）";
    }
    return lastActionSummary_;
}

// ---- errors ----------------------------------------------------------------------------------

std::wstring Logger::nextSnapshotFileName() const {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return L"快照_" + FormatFileStamp(st) + L".log";
}

bool Logger::recordErrorSnapshot(const ErrorSnapshotRequest& req, std::wstring* pathOut) {
    try {
        ensurePathsResolved();
        const std::wstring key = req.errorKey.empty() ? req.errorText : req.errorKey;
        // 去重：同一错误持续存在只抓一次；错误恢复后由 markErrorRecovered() 清除标记。
        if (!key.empty() && key == activeErrorKey_) return false;

        flush(); // 先把当前错误/证据写入 full.log，保证快照与 full.log 对齐
        std::wstring dirErr;
        if (!ensureDirectories(&dirErr)) return false;

        // 关联事件：优先“当前正在执行的动作”，否则最近一次动作。
        uint64_t relatedId = currentActionId();
        std::wstring relatedText;
        if (relatedId != 0) {
            relatedText = lastActionSummary();
        } else {
            relatedId = lastActionId_;
            relatedText = lastActionSummary_;
        }
        if (relatedText.empty()) relatedText = L"（无）";

        const std::vector<FullEntry> slice = sliceLastMs(1000);
        SYSTEMTIME st{};
        GetLocalTime(&st);

        std::wstring content;
        content += L"===== MatrixTool-byZXY 错误快照 =====\r\n";
        content += L"时间: " + FormatDateTimeMs(st) + L"\r\n";
        content += L"错误原文: " + req.errorText + L"\r\n";
        content += L"错误键: " + key + L"\r\n";
        content += L"触发位置: " + (req.trigger.empty() ? std::wstring(L"（未提供）") : req.trigger) + L"\r\n";
        content += L"关联事件ID: #" + std::to_wstring(relatedId) + L"\r\n";
        content += L"关联动作: " + relatedText + L"\r\n";
        content += L"归因: " + (req.diagnosisTitle.empty() ? std::wstring(L"（未分析）") : req.diagnosisTitle) + L"\r\n";
        content += L"归因依据: " + (req.diagnosisEvidence.empty() ? std::wstring(L"（无）") : req.diagnosisEvidence) + L"\r\n";
        content += L"建议: " + (req.suggestion.empty() ? std::wstring(L"（无）") : req.suggestion) + L"\r\n";
        content += L"自动修复: " + (req.autoFixNote.empty() ? std::wstring(L"未触发/不适用") : req.autoFixNote) + L"\r\n";
        content += L"--- 判定时刻原始证据 ---\r\n";
        content += req.extraEvidence.empty() ? std::wstring(L"(无)\r\n") : (req.extraEvidence + L"\r\n");
        content += L"--- 完整日志切片 [T-1000ms, T]（" + std::to_wstring(slice.size()) +
                   L" 条；+1s 后切片 TODO 未实现）---\r\n";
        for (const FullEntry& e : slice) content += e.line + L"\r\n";
        content += L"--- 切片结束 ---\r\n";

        // 生成不冲突的快照文件名：快照_时间戳.log / 快照_时间戳_2.log ...
        const std::wstring stampBase = L"快照_" + FormatFileStamp(st);
        std::wstring fileName = stampBase + L".log";
        std::wstring path = JoinPath(errorsDir_, fileName);
        for (int suffix = 2; suffix < 1000 && util::FileExists(path); ++suffix) {
            fileName = stampBase + L"_" + std::to_wstring(suffix) + L".log";
            path = JoinPath(errorsDir_, fileName);
        }

        const std::string utf8 = std::string("\xEF\xBB\xBF") + util::WideToUtf8(content);
        std::wstring writeErr;
        if (!util::WriteAllBytes(path, utf8.data(), utf8.size(), writeErr)) return false; // 静默失败（下次错误还会重试）

        activeErrorKey_ = key;
        if (pathOut != nullptr) *pathOut = path;
        cleanupOldSnapshots();
        return true;
    } catch (...) {
        return false;
    }
}

void Logger::markErrorRecovered(const std::wstring& errorKey) {
    try {
        if (errorKey.empty() || errorKey == activeErrorKey_) activeErrorKey_.clear();
    } catch (...) {
    }
}

void Logger::cleanupOldSnapshots() {
    try {
        ensurePathsResolved();
        std::vector<std::wstring> names;
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(JoinPath(errorsDir_, L"*.log").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            names.emplace_back(fd.cFileName);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        // 快照名包含可排序时间戳：文件名升序 = 最旧在前。
        std::sort(names.begin(), names.end());
        while (names.size() > kMaxErrorSnapshots) {
            DeleteFileW(JoinPath(errorsDir_, names.front()).c_str());
            names.erase(names.begin());
        }
    } catch (...) {
    }
}

std::vector<std::wstring> Logger::listErrorSnapshots() const {
    std::vector<std::wstring> out;
    try {
        const_cast<Logger*>(this)->ensurePathsResolved();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(JoinPath(errorsDir_, L"*.log").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return out;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            out.push_back(JoinPath(errorsDir_, fd.cFileName));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        // 最新在前（文件名含时间戳，倒序即可）。
        std::sort(out.begin(), out.end());
        std::reverse(out.begin(), out.end());
    } catch (...) {
    }
    return out;
}

// ---- export zip ------------------------------------------------------------------------------

bool Logger::exportLogsZip(const std::wstring& zipPath, std::wstring& error) {
    try {
        ensurePathsResolved();
        std::wstring dirErr;
        if (!ensureDirectories(&dirErr)) {
            error = dirErr;
            return false;
        }
        if (zipPath.empty()) {
            error = L"导出路径为空";
            return false;
        }

        std::vector<ZipEntry> entries;
        auto addFile = [&entries](const std::wstring& path, const std::string& zipName) {
            std::vector<uint8_t> data;
            std::wstring err;
            if (!util::ReadAllBytes(path, data, err)) return; // 不存在的滚动分卷直接跳过
            if (data.size() > 0xFFFFFFFFull) return;
            ZipEntry e;
            e.name = zipName;
            e.data = std::move(data);
            entries.push_back(std::move(e));
        };

        addFile(JoinPath(logDir_, L"full.log"), "full.log");
        for (int i = 1; i <= kFullBackups; ++i) {
            const std::wstring name = L"full.log." + std::to_wstring(i);
            addFile(JoinPath(logDir_, name), util::WideToUtf8(name));
        }
        addFile(JoinPath(logDir_, L"actions.log"), "actions.log");
        for (const std::wstring& p : listErrorSnapshots()) {
            const std::wstring fileName = util::FileNameOf(p);
            addFile(p, "errors/" + util::WideToUtf8(fileName));
        }

        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::wstring note = L"MatrixTool-byZXY 日志导出\r\n";
        note += L"导出时间: " + FormatDateTimeMs(st) + L"\r\n";
        note += L"EXE 目录: " + exeDir_ + L"\r\n";
        note += L"日志目录: " + logDir_ + L"\r\n";
        note += L"内容: full.log（及滚动备份 full.log.1..4）、actions.log、errors/*.log\r\n";
        note += L"说明: errors/*.log 为错误快照，包含错误原文、关联事件ID、归因/证据/建议、判定时刻证据与 [T-1000ms, T] 日志切片。\r\n";
        {
            const std::string noteUtf8 = std::string("\xEF\xBB\xBF") + util::WideToUtf8(note);
            ZipEntry e;
            e.name = "README.txt";
            e.data.assign(noteUtf8.begin(), noteUtf8.end());
            entries.push_back(std::move(e));
        }

        // 生成 ZIP（store，不压缩；UTF-8 文件名 flag 0x0800）。
        std::string zip;
        uint16_t dosTime = 0;
        uint16_t dosDate = 0;
        DosTimeDate(st, dosTime, dosDate);
        for (ZipEntry& e : entries) {
            if (e.name.size() > 0xFFFF) continue;
            e.crc = Crc32(e.data.data(), e.data.size());
            e.offset = static_cast<uint32_t>(zip.size());
            AppendU32(zip, 0x04034b50u);
            AppendU16(zip, 20);
            AppendU16(zip, 0x0800);
            AppendU16(zip, 0);
            AppendU16(zip, dosTime);
            AppendU16(zip, dosDate);
            AppendU32(zip, e.crc);
            AppendU32(zip, static_cast<uint32_t>(e.data.size()));
            AppendU32(zip, static_cast<uint32_t>(e.data.size()));
            AppendU16(zip, static_cast<uint16_t>(e.name.size()));
            AppendU16(zip, 0);
            zip += e.name;
            if (!e.data.empty()) zip.append(reinterpret_cast<const char*>(e.data.data()), e.data.size());
        }
        const uint32_t centralOffset = static_cast<uint32_t>(zip.size());
        for (const ZipEntry& e : entries) {
            AppendU32(zip, 0x02014b50u);
            AppendU16(zip, 20);
            AppendU16(zip, 20);
            AppendU16(zip, 0x0800);
            AppendU16(zip, 0);
            AppendU16(zip, dosTime);
            AppendU16(zip, dosDate);
            AppendU32(zip, e.crc);
            AppendU32(zip, static_cast<uint32_t>(e.data.size()));
            AppendU32(zip, static_cast<uint32_t>(e.data.size()));
            AppendU16(zip, static_cast<uint16_t>(e.name.size()));
            AppendU16(zip, 0); // extra
            AppendU16(zip, 0); // comment
            AppendU16(zip, 0); // disk number
            AppendU16(zip, 0); // internal attrs
            AppendU32(zip, 0); // external attrs
            AppendU32(zip, e.offset);
            zip += e.name;
        }
        const uint32_t centralSize = static_cast<uint32_t>(zip.size()) - centralOffset;
        AppendU32(zip, 0x06054b50u);
        AppendU16(zip, 0);
        AppendU16(zip, 0);
        AppendU16(zip, static_cast<uint16_t>(entries.size()));
        AppendU16(zip, static_cast<uint16_t>(entries.size()));
        AppendU32(zip, centralSize);
        AppendU32(zip, centralOffset);
        AppendU16(zip, 0);

        // 目标目录不存在则递归创建；写失败返回明确错误。
        const std::wstring targetDir = util::DirectoryOf(zipPath);
        if (!targetDir.empty()) {
            std::wstring dirFsErr;
            if (!util::EnsureDirectory(targetDir, dirFsErr)) {
                error = dirFsErr;
                return false;
            }
        }
        std::wstring writeErr;
        if (!util::WriteAllBytes(zipPath, zip.data(), zip.size(), writeErr)) {
            error = writeErr;
            return false;
        }
        return true;
    } catch (...) {
        error = L"导出日志时发生内部错误";
        return false;
    }
}

// ---- ActionScope -----------------------------------------------------------------------------

ActionScope::ActionScope(const std::wstring& actionName, const std::wstring& params)
    : id_(Logger::instance().beginAction(actionName, params)) {}

ActionScope::~ActionScope() {
    if (!finished_) finishInternal(true, L"完成");
}

void ActionScope::ok(const std::wstring& resultSummary) {
    finishInternal(true, resultSummary);
}

void ActionScope::fail(const std::wstring& resultSummary) {
    finishInternal(false, resultSummary);
}

void ActionScope::finishInternal(bool success, const std::wstring& summary) {
    if (finished_) return;
    finished_ = true;
    if (id_ != 0) Logger::instance().endAction(id_, success, summary);
}

} // namespace logging
