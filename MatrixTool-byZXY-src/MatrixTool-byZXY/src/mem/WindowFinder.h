// 查找目标进程的主窗口，以及把客户区矩形换算为屏幕物理像素坐标。
#pragma once

#include "common/WinCommon.h"

namespace windowutil {

struct ClientRectScreen {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool valid() const { return width > 0 && height > 0; }
};

inline bool operator==(const ClientRectScreen& a, const ClientRectScreen& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
inline bool operator!=(const ClientRectScreen& a, const ClientRectScreen& b) {
    return !(a == b);
}

// 枚举该 PID 的可见、无 owner、非 WS_EX_TOOLWINDOW 的顶层窗口，取客户区面积最大者。
// NOTE：多窗口游戏/启动器可能选错窗口；当前不提供手动选择窗口的配置项。
HWND FindMainWindowForProcess(DWORD pid);

// 客户区左上角屏幕坐标 + 客户区宽高（按当前进程 DPI 感知上下文返回物理像素）。
bool GetClientRectScreen(HWND hwnd, ClientRectScreen& out);

} // namespace windowutil
