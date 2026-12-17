// 进程 / 窗口 / 应用程序 三类枚举（供“选择进程”对话框使用）。
//
// 设计约定（NOTE）：
//   * 本模块只做“枚举 + 只读元数据”：不读取目标内存、不保留任何进程句柄。
//     位数探测通过 memory::QueryProcessWow64()（MemoryReader.cpp 内唯一查询句柄，立即关闭）。
//   * 进程列表：CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS) + Process32First/Next。
//   * 窗口列表：EnumWindows 枚举全部顶层窗口；GetWindowThreadProcessId 反查 PID，
//     GetWindowTextW 取标题，GetClassNameW 取类名。
//   * 应用程序列表：由窗口列表筛出“可见 + 非空标题 + 无 owner + 非 WS_EX_TOOLWINDOW + 面积>0”
//     的窗口，每个 PID 取客户区面积最大的一个作为其主窗口。
//   * exe 名/路径：优先取该 PID 的模块快照主模块（Module32FirstW 的 szExePath/szModule），
//     失败才退回 Process32 的 szExeFile。模块快照按 PID 缓存，PID 消失即从缓存删除，
//     避免每 1.5 秒刷新都对上百个进程重复做昂贵的模块快照。
//   * 黑名单/噪音窗口过滤只提供判断函数，不在此处过滤数据：Snapshot 永远保存完整枚举结果，
//     “显示哪些行”由对话框决定（需求：过滤只影响显示，不影响真实枚举结果）。
//   * 目标进程（已附加的那个）的模块表由 MemoryReader::refreshModules() 负责，不在这里另起一套。
#pragma once

#include "common/WinCommon.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace processenum {

enum class PickerTab : int { Applications = 0, Processes = 1, Windows = 2 };

// 三类列表共用的统一结构。
struct Item {
    DWORD pid = 0;
    std::wstring exeName;      // 如 AIpolu.exe；取不到时为空
    std::wstring exePath;      // 优先来自模块快照主模块的 szExePath；取不到时为空
    std::wstring windowTitle;  // 应用程序页=主窗口标题；窗口页=该窗口标题；进程页为空
    std::wstring className;    // 仅窗口页使用
    HWND hwnd = nullptr;       // 窗口页=该窗口；应用程序页=主窗口；进程页=nullptr
    bool isWow64 = false;      // 仅 bitness == 32 时有意义：目标运行在 WOW64 下
    int bitness = 0;           // 0=未知("?")，32，64
};

struct Snapshot {
    std::vector<Item> applications; // 有可见主窗口且标题非空的进程
    std::vector<Item> processes;    // 全部进程
    std::vector<Item> windows;      // 全部顶层窗口（未过滤）
    std::wstring processError;      // 进程快照失败的明确原因（成功时为空）
    std::vector<std::wstring> warnings;
};

// 位数显示文本："64位" / "32位 WOW64" / "32位" / "?"。
std::wstring BitnessText(const Item& item);

class ProcessEnumerator {
public:
    // 一次调用产出三类完整枚举结果；调用方按需过滤显示。
    Snapshot enumerate();

    // EXE 同目录 commonProcessesList.txt 的完整路径；取不到 EXE 路径时返回空串。
    static std::wstring CommonProcessesFilePath();

    // 内置默认进程黑名单（全部小写，含 System / System Idle Process 等无扩展名项）。
    static std::vector<std::wstring> BuiltinProcessBlacklist();

    // 加载进程黑名单：文件存在且含至少一条有效条目 → 使用文件内容；否则用内置默认，不报错。
    // fromFile 输出是否来自文件（供界面提示/日志）。
    static void LoadProcessBlacklist(std::vector<std::wstring>& outNames, bool& fromFile);

    // 进程名是否命中黑名单（大小写不敏感；条目无 .exe 时也匹配 "条目.exe"）。
    static bool IsBlacklistedProcess(const std::wstring& exeName, const std::vector<std::wstring>& blacklist);

    // 是否属于“系统杂窗口”（按窗口标题或类名匹配内置黑名单）。
    static bool IsNoiseWindow(const Item& window);

private:
    struct PathInfo {
        std::wstring exeName;
        std::wstring exePath;
    };

    // 取指定 PID 的主模块 exe 名/路径（不打开进程句柄）。
    // 直接复用 MemoryReader.cpp 的 memory::EnumerateModulesByPid()（Toolhelp 快照；SNAPMODULE|SNAPMODULE32 →
    // 回退 → ERROR_BAD_LENGTH 重试 ≤4 次），不另维护第二套模块枚举逻辑；第一项即主模块。
    static bool QueryMainModuleInfo(DWORD pid, PathInfo& out);

    // 带缓存的版本：失败的查询也缓存（空结果），等该 PID 从进程快照中消失后再淘汰。
    PathInfo CachedPathInfo(DWORD pid);

    std::unordered_map<DWORD, PathInfo> pathCache_;
};

} // namespace processenum
