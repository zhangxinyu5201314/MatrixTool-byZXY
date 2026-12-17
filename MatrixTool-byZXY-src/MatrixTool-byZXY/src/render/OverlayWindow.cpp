#include "render/OverlayWindow.h"
#include "common/StringUtil.h"

#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

namespace {

const wchar_t* kOverlayClass = L"MatrixTool-byZXYOverlayWindow";
bool g_overlayClassRegistered = false;

// Liang-Barsky 线段裁剪到 [0,w]×[0,h]（投影空间像素）。线段完全在外返回 false。
bool ClipLine(double& x1, double& y1, double& x2, double& y2, double w, double h) {
    const double dx = x2 - x1;
    const double dy = y2 - y1;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {x1, w - x1, y1, h - y1};
    double t0 = 0.0;
    double t1 = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0) return false;
        } else {
            const double r = q[i] / p[i];
            if (p[i] < 0.0) {
                if (r > t1) return false;
                if (r > t0) t0 = r;
            } else {
                if (r < t0) return false;
                if (r < t1) t1 = r;
            }
        }
    }
    if (t0 > t1) return false;
    const double nx1 = x1 + t0 * dx;
    const double ny1 = y1 + t0 * dy;
    const double nx2 = x1 + t1 * dx;
    const double ny2 = y1 + t1 * dy;
    x1 = nx1;
    y1 = ny1;
    x2 = nx2;
    y2 = ny2;
    return true;
}

BYTE ToByte(float v) {
    if (!(v > 0.0f)) return 0; // 同时挡住 NaN
    if (v >= 1.0f) return 255;
    return static_cast<BYTE>(v * 255.0f + 0.5f);
}

} // namespace

OverlayWindow::~OverlayWindow() {
    destroy();
}

bool OverlayWindow::create(HINSTANCE instance, std::wstring& error) {
    if (hwnd_ != nullptr) return true;
    if (instance == nullptr) {
        error = L"OverlayWindow::create 缺少 HINSTANCE";
        return false;
    }
    instance_ = instance;
    if (!g_overlayClassRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW; // 纯展示窗口，不接收输入/消息
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kOverlayClass;
        const ATOM atom = RegisterClassExW(&wc);
        if (atom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            error = L"注册覆盖层窗口类失败：" + util::FormatWin32Error(GetLastError());
            return false;
        }
        g_overlayClassRegistered = true;
    }

    const DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(exStyle, kOverlayClass, L"MatrixTool-byZXYOverlay", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                           instance, nullptr);
    if (hwnd_ == nullptr) {
        error = L"创建覆盖层窗口失败（WS_EX_LAYERED 是否受支持？）：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    shown_ = false;
    return true;
}

void OverlayWindow::releaseBackBuffer() {
    if (memDC_ != nullptr) {
        if (prevBitmap_ != nullptr) {
            SelectObject(memDC_, prevBitmap_);
            prevBitmap_ = nullptr;
        }
        DeleteDC(memDC_);
        memDC_ = nullptr;
    }
    if (dib_ != nullptr) {
        DeleteObject(dib_);
        dib_ = nullptr;
    }
    bits_ = nullptr;
    width_ = 0;
    height_ = 0;
}

void OverlayWindow::destroy() {
    releaseBackBuffer();
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    shown_ = false;
}

bool OverlayWindow::ensureBackBuffer(int width, int height, std::wstring& error) {
    if (width <= 0 || height <= 0) {
        error = L"覆盖层尺寸无效";
        return false;
    }
    // 防 32 位乘法溢出；正常屏幕不会接近此上限。
    if (width > 32768 || height > 32768) {
        error = L"目标客户区尺寸过大（" + std::to_wstring(width) + L"×" + std::to_wstring(height) +
                L"），超过覆盖层上限 32768×32768";
        return false;
    }
    if (memDC_ != nullptr && width_ == width && height_ == height) return true;
    releaseBackBuffer();

    memDC_ = CreateCompatibleDC(nullptr);
    if (memDC_ == nullptr) {
        error = L"CreateCompatibleDC 失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // 负数 = top-down DIB，bits_ 指向第一行
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    dib_ = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib_ == nullptr || bits == nullptr) {
        const DWORD err = GetLastError();
        releaseBackBuffer();
        error = L"CreateDIBSection 失败：" + util::FormatWin32Error(err);
        return false;
    }
    prevBitmap_ = static_cast<HBITMAP>(SelectObject(memDC_, dib_));
    if (prevBitmap_ == nullptr || prevBitmap_ == HGDI_ERROR) {
        prevBitmap_ = nullptr;
        const DWORD err = GetLastError();
        releaseBackBuffer();
        error = L"SelectObject(DIB) 失败：" + util::FormatWin32Error(err);
        return false;
    }
    bits_ = bits;
    width_ = width;
    height_ = height;
    std::memset(bits_, 0, static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4u);
    return true;
}

bool OverlayWindow::setTargetRect(const windowutil::ClientRectScreen& rect, std::wstring& error) {
    if (hwnd_ == nullptr) {
        error = L"覆盖层窗口尚未创建";
        return false;
    }
    if (!rect.valid()) {
        error = L"目标客户区矩形为空";
        return false;
    }
    const bool sizeChanged = (rect.width != width_ || rect.height != height_);
    if (sizeChanged) {
        if (!ensureBackBuffer(rect.width, rect.height, error)) return false;
    }
    left_ = rect.x;
    top_ = rect.y;
    rect_ = rect;

    // 始终置于 topmost 带顶部；不激活，不抢游戏焦点。
    const BOOL ok = SetWindowPos(hwnd_, HWND_TOPMOST, rect.x, rect.y, rect.width, rect.height,
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!ok) {
        error = L"SetWindowPos(覆盖层) 失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    shown_ = true;
    if (sizeChanged) {
        // 新尺寸的后备缓冲已清零；立刻提交一帧透明内容，避免在首次 render 之前显示未初始化数据。
        std::wstring clearError;
        if (!clear(clearError)) {
            error = clearError;
            return false;
        }
    }
    return true;
}

void OverlayWindow::hideWindow() {
    if (hwnd_ != nullptr && shown_) {
        ShowWindow(hwnd_, SW_HIDE);
    }
    shown_ = false;
}

bool OverlayWindow::drawAndPresent(const std::vector<MtPrimitive>* lines, std::wstring& error) {
    if (hwnd_ == nullptr || memDC_ == nullptr || bits_ == nullptr || width_ <= 0 || height_ <= 0) {
        error = L"覆盖层后备缓冲不可用";
        return false;
    }

    // GDI+ Bitmap 直接包装 DIB 像素内存，不复制；PixelFormat32bppPARGB 让 GDI+ 输出预乘结果。
    {
        Bitmap bmp(width_, height_, width_ * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits_));
        if (bmp.GetLastStatus() != Ok) {
            error = L"GDI+ 包装后备位图失败";
            return false;
        }
        Graphics g(&bmp);
        if (g.GetLastStatus() != Ok) {
            error = L"GDI+ 创建绘图上下文失败";
            return false;
        }
        g.SetCompositingMode(CompositingModeSourceOver);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.Clear(Color(0, 0, 0, 0));

        if (lines != nullptr) {
            const double w = static_cast<double>(width_);
            const double h = static_cast<double>(height_);
            for (const MtPrimitive& p : *lines) {
                // 渲染器只处理线段；其他图元类型即使误入也会被忽略。
                if (p.type != MT_PRIMITIVE_LINE) continue;
                double x1 = p.x1;
                double y1 = p.y1;
                double x2 = p.x2;
                double y2 = p.y2;
                if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) continue;
                if (!ClipLine(x1, y1, x2, y2, w, h)) continue;
                if (std::fabs(x2 - x1) < 1e-6 && std::fabs(y2 - y1) < 1e-6) continue; // 零长度线段不可见

                const BYTE a = ToByte(p.a);
                if (a == 0) continue;
                const BYTE r = ToByte(p.r);
                const BYTE g8 = ToByte(p.g);
                const BYTE b = ToByte(p.b);
                float thickness = p.thickness;
                if (!std::isfinite(thickness) || thickness <= 0.0f) thickness = 1.0f;
                thickness = std::max(0.1f, std::min(64.0f, thickness));

                Pen pen(Color(a, r, g8, b), thickness);
                pen.SetStartCap(LineCapFlat);
                pen.SetEndCap(LineCapFlat);
                g.DrawLine(&pen, static_cast<REAL>(x1), static_cast<REAL>(y1), static_cast<REAL>(x2),
                           static_cast<REAL>(y2));
            }
        }
    } // Graphics 析构，保证所有绘制已写入 bits_

    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    POINT dst{left_, top_};
    POINT src{0, 0};
    SIZE size{width_, height_};
    if (!UpdateLayeredWindow(hwnd_, nullptr, &dst, &size, memDC_, &src, 0, &blend, ULW_ALPHA)) {
        error = L"UpdateLayeredWindow 失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }
    return true;
}

bool OverlayWindow::render(const std::vector<MtPrimitive>& lines, std::wstring& error) {
    return drawAndPresent(&lines, error);
}

bool OverlayWindow::clear(std::wstring& error) {
    return drawAndPresent(nullptr, error);
}
