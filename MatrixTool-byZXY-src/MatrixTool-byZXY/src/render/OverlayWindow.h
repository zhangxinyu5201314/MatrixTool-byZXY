// 透明置顶覆盖层：只负责把 MtPrimitive 线段画到分层窗口上，不做任何算法或内存读取。
//
// 实现要点：
//   * 窗口扩展样式：WS_EX_LAYERED | WS_EX_TRANSPARENT（鼠标穿透）| WS_EX_TOPMOST |
//     WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE（不抢焦点）。
//   * 后备缓冲为 32 位 top-down DIB（BGRA，预乘 alpha）；用 GDI+ 在
//     PixelFormat32bppPARGB 包装位图上抗锯齿画线，再 UpdateLayeredWindow(ULW_ALPHA) 上屏。
//   * 只支持 MT_PRIMITIVE_LINE；其他类型由 PrimitiveCollector 提前过滤。
//
// 已知限制（NOTE）：
//   * 独占全屏（exclusive fullscreen）DirectX 游戏通常会盖住分层窗口，请使用无边框/窗口化模式。
//   * 目标窗口若被 Windows 进行 DPI 虚拟化（旧式 DPI-unaware 程序且被系统缩放），
//     GetClientRect/ClientToScreen 的物理像素可能与视觉位置有偏差；本工具针对 DPI-aware 目标。
#pragma once

#include "common/WinCommon.h"
#include "matrix_tool_sdk.h"
#include "mem/WindowFinder.h"

#include <string>
#include <vector>

class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow();

    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    bool create(HINSTANCE instance, std::wstring& error);
    void destroy();

    // 覆盖到目标客户区屏幕矩形（物理像素）；尺寸变化时重建后备缓冲并清空为全透明。
    // 内部会 SetWindowPos(HWND_TOPMOST, ..., SWP_SHOWWINDOW)，不激活窗口。
    bool setTargetRect(const windowutil::ClientRectScreen& rect, std::wstring& error);

    // 临时隐藏（目标最小化时）；下次 setTargetRect 会重新显示并保留/重建内容。
    void hideWindow();

    // 画一帧线段并 UpdateLayeredWindow。
    bool render(const std::vector<MtPrimitive>& lines, std::wstring& error);
    // 清空为全透明（出错时清掉旧天线，避免过期图元误导肉眼判断）。
    bool clear(std::wstring& error);

    bool isShown() const { return shown_; }
    HWND hwnd() const { return hwnd_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    bool ensureBackBuffer(int width, int height, std::wstring& error);
    void releaseBackBuffer();
    bool drawAndPresent(const std::vector<MtPrimitive>* lines, std::wstring& error);

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HBITMAP prevBitmap_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    int left_ = 0;
    int top_ = 0;
    bool shown_ = false;
    windowutil::ClientRectScreen rect_;
};
