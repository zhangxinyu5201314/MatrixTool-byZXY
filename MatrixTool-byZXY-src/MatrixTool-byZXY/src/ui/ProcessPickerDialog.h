// 进程选择对话框（Cheat Engine 风格的三个 Tab：应用程序 / 进程 / 窗口）。
//
// 设计要点（NOTE）：
//   * 纯 Win32 程序化创建，不使用 .rc 对话框模板 / DialogBoxIndirectParam：
//     本工程没有资源脚本编译步骤，用“自建 WS_POPUP 窗口 + 禁用 owner + 本地消息循环 +
//     IsDialogMessage”模拟模态对话框；行为（Tab 焦点切换、Esc 取消、Enter 默认按钮）一致。
//   * 对话框不持有、不打开任何进程句柄：只做枚举与展示，确认后返回 {accepted, pid, lastTab}；
//     真正的附加由主窗口调用 AppController::attachByPid() 完成，句柄始终只归 MemoryReader 所有。
//   * 三 Tab 数据来源：
//       应用程序：ProcessEnumerator::applications（有可见主窗口 + 非空标题）
//       进程    ：ProcessEnumerator::processes（全部进程；可勾选“隐藏系统进程”）
//       窗口    ：ProcessEnumerator::windows（全部顶层窗口；隐藏系统杂窗口）
//   * 刷新策略：定时器 1500ms 只刷新当前 Tab 的列表；ListView 用 WM_SETREDRAW 包裹，
//     按 key 做差量（新增插入/消失删除/文本变化就地更新），不整表清空，尽量保留选中项与滚动位置。
//     NOTE：差量 key 对“应用程序/进程”用 PID；对“窗口”用 HWND（同一 PID 可以有多个窗口，
//     仅按 PID 无法区分行）。
//   * 过滤/黑名单只影响显示：Snapshot 保留完整枚举结果；过滤输入不重新枚举，只重算行并做差量。
//   * “隐藏系统进程”默认勾选，且只作用于“进程”页；黑名单来自 EXE 同目录 commonProcessesList.txt，
//     文件不存在/无有效条目时使用内置默认。
#pragma once

#include "common/WinCommon.h"
#include "mem/ProcessEnumerator.h"

#include <cstdint>
#include <string>
#include <vector>

struct ProcessPickerResult {
    bool accepted = false;   // 用户点“打开”/双击/手动 PID 确认 → true；取消/Esc/关窗 → false
    DWORD pid = 0;           // accepted 时为用户选中的 PID
    int lastTab = 0;         // 关闭时所在 Tab（0=应用程序 1=进程 2=窗口），用于写回 ui.pickerLastTab
};

class ProcessPickerDialog {
public:
    ProcessPickerDialog(HINSTANCE instance, HWND owner, int initialTab);
    ~ProcessPickerDialog();

    ProcessPickerDialog(const ProcessPickerDialog&) = delete;
    ProcessPickerDialog& operator=(const ProcessPickerDialog&) = delete;

    // 模态显示直到用户关闭。返回 false 表示窗口创建失败（error 为原因）；否则 result 必被填充。
    bool showModal(ProcessPickerResult& result, std::wstring& error);

    // “手动输入 PID…”小对话框（选择器右键菜单与主窗口“手动 PID…”次要入口共用）。
    // 接受十进制或 0x 前缀十六进制 PID（1..4294967295）；返回 true 时 outPid 有效。
    static bool PromptForPid(HWND owner, DWORD& outPid);

private:
    struct Row {
        uint64_t key = 0;          // 差量刷新键：应用程序/进程 = PID；窗口 = HWND
        DWORD pid = 0;             // 写进 ListView 的 lParam（选中后取 PID 用）
        std::wstring cells[4];     // 四列显示文本
        std::wstring sortKey;      // 预计算的小写排序键
    };

    struct LayoutItem {
        HWND hwnd = nullptr;
        int x = 0, y = 0, w = 0, h = 0; // 96 DPI 基准坐标
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool onCreate();
    void onDestroy();
    void onCommand(int id, int code, HWND ctrl);
    void onNotify(NMHDR* hdr);
    void onDpiChanged(int newDpi, const RECT* suggested);

    // 控件与布局
    HWND addControl(int id, int page, DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style,
                    int x, int y, int w, int h);
    HWND ctl(int id) const;
    int S(int v) const;
    void rebuildFont();
    void applyFontToAll();
    void placeAll();
    void initTabs();
    void initListColumns();
    void applyColumnWidths();
    void syncTabUi();
    HWND activeList() const;

    // 刷新与过滤
    void refreshNow(bool reloadBlacklist);   // 重新枚举 + 更新当前 Tab
    void applyCurrentSnapshot();             // 不重新枚举，只按当前过滤/黑名单重算当前 Tab 并差量更新
    std::vector<Row> buildRows(int tab) const;
    void applyRows(HWND list, std::vector<Row>& current, const std::vector<Row>& desired);
    bool insertRow(HWND list, int index, const Row& row);
    void updateRowTexts(HWND list, int index, const Row& oldRow, const Row& newRow);
    void updateStatusText(int tab, size_t shown);
    void setStatus(const std::wstring& text);

    // 交互
    void onTabChanged();
    void onFilterChanged();
    void onHideSystemChanged();
    void onListDoubleClick(int tab, int item);
    void onListRightClick(int tab);
    bool tryAcceptSelected();
    void acceptPid(DWORD pid);
    void cancelDialog();
    void closeDialog();
    void showListContextMenu();

    HINSTANCE instance_ = nullptr;
    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int dpi_ = 96;
    int activeTab_ = 0;
    bool done_ = false;
    bool accepted_ = false;
    DWORD resultPid_ = 0;

    // 常用控件句柄（ctl() 也可按 ID 取；这里保留成员便于事件里直接比较/操作）。
    HWND filterEdit_ = nullptr;
    HWND hideSystemChk_ = nullptr;
    HWND listHwnd_[3] = {nullptr, nullptr, nullptr}; // 0=应用程序 1=进程 2=窗口
    HWND statusLabel_ = nullptr;
    HWND openBtn_ = nullptr;
    HWND cancelBtn_ = nullptr;

    std::vector<LayoutItem> layoutItems_;
    std::vector<HWND> allControls_;
    std::vector<HWND> pageControls_[3]; // 各 Tab 专属控件（ListView；进程页另有“隐藏系统进程”勾选框）

    processenum::ProcessEnumerator enumerator_;
    processenum::Snapshot snapshot_;
    bool hasSnapshot_ = false;
    std::vector<std::wstring> processBlacklist_;
    bool blacklistFromFile_ = false;
    bool hideSystem_ = true;             // 默认隐藏系统进程
    std::wstring filterText_;

    // 三个 ListView 各自当前显示的行（与列表行一一对应），用于差量刷新。
    std::vector<Row> rowsByTab_[3];
};
