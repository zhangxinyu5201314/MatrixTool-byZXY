// 日志查看器（只读、简单）：
//   * 列出 <exe目录>/logs/errors 下最近的错误快照（时间 + 错误摘要 + 归因）；
//   * 选中一条即在下方只读文本框中显示快照全文（错误原文 + 关联事件 ID + 归因/依据/建议 +
//     自动修复结果 + 判定时刻原始证据 + [T-1000ms, T] 日志切片）；
//   * “导出日志…”把 full.log*、actions.log、errors/*.log 打成 ZIP（Logger::exportLogsZip）；
//   * “打开日志目录”直接打开 <exe目录>/logs。
//
// 实现说明（NOTE）：与进程选择器一致，采用程序化模态窗口（无 .rc 对话框模板）：
// WS_POPUP + 禁用 owner + 本地消息循环 + IsDialogMessageW；跟随 Per-Monitor DPI。
#pragma once

#include "common/WinCommon.h"

#include <string>
#include <vector>

class LogViewerDialog {
public:
    LogViewerDialog(HINSTANCE instance, HWND owner);
    ~LogViewerDialog();

    LogViewerDialog(const LogViewerDialog&) = delete;
    LogViewerDialog& operator=(const LogViewerDialog&) = delete;

    // 模态显示直到关闭；返回 false 表示创建失败（error 为原因）。
    bool showModal(std::wstring& error);

private:
    struct Entry {
        std::wstring filePath;
        std::wstring timeText;
        std::wstring errorSummary;
        std::wstring diagnosis;
    };
    struct LayoutItem {
        HWND hwnd = nullptr;
        int x = 0, y = 0, w = 0, h = 0; // 96 DPI 基准坐标
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool onCreate();
    void onDestroy();
    void onCommand(int id, int code);
    void onNotify(NMHDR* hdr);
    void onDpiChanged(int newDpi, const RECT* suggested);

    HWND addControl(int id, DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style, int x, int y,
                    int w, int h);
    HWND ctl(int id) const;
    int S(int v) const;
    void rebuildFont();
    void applyFontToAll();
    void placeAll();
    void initListColumns();
    void applyColumnWidths();

    bool reloadEntries();                    // 重新扫描 errors 目录并填充列表
    void showSelectedSnapshot();             // 显示选中快照全文
    void openLogDirectory();
    void exportLogs();
    std::wstring readTextFile(const std::wstring& path) const;
    void setStatus(const std::wstring& text);

    HINSTANCE instance_ = nullptr;
    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int dpi_ = 96;
    bool done_ = false;

    HWND list_ = nullptr;
    HWND textEdit_ = nullptr;
    HWND statusLabel_ = nullptr;
    HWND refreshBtn_ = nullptr;
    HWND openDirBtn_ = nullptr;
    HWND exportBtn_ = nullptr;
    HWND closeBtn_ = nullptr;

    std::vector<LayoutItem> layoutItems_;
    std::vector<HWND> allControls_;
    std::vector<Entry> entries_;
};
