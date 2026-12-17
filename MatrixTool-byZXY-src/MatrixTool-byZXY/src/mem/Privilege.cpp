#include "mem/Privilege.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"

namespace privileges {

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return IsUserAdmin();
    }
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned);
    CloseHandle(token);
    if (!ok) return IsUserAdmin();
    return elevation.TokenIsElevated != 0;
}

bool IsUserAdmin() {
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    PSID adminGroup = nullptr;
    if (!AllocateAndInitializeSid(&ntAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                  0, 0, 0, 0, 0, 0, &adminGroup)) {
        return false;
    }
    BOOL isMember = FALSE;
    const BOOL ok = CheckTokenMembership(nullptr, adminGroup, &isMember);
    FreeSid(adminGroup);
    return ok != FALSE && isMember != FALSE;
}

bool EnableDebugPrivilege(std::wstring& detail) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        detail = L"请求 SeDebugPrivilege 失败：OpenProcessToken 失败（" +
                 util::FormatWin32Error(GetLastError()) + L"）";
        return false;
    }
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        detail = L"请求 SeDebugPrivilege 失败：LookupPrivilegeValue 失败（" +
                 util::FormatWin32Error(GetLastError()) + L"）";
        CloseHandle(token);
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    const DWORD err = GetLastError(); // 即使返回 TRUE，也可能因 ERROR_NOT_ALL_ASSIGNED 未生效
    CloseHandle(token);
    if (!ok || err == ERROR_NOT_ALL_ASSIGNED) {
        detail = L"请求 SeDebugPrivilege 未生效（当前令牌不具备该特权，通常因为未以管理员身份运行；" +
                 util::FormatWin32Error(err) + L"）";
        return false;
    }
    detail = L"SeDebugPrivilege 已启用";
    return true;
}

static std::wstring GetExecutablePath() {
    std::wstring buffer(1024, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
        if (n == 0) return std::wstring();
        if (n < buffer.size() - 1) {
            buffer.resize(n);
            return buffer;
        }
        if (buffer.size() >= 65536) return std::wstring();
        buffer.resize(buffer.size() * 2);
    }
}

bool RelaunchElevated(const std::wstring& configPath, std::wstring& error) {
    const std::wstring exePath = GetExecutablePath();
    if (exePath.empty()) {
        error = L"无法获取当前可执行文件路径";
        return false;
    }
    std::wstring args;
    if (!configPath.empty()) {
        args = L"--config \"" + configPath + L"\"";
    }
    HINSTANCE result = ShellExecuteW(nullptr, L"runas", exePath.c_str(), args.empty() ? nullptr : args.c_str(),
                                     nullptr, SW_SHOWNORMAL);
    const INT_PTR code = reinterpret_cast<INT_PTR>(result);
    if (code <= 32) {
        error = L"无法以管理员身份重启（可能取消了 UAC 提示，或提权被拒绝）：" +
                util::FormatWin32Error(static_cast<DWORD>(code));
        return false;
    }
    return true;
}

} // namespace privileges
