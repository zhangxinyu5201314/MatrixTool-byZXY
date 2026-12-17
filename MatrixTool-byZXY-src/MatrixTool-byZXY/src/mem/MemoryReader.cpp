#include "mem/MemoryReader.h"
#include "common/ErrorAnalyzer.h"
#include "common/Logger.h"
#include "common/StringUtil.h"
#include "mem/Privilege.h"

#include <tlhelp32.h>   // CreateToolhelp32Snapshot / PROCESSENTRY32W / MODULEENTRY32W（须在 windows.h 之后）

#include <limits>

namespace memory {

namespace {

// 按 PID 用 Toolhelp 进程快照补查 exe 名（只读快照，不打开进程句柄）。
bool LookupExeNameByPid(DWORD pid, std::wstring& outName, std::wstring& error) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        error = L"枚举进程失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == pid) {
                outName = pe.szExeFile;
                found = true;
                break;
            }
            pe.dwSize = sizeof(pe);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (!found) {
        error = L"未找到 PID " + std::to_wstring(pid) + L" 对应的进程（可能已退出或 PID 输入有误）";
        return false;
    }
    return true;
}

} // namespace

bool QueryProcessWow64(DWORD pid, bool& wow64) {
    wow64 = false;
    if (pid == 0) return false;
    // NOTE：全工程第二类 OpenProcess 调用——仅用于只读位数查询，句柄不保留、不读内存。
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == nullptr) return false;
    BOOL isWow = FALSE;
    const BOOL ok = IsWow64Process(proc, &isWow);
    CloseHandle(proc);
    if (!ok) return false;
    wow64 = (isWow != FALSE);
    return true;
}

bool EnumerateModulesByPid(DWORD pid, std::vector<ModuleInfo>& outModules, std::wstring& error, bool logEvidence) {
    outModules.clear();
    error.clear();

    // 模块基址枚举的位数分支：
    //   * 64 位宿主：可同时读取 64 位目标与 32 位 WOW64 目标。组合
    //     TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32 能拿到目标进程的完整模块列表；
    //     旧系统或瞬时失败时退回 TH32CS_SNAPMODULE（再退 SNAPMODULE32）。
    //   * 32 位宿主：只能读取 32 位目标（在 64 位 Windows 上即 WOW64 目标）。
    //     明确使用 TH32CS_SNAPMODULE32 分支，避免 64 位模块记录长度不一致。
    //   * ERROR_BAD_LENGTH 时短暂重试（最多 4 次），目标正在加载/卸载模块时 Toolhelp 常短暂失败。
    const DWORD initialFlags = TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32;
    bool fallbackUsed = false;
    int badLengthRetries = 0;
    HANDLE snap = INVALID_HANDLE_VALUE;
    DWORD lastError = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 4 && snap == INVALID_HANDLE_VALUE; ++attempt) {
#if defined(_WIN64)
        snap = CreateToolhelp32Snapshot(initialFlags, pid);
        if (snap == INVALID_HANDLE_VALUE) {
            lastError = GetLastError();
            snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
            if (snap != INVALID_HANDLE_VALUE) fallbackUsed = true;
            if (snap == INVALID_HANDLE_VALUE) {
                lastError = GetLastError();
                snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE32, pid);
                if (snap != INVALID_HANDLE_VALUE) fallbackUsed = true;
                if (snap == INVALID_HANDLE_VALUE) lastError = GetLastError();
            }
        }
#else
        snap = CreateToolhelp32Snapshot(initialFlags, pid);
        if (snap == INVALID_HANDLE_VALUE) {
            lastError = GetLastError();
            snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE32, pid);
            if (snap != INVALID_HANDLE_VALUE) fallbackUsed = true;
            if (snap == INVALID_HANDLE_VALUE) lastError = GetLastError();
        }
#endif
        if (snap == INVALID_HANDLE_VALUE && lastError == ERROR_BAD_LENGTH) {
            ++badLengthRetries;
            Sleep(5);
            continue;
        }
        break;
    }

    // 证据埋点 d：模块枚举快照的标志、是否回退、ERROR_BAD_LENGTH 重试次数、模块数、结果。
    // NOTE：ProcessEnumerator 给上百个进程批量探测 exe 路径时传 logEvidence=false，避免刷屏。
    auto logEnum = [&](bool ok, DWORD lastErr, size_t moduleCount) {
        if (!logEvidence) return;
        std::wstring msg = L"模块枚举: pid=" + std::to_wstring(pid) + L" flags=TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32(" +
                           util::Hex(static_cast<uint64_t>(initialFlags)) + L")";
        msg += L" fallback=" + std::wstring(fallbackUsed ? L"1" : L"0");
        msg += L" badLengthRetries=" + std::to_wstring(badLengthRetries);
        msg += L" modules=" + std::to_wstring(moduleCount);
        msg += L" ok=" + std::wstring(ok ? L"1" : L"0");
        if (!ok) msg += L" lastErr=" + std::to_wstring(lastErr) + L"(" + util::FormatWin32Error(lastErr) + L")";
        logging::Logger::instance().log(ok ? logging::Level::Info : logging::Level::Warn, L"MEM", msg);
    };

    if (snap == INVALID_HANDLE_VALUE) {
        error = L"枚举进程模块失败（PID " + std::to_wstring(pid) + L"）：" + util::FormatWin32Error(lastError);
        logEnum(false, lastError, 0);
        return false;
    }

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            ModuleInfo info;
            info.name = me.szModule;
            info.path = me.szExePath;
            info.base = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(me.modBaseAddr));
            info.size = static_cast<uint64_t>(me.modBaseSize);
            outModules.push_back(std::move(info));
            me.dwSize = sizeof(me);
        } while (Module32NextW(snap, &me));
    }
    const DWORD enumErr = GetLastError();
    CloseHandle(snap);
    if (outModules.empty()) {
        error = L"未能枚举到任何模块（PID " + std::to_wstring(pid) + L"）：" + util::FormatWin32Error(enumErr);
        logEnum(false, enumErr, 0);
        return false;
    }
    logEnum(true, 0, outModules.size());
    return true;
}

MemoryReader::~MemoryReader() {
    detach(L"MemoryReader::~MemoryReader");
}

void MemoryReader::clearMainModule() {
    mainModule_ = ModuleInfo{};
    hasMainModule_ = false;
}

void MemoryReader::detach(const wchar_t* caller) {
    const wchar_t* source = (caller != nullptr && caller[0] != L'\0') ? caller : L"MemoryReader::detach";
    logging::Logger& logger = logging::Logger::instance();
    if (process_ != nullptr) {
        // 证据埋点 c：每次 CloseHandle(进程句柄) 都记录 handle 值、调用来源、PID。
        const uint64_t handleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(process_));
        logger.log(logging::Level::Info, L"MEM",
                   L"detach/CloseHandle(process handle): handle=" + util::Hex(handleValue) +
                       L" pid=" + std::to_wstring(pid_) + L" source=" + source);
        CloseHandle(process_);
        process_ = nullptr;
    } else {
        logger.log(logging::Level::Info, L"MEM",
                   L"detach: 进程句柄已为空（无需 CloseHandle） pid=" + std::to_wstring(pid_) + L" source=" + source);
    }
    pid_ = 0;
    targetWow64_ = false;
    processName_.clear();
    modules_.clear();
    clearMainModule();
    // 清空存活证据/跳变基线：下次 attach 重新开始记录（避免跨会话假跳变）。
    lastAliveEvidence_ = logging::AliveEvidence{};
    hasAliveEvidence_ = false;
    aliveKnown_ = false;
}

// isProcessAlive：证据埋点 a（最高优先级破案点）。
//   现有逻辑沿用“GetExitCodeProcess == STILL_ACTIVE”：
//     * 每次调用都记录 handle 值、GetExitCodeProcess 返回的 ok、退出码 ec、紧接其后的 GetLastError()。
//     * 证据只写内存环（TRACE，便宜、不刷盘）；只有 alive true↔false 状态跳变时才立即落盘并触发错误快照。
//     * 三种误报根因的区分方式：
//         ① ok=0 且 lastError=5（拒绝访问）/其它非 0：API 失败被当成了“已退出”
//         ② handleValid=0 / handleValue=0：进程句柄被提前关闭或置空
//         ③ ok=1 且 ec=259(STILL_ACTIVE) 却仍被上层判死：上层逻辑覆盖了正确结果（由上层报错时携带本证据识别）
bool MemoryReader::isProcessAlive() const {
    logging::Logger& logger = logging::Logger::instance();
    logging::AliveEvidence ev;
    ev.handleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(process_));
    ev.pid = static_cast<uint32_t>(pid_);
    ev.handleValid = (process_ != nullptr);
    ev.apiCalled = false;
    ev.ok = false;
    ev.exitCode = 0;
    ev.lastError = 0;

    if (process_ == nullptr) {
        // 根因 ②：句柄为空，未调用 API 直接判死。
        ev.alive = false;
    } else {
        DWORD ec = 0;
        SetLastError(ERROR_SUCCESS);
        const BOOL ok = GetExitCodeProcess(process_, &ec);
        const DWORD lastErr = GetLastError(); // 必须在 GetExitCodeProcess 之后立即读取
        ev.apiCalled = true;
        ev.ok = (ok != FALSE);
        ev.exitCode = static_cast<uint32_t>(ec); // ok=0 时也保留 API 写回的原始值
        ev.lastError = static_cast<uint32_t>(lastErr);
        // 沿用现有判定语义：API 失败（ok=0）按“已退出”处理——该误判正是日志要解释的现象；
        // NOTE：是否改成“API 失败按存活处理/重试”是后续行为改动，本轮只负责记录证据与归因，不改判定语义。
        ev.alive = (ok != FALSE && ec == STILL_ACTIVE);
    }

    ev.hasPrevious = aliveKnown_;
    ev.previousAlive = lastAliveEvidence_.alive;
    ev.transitioned = aliveKnown_ && (ev.previousAlive != ev.alive);
    ev.tickMs = GetTickCount64();

    const bool prevAlive = lastAliveEvidence_.alive;
    lastAliveEvidence_ = ev;
    hasAliveEvidence_ = true;
    aliveKnown_ = true;

    // 每次调用只进内存环（TRACE）；不 flush、不写磁盘。
    logger.log(logging::Level::Trace, L"MEM", L"isProcessAlive: " + logging::DescribeAliveEvidence(ev));

    if (ev.transitioned) {
        // 状态跳变：才立即落盘 + 触发错误快照（去重键与上层“目标进程已退出”一致，避免重复）。
        // NOTE：日志/归因自身异常绝不向业务抛出。
        try {
        logger.log(ev.alive ? logging::Level::Info : logging::Level::Error, L"MEM",
                   L"isProcessAlive 状态跳变: " + std::wstring(prevAlive ? L"alive" : L"dead") + L" → " +
                       std::wstring(ev.alive ? L"alive" : L"dead") + L" | " + logging::DescribeAliveEvidence(ev));
        logger.flush();

        if (!ev.alive) {
            // 判死那一刻：立即用规则引擎归因并抓错误快照（内存环已含本次证据与跳变行）。
            erroranalyzer::ErrorContext ctx;
            ctx.errorText = L"目标进程已退出";
            ctx.errorKey = L"目标进程已退出";
            ctx.trigger = L"MemoryReader::isProcessAlive 状态跳变(alive→dead)";
            ctx.hasAlive = true;
            ctx.alive = ev;
            ctx.logDir = logger.logDir();
            ctx.extraEvidence = L"aliveTransition: alive→dead；判死入口: MemoryReader::isProcessAlive";
            const erroranalyzer::ErrorDiagnosis diag = erroranalyzer::analyze(ctx);

            logging::ErrorSnapshotRequest req;
            req.errorKey = ctx.errorKey;
            req.errorText = ctx.errorText;
            req.trigger = ctx.trigger;
            req.diagnosisTitle = diag.title;
            req.diagnosisEvidence = diag.evidenceBasis;
            req.suggestion = diag.suggestion;
            req.autoFixNote = L"未在此处执行（由上层错误处理按同一规则触发安全自动修复）";
            req.extraEvidence = L"aliveEvidence: " + logging::DescribeAliveEvidence(ev) + L"\n" + ctx.extraEvidence;
            logger.recordErrorSnapshot(req);
        } else {
            // 由死恢复为活：清除去重标记，允许同一错误以后再次抓快照。
            logger.markErrorRecovered(L"目标进程已退出");
            logger.log(logging::Level::Info, L"MEM", L"isProcessAlive 恢复存活，已清除“目标进程已退出”错误去重标记");
        }
        } catch (...) {
            // 快照/归因失败不影响存活判定返回值。
        }
    }
    return ev.alive;
}

bool MemoryReader::refreshModules(std::wstring& error) {
    modules_.clear();
    clearMainModule();

    // 模块枚举复用 EnumerateModulesByPid（与进程选择器取各进程 exe 路径共用同一套 Toolhelp 逻辑）。
    std::wstring enumError;
    if (!EnumerateModulesByPid(pid_, modules_, enumError, true)) {
        error = L"枚举目标进程模块失败: " + enumError;
        return false;
    }

    // 主模块（主 exe）：Toolhelp 通常把主模块放第一项，但这里按 exe 名显式匹配更稳妥；
    // 匹配不到（极少数快照异常）才退回模块表第一项。
    const std::wstring wanted = util::FileNameOf(processName_);
    for (const ModuleInfo& m : modules_) {
        if (util::EqualsIgnoreCase(m.name, wanted) || util::EqualsIgnoreCase(util::FileNameOf(m.path), wanted)) {
            mainModule_ = m;
            hasMainModule_ = true;
            break;
        }
    }
    if (!hasMainModule_) {
        mainModule_ = modules_.front();
        hasMainModule_ = true;
    }
    return true;
}

bool MemoryReader::attachToPid(DWORD pid, const std::wstring& exeNameHint, std::wstring& error) {
    logging::Logger& logger = logging::Logger::instance();
    logger.log(logging::Level::Info, L"MEM",
               L"attachToPid 开始: pid=" + std::to_wstring(pid) + L" exeHint=" +
                   (exeNameHint.empty() ? std::wstring(L"(空)") : exeNameHint) + L" source=" +
                   (exeNameHint.empty() ? L"MemoryReader::attachByPid" : L"MemoryReader::attach"));
    detach(L"MemoryReader::attachToPid(入口先断开旧句柄)");
    if (pid == 0) {
        error = L"PID 0（System Idle Process）不是可附加的用户进程";
        logger.log(logging::Level::Warn, L"MEM", L"attachToPid 失败: pid=0 不可附加");
        return false;
    }

    // 1) exe 名：调用方已知则直接用；attachByPid() 传入空串时用 Toolhelp 进程快照补查（仅用于显示/查找主模块）。
    std::wstring exeName = exeNameHint;
    if (exeName.empty()) {
        std::wstring lookupError;
        if (!LookupExeNameByPid(pid, exeName, lookupError)) {
            error = lookupError;
            logger.log(logging::Level::Warn, L"MEM", L"attachToPid 失败: pid=" + std::to_wstring(pid) + L" " + lookupError);
            return false;
        }
    }

    // 2) OpenProcess 之前请求 SeDebugPrivilege。
    std::wstring privilegeDetail;
    const bool privilegeOk = privileges::EnableDebugPrivilege(privilegeDetail);
    logger.log(logging::Level::Info, L"MEM",
               L"SeDebugPrivilege: pid=" + std::to_wstring(pid) + L" ok=" + std::wstring(privilegeOk ? L"1" : L"0") +
                   L" detail=" + privilegeDetail);

    // 3) OpenProcess：只读访问。全工程唯一的“可读目标内存”句柄打开处（attach 与 attachByPid 共用）。
    //    先尝试带 QUERY_INFORMATION 的权限，失败后降级 QUERY_LIMITED_INFORMATION 重试。
    //    证据埋点 b：请求的权限标志、成功/失败、失败时 lastErr、是否走了降级路径。
    const DWORD firstAccess = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION;
    const DWORD fallbackAccess = PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION;
    SetLastError(ERROR_SUCCESS);
    HANDLE proc = OpenProcess(firstAccess, FALSE, pid);
    DWORD openErr = (proc == nullptr) ? GetLastError() : ERROR_SUCCESS;
    const bool fallbackUsed = (proc == nullptr);
    logger.log(proc != nullptr ? logging::Level::Info : logging::Level::Warn, L"MEM",
               L"OpenProcess: pid=" + std::to_wstring(pid) + L" access=PROCESS_VM_READ|PROCESS_QUERY_INFORMATION(" +
                   util::Hex(firstAccess) + L") fallback=0 ok=" + std::wstring(proc != nullptr ? L"1" : L"0") +
                   L" handle=" + util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(proc))) +
                   (proc == nullptr ? (L" lastErr=" + std::to_wstring(openErr) + L"(" + util::FormatWin32Error(openErr) + L")")
                                    : std::wstring()));
    if (proc == nullptr) {
        SetLastError(ERROR_SUCCESS);
        proc = OpenProcess(fallbackAccess, FALSE, pid);
        const DWORD fallbackErr = (proc == nullptr) ? GetLastError() : ERROR_SUCCESS;
        if (proc == nullptr) openErr = fallbackErr;
        logger.log(proc != nullptr ? logging::Level::Warn : logging::Level::Error, L"MEM",
                   L"OpenProcess(降级): pid=" + std::to_wstring(pid) +
                       L" access=PROCESS_VM_READ|PROCESS_QUERY_LIMITED_INFORMATION(" + util::Hex(fallbackAccess) +
                       L") fallback=1 ok=" + std::wstring(proc != nullptr ? L"1" : L"0") +
                       L" handle=" + util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(proc))) +
                       (proc == nullptr ? (L" lastErr=" + std::to_wstring(fallbackErr) + L"(" +
                                           util::FormatWin32Error(fallbackErr) + L")")
                                        : std::wstring()));
    }
    if (proc == nullptr) {
        error = L"无法打开进程 \"" + exeName + L"\"（PID " + std::to_wstring(pid) + L"）：" +
                util::FormatWin32Error(openErr);
        if (!privilegeOk) error += L"；" + privilegeDetail;
        logger.log(logging::Level::Error, L"MEM",
                   L"attachToPid 失败: OpenProcess 全部失败 pid=" + std::to_wstring(pid) + L" lastErr=" +
                       std::to_wstring(openErr) + L" fallbackUsed=" + std::wstring(fallbackUsed ? L"1" : L"0") +
                       L" error=" + error);
        return false;
    }

    process_ = proc;
    pid_ = pid;
    processName_ = exeName;
    targetWow64_ = false;
    // 新会话：清空 isProcessAlive 证据/跳变基线（否则上一次会话的 dead 状态会造成假跳变）。
    lastAliveEvidence_ = logging::AliveEvidence{};
    hasAliveEvidence_ = false;
    aliveKnown_ = false;

    logger.log(logging::Level::Info, L"MEM",
               L"OpenProcess 成功: pid=" + std::to_wstring(pid) + L" exe=" + exeName + L" handle=" +
                   util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(process_))) + L" fallbackUsed=" +
                   std::wstring(fallbackUsed ? L"1" : L"0") + L" source=MemoryReader::attachToPid");

    // 4) 目标位数检测 + 32 位宿主兼容检查。
    BOOL targetWow = FALSE;
    if (IsWow64Process(process_, &targetWow)) targetWow64_ = (targetWow != FALSE);
#if !defined(_WIN64)
    // 32 位宿主：在 64 位 Windows 上自身处于 WOW64。若目标不是 WOW64（即 64 位进程），
    // 32 位地址空间无法访问它，直接给出明确错误。（保留分支，主力构建为 x64。）
    BOOL selfWow = FALSE;
    IsWow64Process(GetCurrentProcess(), &selfWow);
    if (selfWow && !targetWow64_) {
        error = L"当前 EXE 为 32 位版本，无法读取 64 位目标进程 \"" + exeName + L"\"（PID " +
                std::to_wstring(pid) + L"）；请改用 64 位主程序。";
        detach(L"MemoryReader::attachToPid(32位宿主不兼容)");
        return false;
    }
#endif

    // 5) 模块枚举 + 主模块记录（64/32 位分支见 refreshModules）。
    std::wstring moduleError;
    if (!refreshModules(moduleError)) {
        error = moduleError;
        logger.log(logging::Level::Error, L"MEM", L"attachToPid 失败: 模块枚举失败 pid=" + std::to_wstring(pid) + L" " + moduleError);
        detach(L"MemoryReader::attachToPid(模块枚举失败)");
        return false;
    }
    logger.log(logging::Level::Info, L"MEM",
               L"attachToPid 成功: pid=" + std::to_wstring(pid) + L" modules=" + std::to_wstring(modules_.size()) +
                   L" mainModule=" + (hasMainModule_ ? mainModule_.name + L"@" + util::Hex(mainModule_.base) : std::wstring(L"(无)")));
    return true;
}

bool MemoryReader::attach(const std::wstring& processName, std::wstring& error) {
    logging::Logger& logger = logging::Logger::instance();
    logger.log(logging::Level::Info, L"MEM",
               L"attach(按进程名) 开始: processName=" + util::Trim(processName) + L" source=MemoryReader::attach");
    detach(L"MemoryReader::attach(入口先断开旧句柄)");
    const std::wstring wanted = util::Trim(processName);
    if (wanted.empty()) {
        error = L"进程名为空，请填写形如 game.exe 的进程名";
        return false;
    }
    const std::wstring wantedBase = util::FileNameOf(wanted);

    // 1) 按进程名找 PID（Toolhelp 进程快照）。
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        error = L"枚举进程失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD foundPid = 0;
    std::wstring foundExeName;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (util::EqualsIgnoreCase(pe.szExeFile, wantedBase)) {
                foundPid = pe.th32ProcessID;
                foundExeName = pe.szExeFile;
                break;
            }
            pe.dwSize = sizeof(pe);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (foundPid == 0) {
        error = L"未找到进程 \"" + wanted + L"\"（请确认进程正在运行且进程名正确，例如 game.exe）";
        return false;
    }

    // 2) 附加路径统一走 attachToPid（唯一 OpenProcess 处）。
    return attachToPid(foundPid, foundExeName, error);
}

bool MemoryReader::attachByPid(DWORD pid, std::wstring& error) {
    // 进程选择器路径：只给出了 PID，exe 名由 attachToPid 内部补查。
    logging::Logger::instance().log(logging::Level::Info, L"MEM",
                                    L"attachByPid 开始: pid=" + std::to_wstring(pid) + L" source=MemoryReader::attachByPid");
    return attachToPid(pid, L"", error);
}

bool MemoryReader::findModule(const std::wstring& moduleName, ModuleInfo& out, std::wstring& error) const {
    const std::wstring wanted = util::Trim(moduleName);
    if (wanted.empty()) {
        error = L"模块名为空";
        return false;
    }
    const std::wstring wantedBase = util::FileNameOf(wanted);
    for (const auto& m : modules_) {
        if (util::EqualsIgnoreCase(m.name, wanted) || util::EqualsIgnoreCase(m.name, wantedBase)) {
            out = m;
            return true;
        }
    }
    std::wstring examples;
    for (size_t i = 0; i < modules_.size() && i < 5; ++i) {
        if (!examples.empty()) examples += L", ";
        examples += modules_[i].name;
    }
    error = L"未找到模块 \"" + wanted + L"\"（已枚举 " + std::to_wstring(modules_.size()) +
            L" 个模块；例如: " + examples + L"）";
    return false;
}

bool MemoryReader::readBytes(uint64_t address, void* dst, size_t size, std::wstring& error) const {
    if (process_ == nullptr) {
        error = L"尚未附加目标进程";
        return false;
    }
    if (size == 0) return true;
    if (dst == nullptr) {
        error = L"读取缓冲区为空";
        return false;
    }
    if (address > static_cast<uint64_t>(std::numeric_limits<uintptr_t>::max())) {
        error = L"地址 " + util::Hex(address) + L" 超出当前进程位数可寻址范围";
        return false;
    }
    SIZE_T bytesRead = 0;
    const BOOL ok = ReadProcessMemory(process_, reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(address)), dst,
                                      size, &bytesRead);
    if (!ok) {
        error = L"读取内存 " + util::Hex(address) + L"（" + std::to_wstring(size) + L" 字节）失败：" +
                util::FormatWin32Error(GetLastError());
        return false;
    }
    if (bytesRead != size) {
        error = L"读取内存 " + util::Hex(address) + L" 不完整（请求 " + std::to_wstring(size) +
                L" 字节，实际 " + std::to_wstring(bytesRead) + L" 字节）";
        return false;
    }
    return true;
}

} // namespace memory
