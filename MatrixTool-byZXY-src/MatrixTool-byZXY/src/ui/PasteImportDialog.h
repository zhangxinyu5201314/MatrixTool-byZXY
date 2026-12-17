// =============================================================================
//  PasteImportDialog  --  “候选矩阵 → 粘贴 CT 表”模态大对话框
// -----------------------------------------------------------------------------
//  打开时自动读取系统剪贴板（CF_UNICODETEXT，失败回退 CF_TEXT）填入多行文本框；
//  按钮：[识别]（调用 onIdentify(text, error)：成功则关闭；失败在状态栏显示错误并保持打开）
//        [取消]（直接关闭，不导入）。
//  仅解析 CT 表（XML）文本；解析/导入逻辑由调用方（AppController）提供，本类只负责界面与文本。
// =============================================================================
#pragma once

#include "common/WinCommon.h"

#include <functional>
#include <string>
#include <vector>

class PasteImportDialog {
public:
    using IdentifyFn = std::function<bool(const std::wstring& text, std::wstring& error)>;

    PasteImportDialog(HINSTANCE instance, HWND owner, IdentifyFn onIdentify);
    ~PasteImportDialog();

    PasteImportDialog(const PasteImportDialog&) = delete;
    PasteImportDialog& operator=(const PasteImportDialog&) = delete;

    // 返回 true = 点击“识别”且导入成功；false = 取消/关闭（errorOut 为空）或窗口创建失败（errorOut 非空）。
    bool showModal(std::wstring& errorOut);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    bool onCreate();
    void onDestroy();
    void onCommand(int id, int code);
    void onDpiChanged(int newDpi, const RECT* suggested);
    void rebuildFont();
    void applyFontToAll();
    void placeAll();
    void setStatus(const std::wstring& text);
    HWND addControl(DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style, int x, int y, int w,
                    int h, int id);
    int S(int v) const { return MulDiv(v, dpi_, 96); }

    struct LayoutItem {
        HWND hwnd = nullptr;
        int x = 0, y = 0, w = 0, h = 0;
    };
    std::vector<LayoutItem> layoutItems_;

    HINSTANCE instance_ = nullptr;
    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HWND status_ = nullptr;
    HWND identifyBtn_ = nullptr;
    HWND cancelBtn_ = nullptr;
    HFONT font_ = nullptr;
    int dpi_ = 96;
    bool done_ = false;
    bool accepted_ = false;
    IdentifyFn onIdentify_;
};
