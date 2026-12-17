// 目标进程内存读取的唯一入口。
//
// 设计约束（IMPORTANT）：
//   * 全工程打开“可读目标内存”的进程句柄只有一处：MemoryReader::attachToPid() 内的 OpenProcess。
//     进程选择器（ProcessPickerDialog / ProcessEnumerator）不持有、不打开任何可读句柄。
//   * 唯一的例外是只读位数探测 QueryProcessWow64()：它请求 PROCESS_QUERY_LIMITED_INFORMATION，
//     拿到句柄只调用 IsWow64Process 后立刻关闭，不读内存、不保留句柄；放在本文件是为了让
//     “OpenProcess 只出现在 MemoryReader.cpp”这条约束可以被 grep 直接验证。
//   * 只请求 PROCESS_VM_READ 与查询权限，不请求写入/创建线程等危险权限。
//   * 模块枚举使用 Toolhelp 快照，区分 64 位宿主与 32 位兼容分支（见 .cpp）。
#pragma once

#include "common/WinCommon.h"
#include "common/Logger.h"   // logging::AliveEvidence（isProcessAlive 判死时刻原始证据）

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace memory {

struct ModuleInfo {
    std::wstring name;      // 如 game.exe / kernel32.dll
    std::wstring path;      // 完整路径（可能为空）
    uint64_t base = 0;
    uint64_t size = 0;
};

// 只读探测某 PID 是否为 WOW64（32 位目标运行在 64 位 Windows 上）。失败返回 false（调用方显示 "?"）。
// 注意：这是本工程除附加路径外唯一的 OpenProcess 调用，且只请求 PROCESS_QUERY_LIMITED_INFORMATION。
bool QueryProcessWow64(DWORD pid, bool& wow64);

// 只读枚举指定 PID 的模块表（Toolhelp 快照，不打开进程句柄）。outModules 第一项按 Toolhelp 顺序为主模块。
// 位数分支与重试：SNAPMODULE|SNAPMODULE32 → 失败回退 SNAPMODULE（32 位宿主回退 SNAPMODULE32）；
// ERROR_BAD_LENGTH 短暂重试（最多 4 次）。
// 复用方：MemoryReader::refreshModules()（已附加目标）与 ProcessEnumerator（选择器取各进程主模块 exe 路径），
// 全工程只维护这一套模块枚举逻辑。
// logEvidence=true 时把“快照标志/是否回退/重试次数/模块数/结果”写入 full 日志（证据埋点 d）；
// ProcessEnumerator 对上百个进程的批量路径探测传 false，避免刷屏。
bool EnumerateModulesByPid(DWORD pid, std::vector<ModuleInfo>& outModules, std::wstring& error,
                           bool logEvidence = true);

class MemoryReader {
public:
    MemoryReader() = default;
    ~MemoryReader();

    MemoryReader(const MemoryReader&) = delete;
    MemoryReader& operator=(const MemoryReader&) = delete;

    // 按进程名（如 game.exe）附加：内部解析 PID 后走 attachToPid()。保留旧接口（配置/命令行/兼容用）。
    // 失败时不留句柄，并给出明确原因。
    bool attach(const std::wstring& processName, std::wstring& error);

    // 按 PID 附加（进程选择器使用的主路径）：
    //   SeDebugPrivilege -> OpenProcess(VM_READ|QUERY_INFORMATION，失败降级 QUERY_LIMITED) ->
    //   IsWow64Process -> refreshModules()（记录 pid / 主模块基址 / 模块表）。
    // 与 attach(name) 共用 attachToPid()，仍然是全工程唯一的可读句柄打开处。
    bool attachByPid(DWORD pid, std::wstring& error);

    // 断开并关闭进程句柄；caller 为调用来源函数名（证据埋点 c：记录 handle 值/来源/PID）。
    void detach(const wchar_t* caller = L"MemoryReader::detach");

    bool isAttached() const { return process_ != nullptr; }
    // 存活判定（证据埋点 a）：GetExitCodeProcess == STILL_ACTIVE；每次调用把原始证据
    // （handle/ok/ec/lastErr/verdict）写内存环（TRACE，不刷盘）；仅当 alive true↔false 状态跳变时
    // 立即落盘并触发错误快照。失败（ok=0）按当前实现返回 false（该误判正是日志要定位的根因 ①）。
    bool isProcessAlive() const;
    // 最近一次 isProcessAlive 的原始证据（判死时刻用于错误归因/快照；detach 后清空）。
    bool hasAliveEvidence() const { return hasAliveEvidence_; }
    logging::AliveEvidence lastAliveEvidence() const { return lastAliveEvidence_; }
    bool isTargetWow64() const { return targetWow64_; }
    DWORD pid() const { return pid_; }
    const std::wstring& processName() const { return processName_; }
    const std::vector<ModuleInfo>& modules() const { return modules_; }

    // 主模块（主 exe）：refreshModules() 后按进程 exe 名匹配得到；匹配不到时退回模块表第一项。
    bool hasMainModule() const { return hasMainModule_; }
    const ModuleInfo& mainModule() const { return mainModule_; }

    // 在已缓存的模块列表中按名称（大小写不敏感）查找；error 会列出示例模块帮助排查。
    bool findModule(const std::wstring& moduleName, ModuleInfo& out, std::wstring& error) const;

    // 读取目标进程内存；失败时 error 带地址、长度和 Win32 错误码。
    bool readBytes(uint64_t address, void* dst, size_t size, std::wstring& error) const;

private:
    // 唯一的可读进程句柄打开处：attach(name) 与 attachByPid() 都汇聚到这里。
    // exeNameHint 为空时会用 Toolhelp 进程快照按 PID 补查 exe 名（查不到即报错）。
    bool attachToPid(DWORD pid, const std::wstring& exeNameHint, std::wstring& error);
    bool refreshModules(std::wstring& error);
    void clearMainModule();

    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
    bool targetWow64_ = false;
    std::wstring processName_;
    std::vector<ModuleInfo> modules_;
    ModuleInfo mainModule_{};
    bool hasMainModule_ = false;

    // isProcessAlive 证据状态（单线程 UI 模型下用 mutable 即可，无需加锁）。
    mutable logging::AliveEvidence lastAliveEvidence_{};
    mutable bool hasAliveEvidence_ = false; // 最近一次判死/判活证据是否有效
    mutable bool aliveKnown_ = false;       // 是否已有上一次判定（用于识别 alive true↔false 跳变）
};

} // namespace memory
