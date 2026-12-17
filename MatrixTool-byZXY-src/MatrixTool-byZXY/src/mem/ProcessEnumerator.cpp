#include "mem/ProcessEnumerator.h"

#include "common/FileUtil.h"
#include "common/StringUtil.h"
#include "mem/MemoryReader.h"

#include <tlhelp32.h>   // CreateToolhelp32Snapshot / PROCESSENTRY32W / MODULEENTRY32W

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace processenum {

namespace {

struct ProcRecord {
    DWORD pid = 0;
    std::wstring exeName;
};

// 固定的枚举缓冲大小：窗口标题最多 511 个 wchar，类名最多 255 个 wchar（超出截断）。
constexpr int kWindowTextCapacity = 512;
constexpr int kWindowClassCapacity = 256;

BOOL CALLBACK EnumWindowsCollect(HWND hwnd, LPARAM lParam) {
    std::vector<Item>* out = reinterpret_cast<std::vector<Item>*>(lParam);
    if (out == nullptr) return TRUE;

    Item item;
    item.hwnd = hwnd;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    item.pid = pid;

    wchar_t buf[kWindowTextCapacity] = {};
    // NOTE：GetWindowTextW 对其它进程的顶层窗口返回标题栏文本（跨进程不发送 WM_GETTEXT），
    // 空标题/无标题窗口返回 0；这里不依赖 GetWindowTextLengthW（跨进程行为不稳定）。
    const int titleLen = GetWindowTextW(hwnd, buf, kWindowTextCapacity);
    if (titleLen > 0) item.windowTitle.assign(buf, static_cast<size_t>(titleLen));

    wchar_t cls[kWindowClassCapacity] = {};
    const int clsLen = GetClassNameW(hwnd, cls, kWindowClassCapacity);
    if (clsLen > 0) item.className.assign(cls, static_cast<size_t>(clsLen));

    out->push_back(std::move(item));
    return TRUE;
}

std::wstring DecodeTextBytes(const std::vector<uint8_t>& data) {
    if (data.size() >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        const size_t count = (data.size() - 2) / 2;
        std::wstring s(count, L'\0');
        if (count > 0) std::memcpy(&s[0], data.data() + 2, count * sizeof(wchar_t));
        return s;
    }
    if (data.size() >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
        const size_t count = (data.size() - 2) / 2;
        std::wstring s(count, L'\0');
        for (size_t i = 0; i < count; ++i) {
            const uint16_t v = static_cast<uint16_t>((static_cast<uint16_t>(data[2 + i * 2]) << 8) |
                                                     static_cast<uint16_t>(data[2 + i * 2 + 1]));
            s[i] = static_cast<wchar_t>(v);
        }
        return s;
    }
    size_t offset = 0;
    if (data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) offset = 3;
    const std::string bytes(reinterpret_cast<const char*>(data.data() + offset), data.size() - offset);
    bool ok = false;
    std::wstring s = util::Utf8ToWide(bytes, &ok);
    if (ok) return s;
    if (bytes.empty()) return std::wstring();
    // 回退系统 ANSI 代码页（Windows 记事本保存的 ANSI 黑名单文件）。
    const int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], n);
    return out;
}

} // namespace

std::wstring BitnessText(const Item& item) {
    if (item.bitness == 64) return L"64位";
    if (item.bitness == 32) return item.isWow64 ? L"32位 WOW64" : L"32位";
    return L"?";
}

bool ProcessEnumerator::QueryMainModuleInfo(DWORD pid, PathInfo& out) {
    out = PathInfo{};
    if (pid == 0 || pid == 4) return false; // System Idle Process / System 没有可枚举的用户模块

    // 复用 MemoryReader.cpp 的 Toolhelp 模块枚举（SNAPMODULE|SNAPMODULE32 → 回退，ERROR_BAD_LENGTH 重试 ≤4），
    // 不另起一套；该函数只读快照，不打开进程句柄。第一项按 Toolhelp 顺序即主模块。
    // 批量探测上百个 PID 的路径时传 logEvidence=false，避免每 1.5s 刷新把 full.log 刷满。
    std::vector<memory::ModuleInfo> modules;
    std::wstring error;
    if (!memory::EnumerateModulesByPid(pid, modules, error, false) || modules.empty()) return false;
    out.exeName = modules.front().name;
    out.exePath = modules.front().path;
    return !out.exeName.empty() || !out.exePath.empty();
}

ProcessEnumerator::PathInfo ProcessEnumerator::CachedPathInfo(DWORD pid) {
    const auto it = pathCache_.find(pid);
    if (it != pathCache_.end()) return it->second;
    PathInfo info;
    QueryMainModuleInfo(pid, info); // 失败也缓存空结果，避免对受保护进程每帧重试
    pathCache_.emplace(pid, info);
    return info;
}

Snapshot ProcessEnumerator::enumerate() {
    Snapshot out;

    // ---------------------------------------------------------------------
    // 1) 进程快照：全部进程（PID + exe 名兜底值）
    // ---------------------------------------------------------------------
    std::vector<ProcRecord> records;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        out.processError = L"枚举进程失败：" + util::FormatWin32Error(GetLastError());
    } else {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                ProcRecord rec;
                rec.pid = pe.th32ProcessID;
                rec.exeName = pe.szExeFile;
                records.push_back(std::move(rec));
                pe.dwSize = sizeof(pe);
            } while (Process32NextW(snap, &pe));
        } else {
            out.processError = L"枚举进程失败：" + util::FormatWin32Error(GetLastError());
        }
        CloseHandle(snap);
    }

    // 清理已退出 PID 的路径缓存；进程快照失败时直接清空缓存。
    if (!out.processError.empty()) {
        pathCache_.clear();
    } else {
        std::unordered_set<DWORD> alive;
        alive.reserve(records.size() * 2 + 1);
        for (const ProcRecord& rec : records) alive.insert(rec.pid);
        for (auto it = pathCache_.begin(); it != pathCache_.end();) {
            if (alive.find(it->first) == alive.end()) it = pathCache_.erase(it);
            else ++it;
        }
    }

    // ---------------------------------------------------------------------
    // 2) 进程项：exe 名/路径优先模块快照，位数用 QueryProcessWow64（失败显示 "?"）
    // ---------------------------------------------------------------------
    std::unordered_map<DWORD, size_t> pidToProcessIndex;
    pidToProcessIndex.reserve(records.size() * 2 + 1);
    out.processes.reserve(records.size());
    for (const ProcRecord& rec : records) {
        const PathInfo moduleInfo = CachedPathInfo(rec.pid);

        Item item;
        item.pid = rec.pid;
        item.exeName = moduleInfo.exeName.empty() ? rec.exeName : moduleInfo.exeName;
        item.exePath = moduleInfo.exePath;

        bool wow64 = false;
        if (memory::QueryProcessWow64(rec.pid, wow64)) {
            item.isWow64 = wow64;
#if defined(_WIN64)
            item.bitness = wow64 ? 32 : 64;
#else
            // 32 位宿主无法读取 64 位目标；在 64 位 Windows 上看到的都是 32 位进程。
            item.bitness = 32;
#endif
        } else {
            // 取位数失败（受保护进程/已退出/权限不足）：显示 "?"，不影响其它进程。
            item.bitness = 0;
            item.isWow64 = false;
        }

        pidToProcessIndex.emplace(item.pid, out.processes.size());
        out.processes.push_back(std::move(item));
    }

    // ---------------------------------------------------------------------
    // 3) 顶层窗口：EnumWindows 全部枚举（不在这里做黑名单过滤）
    // ---------------------------------------------------------------------
    if (!EnumWindows(&EnumWindowsCollect, reinterpret_cast<LPARAM>(&out.windows))) {
        out.warnings.push_back(L"枚举顶层窗口失败：" + util::FormatWin32Error(GetLastError()));
    }
    for (Item& w : out.windows) {
        const auto it = pidToProcessIndex.find(w.pid);
        if (it != pidToProcessIndex.end()) w.exeName = out.processes[it->second].exeName;
    }

    // ---------------------------------------------------------------------
    // 4) 应用程序项：可见 + 非空标题 + 无 owner + 非 TOOLWINDOW + 面积最大者
    //    与 WindowFinder::FindMainWindowForProcess 的“主窗口”判定保持一致；
    //    这里一次遍历完成所有 PID 的主窗口选择（避免每 PID 重新 EnumWindows）。
    // ---------------------------------------------------------------------
    struct BestWindow {
        HWND hwnd = nullptr;
        std::wstring title;
        long long area = -1;
    };
    std::unordered_map<DWORD, BestWindow> bestByPid;
    for (const Item& w : out.windows) {
        if (w.pid == 0 || w.windowTitle.empty()) continue;
        if (!IsWindowVisible(w.hwnd)) continue;
        if (GetWindow(w.hwnd, GW_OWNER) != nullptr) continue; // 跳过对话框/弹出子窗口
        const LONG_PTR exStyle = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
        if ((exStyle & WS_EX_TOOLWINDOW) != 0) continue;

        long long area = 0;
        RECT rc{};
        if (GetClientRect(w.hwnd, &rc)) {
            area = static_cast<long long>(rc.right - rc.left) * static_cast<long long>(rc.bottom - rc.top);
        }
        if (area <= 0 && GetWindowRect(w.hwnd, &rc)) {
            area = static_cast<long long>(rc.right - rc.left) * static_cast<long long>(rc.bottom - rc.top);
        }
        if (area <= 0) continue;

        const auto it = bestByPid.find(w.pid);
        if (it == bestByPid.end() || area > it->second.area) {
            BestWindow bw;
            bw.hwnd = w.hwnd;
            bw.title = w.windowTitle;
            bw.area = area;
            bestByPid[w.pid] = std::move(bw);
        }
    }
    out.applications.reserve(bestByPid.size());
    for (const auto& kv : bestByPid) {
        const auto pi = pidToProcessIndex.find(kv.first);
        if (pi == pidToProcessIndex.end()) continue; // 窗口所属 PID 不在进程快照中：无法给出 exe/位数
        Item app = out.processes[pi->second];
        app.hwnd = kv.second.hwnd;
        app.windowTitle = kv.second.title;
        out.applications.push_back(std::move(app));
    }

    return out;
}

std::wstring ProcessEnumerator::CommonProcessesFilePath() {
    wchar_t exePath[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::wstring();
    std::wstring dir = util::DirectoryOf(std::wstring(exePath, n));
    if (dir.empty()) return std::wstring();
    if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    return dir + L"commonProcessesList.txt";
}

std::vector<std::wstring> ProcessEnumerator::BuiltinProcessBlacklist() {
    // 默认系统进程黑名单（全部小写）。只影响“进程”页的显示，不影响枚举结果。
    // NOTE：这是内置快照；如目标机器有特殊系统进程，可在 EXE 同目录放 commonProcessesList.txt 覆盖。
    return {
        L"system",
        L"system idle process",
        L"registry",
        L"memory compression",
        L"secure system",
        L"smss.exe",
        L"csrss.exe",
        L"wininit.exe",
        L"winlogon.exe",
        L"services.exe",
        L"lsass.exe",
        L"svchost.exe",
        L"fontdrvhost.exe",
        L"dwm.exe",
        L"spoolsv.exe",
        L"taskhostw.exe",
        L"searchindexer.exe",
        L"searchprotocolhost.exe",
        L"searchfilterhost.exe",
        L"wmiprvse.exe",
        L"msmpeng.exe",
        L"nissrv.exe",
        L"securityhealthservice.exe",
        L"sgrmbroker.exe",
        L"lsaiso.exe",
        L"sihost.exe",
        L"ctfmon.exe",
        L"runtimebroker.exe",
        L"dllhost.exe",
        L"conhost.exe",
        L"backgroundtaskhost.exe",
        L"applicationframehost.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"textinputhost.exe",
        L"audiodg.exe",
        L"systemsettingsbroker.exe",
        L"widgets.exe",
        L"widgetservice.exe",
    };
}

void ProcessEnumerator::LoadProcessBlacklist(std::vector<std::wstring>& outNames, bool& fromFile) {
    outNames = BuiltinProcessBlacklist();
    fromFile = false;

    const std::wstring path = CommonProcessesFilePath();
    if (path.empty()) return;
    std::vector<uint8_t> data;
    std::wstring error;
    if (!util::ReadAllBytes(path, data, error) || data.empty()) return; // 文件不存在/读失败：静默使用默认

    const std::wstring text = DecodeTextBytes(data);
    std::vector<std::wstring> entries;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find_first_of(L"\r\n", pos);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = util::Trim(text.substr(pos, end - pos));
        if (!line.empty() && line[0] != L'#') {
            // 容错：若某行写了完整路径，只取文件名部分。
            line = util::FileNameOf(line);
            if (!line.empty()) entries.push_back(util::ToLowerAscii(line));
        }
        if (end >= text.size()) break;
        pos = end + 1;
    }
    // NOTE：文件存在且含有效条目时“覆盖”内置默认（与“文件不存在就用内置默认”对应）；
    //       空文件/全是注释时回退内置默认，避免用户意外得到一个空的隐藏列表。
    if (!entries.empty()) {
        outNames = std::move(entries);
        fromFile = true;
    }
}

bool ProcessEnumerator::IsBlacklistedProcess(const std::wstring& exeName, const std::vector<std::wstring>& blacklist) {
    const std::wstring name = util::ToLowerAscii(util::Trim(util::FileNameOf(exeName)));
    if (name.empty()) return false;
    for (const std::wstring& raw : blacklist) {
        const std::wstring entry = util::ToLowerAscii(util::Trim(raw));
        if (entry.empty()) continue;
        if (name == entry) return true;
        if (name == entry + L".exe") return true; // 黑名单条目写成 "svchost" 时也匹配 svchost.exe
    }
    return false;
}

bool ProcessEnumerator::IsNoiseWindow(const Item& window) {
    // 系统杂窗口：按标题或类名精确匹配（不区分大小写）。只影响“窗口”页显示。
    static const wchar_t* const kNoiseNames[] = {
        L"Default IME",
        L"MSCTFIME UI",
        L"IME",
        L"GDI Window",
        L"DDE Server Window",
        L"DummyWindow",
        L"wglDummy",
        L"CTrayNotifyIcon Helper Window",
        L"MS_WebcheckMonitor",
        L"OleMainThreadWndClass",
        L"TaskListThumbnailWnd",
        L"ForegroundStaging",
    };
    for (const wchar_t* noise : kNoiseNames) {
        if (util::EqualsIgnoreCase(window.windowTitle, noise) || util::EqualsIgnoreCase(window.className, noise)) {
            return true;
        }
    }
    // 部分显卡驱动的 dummy 窗口类名带后缀（如 wglDummyWindow）：统一按前缀再挡一层。
    static const std::wstring kDummyPrefixLower = L"wgldummy";
    if (window.className.size() >= kDummyPrefixLower.size()) {
        const std::wstring head = util::ToLowerAscii(window.className.substr(0, kDummyPrefixLower.size()));
        if (head == kDummyPrefixLower) return true;
    }
    return false;
}

} // namespace processenum
