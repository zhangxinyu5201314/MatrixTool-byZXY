// 管理员检测、SeDebugPrivilege、以管理员身份重启。
#pragma once

#include <string>

namespace privileges {

// 当前进程令牌是否已提升（TokenElevation == TokenElevationFull）。
bool IsProcessElevated();
// 当前令牌是否属于内置 Administrators 组（UAC 过滤令牌下也可能为 true）。
bool IsUserAdmin();

// 在 OpenProcess 之前调用：请求启用 SeDebugPrivilege。
// 成功返回 true 并把 detail 写为说明；失败返回 false，detail 写原因。
bool EnableDebugPrivilege(std::wstring& detail);

// 通过 ShellExecuteW("runas") 以管理员身份重启自身，并传递 --config "<configPath>"。
// 成功返回 true（调用方应退出当前实例）；失败/用户取消返回 false 并写 error。
bool RelaunchElevated(const std::wstring& configPath, std::wstring& error);

} // namespace privileges
