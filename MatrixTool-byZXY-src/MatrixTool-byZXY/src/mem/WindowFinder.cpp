#include "mem/WindowFinder.h"

namespace windowutil {

namespace {

struct EnumContext {
    DWORD pid = 0;
    HWND best = nullptr;
    long long bestArea = 0;
};

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    EnumContext* ctx = reinterpret_cast<EnumContext*>(lParam);
    DWORD windowPid = 0;
    GetWindowThreadProcessId(hwnd, &windowPid);
    if (windowPid != ctx->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE; // 跳过对话框/弹出子窗口
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) return TRUE;

    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    const long long w = static_cast<long long>(rc.right - rc.left);
    const long long h = static_cast<long long>(rc.bottom - rc.top);
    if (w <= 0 || h <= 0) return TRUE;
    const long long area = w * h;
    if (area > ctx->bestArea) {
        ctx->bestArea = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

} // namespace

HWND FindMainWindowForProcess(DWORD pid) {
    EnumContext ctx;
    ctx.pid = pid;
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

bool GetClientRectScreen(HWND hwnd, ClientRectScreen& out) {
    if (hwnd == nullptr || !IsWindow(hwnd)) return false;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return false;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    POINT tl{0, 0};
    if (!ClientToScreen(hwnd, &tl)) return false;
    out.x = tl.x;
    out.y = tl.y;
    out.width = w;
    out.height = h;
    return true;
}

} // namespace windowutil
