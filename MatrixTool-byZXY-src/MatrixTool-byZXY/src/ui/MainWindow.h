// 主窗口：纯 Win32 控件（标签页 + 编辑框 + 列表 + 日志），只负责参数收集/展示与用户交互。
// 业务全部委托给 AppController；本类不直接打开进程、不读内存、不做矩阵运算或绘制。
#pragma once

#include "app/AppController.h"
#include "app/AppUi.h"
#include "common/WinCommon.h"

#include <deque>
#include <string>
#include <vector>

class MainWindow final : public IAppUi {
public:
    explicit MainWindow(AppController& controller);
    ~MainWindow() override;

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool create(HINSTANCE instance, int showCommand);
    HWND hwnd() const { return hwnd_; }

private:
    struct LayoutItem {
        HWND hwnd = nullptr;
        int x = 0, y = 0, w = 0, h = 0; // 96 DPI 基准坐标（客户区）
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool onCreate();
    void onDestroy();
    void onCommand(int id, int code, HWND ctrl);
    void onNotify(NMHDR* hdr);
    void onDpiChanged(int newDpi, const RECT* suggested);
    void onHotkeyMessage(WPARAM action);
    void onTabChanged();

    // IAppUi
    void uiNotifyConfigLoaded() override;
    void uiNotifyCandidatesChanged() override;
    void uiNotifyActiveCandidate() override;
    void uiNotifyState() override;
    void uiNotifyLog(const std::wstring& line) override;
    bool uiConfirmUnofficialPlugin(const std::wstring& dllPath, const std::wstring& dllFileName,
                                   const std::wstring& signatureDetail) override;

    // 控件与布局
    HWND addControl(int id, int page, DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style,
                    int x, int y, int w, int h);
    HWND ctl(int id) const;
    int S(int v) const;
    void rebuildFont();
    void applyFontToAll();
    void placeAll();
    void updateTabPage();
    void initTabItems();
    void initCandidateColumns();
    void applyCandidateColumnWidths();
    void resizeToBaseClientAndCenter();
    void updateAutoEditState();

    // 数据同步
    void syncControlsFromConfig();
    void syncSourceList();
    void syncSourceEditorFromSelection();
    void rebuildCandidateList();
    void syncActiveCandidateInList();
    // 按控制器模块表与当前所选模块同步“模块”下拉框（签名未变时不动，避免每帧重建打断操作）。
    void syncModuleCombo();
    void refreshStateLabels();
    void syncPluginUi();        // 顶部状态条 + 插件下拉框 + 活动插件变化时重建设置面板
    void rebuildPluginPanel();  // 销毁旧插件设置面板并在容器内为当前活动插件重建
    void onPluginChanged();     // 插件下拉框切换：热切换活动校验器
    void appendLogLine(const std::wstring& line);
    void appendLogText(const std::wstring& message);

    // 控件读写
    std::wstring getText(int id) const;
    void setText(int id, const std::wstring& text);
    bool getChecked(int id) const;
    void setChecked(int id, bool checked);
    int getCurSel(int id) const;
    void setCurSel(int id, int sel);
    bool readIntEdit(int id, const wchar_t* label, int& out, std::wstring& error) const;
    bool readDoubleEdit(int id, const wchar_t* label, double& out, std::wstring& error) const;
    bool readUInt32NumberEdit(int id, const wchar_t* label, uint32_t& out, std::wstring& error) const;

    // 交互动作
    bool collectConfig(mtcfg::Config& draft, std::wstring& error) const;
    bool collectApplyAndSync(bool showErrors, std::wstring* errorOut = nullptr);
    bool applyDraft(mtcfg::Config& draft, const wchar_t* errorTitle);
    void onPickProcess();      // “选择进程…”按钮：打开 ProcessPickerDialog，确认后按 PID 附加
    void onManualPid();        // “手动 PID…”次要入口
    void onModuleChanged();    // 模块下拉框切换：改地址解析基址
    void onDetach();
    void onSourceAdd();
    void onSourceUpdate();
    void onSourceDelete();
    void onShowOverlay();
    void onHideOverlay();
    void onImport();
    void onPasteCt();          // “粘贴”：打开 CT 粘贴对话框，识别后追加到候选列表
    void onAddCandidate();
    void onClearCandidates();
    void onJumpSelected();
    void onCandidateDoubleClick(int index);
    void onOpenLogViewer();    // “日志 / 最近错误…”：LogViewerDialog（错误快照列表/全文/导出/打开日志目录）
    void restartTimer();
    void showErrorBox(const wchar_t* title, const std::wstring& message) const;

    AppController& controller_;
    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int dpi_ = 96;
    int activeTab_ = 0;

    std::vector<LayoutItem> layoutItems_;
    std::vector<HWND> allControls_;
    std::vector<HWND> pageControls_[3];
    std::deque<std::wstring> logLines_;
    bool syncingList_ = false;
    bool updatingModuleCombo_ = false;   // 程序化重建“模块”下拉框时屏蔽 CBN_SELCHANGE
    std::wstring moduleComboSignature_;  // 下拉框内容签名：仅在附加状态/所选模块/模块表变化时重建
    // DLL 插件 UI（设置页插件分组 / 顶部状态条）
    bool updatingPluginCombo_ = false;
    std::wstring pluginComboSignature_;
    std::wstring pluginPanelShownId_;    // 上次为其构建面板的活动插件 id（哨兵值表示尚未构建）
    HWND pluginPanelHost_ = nullptr;     // “设置”页插件面板容器（IDC_PLUGIN_PANEL）
    HWND pluginPanelHwnd_ = nullptr;     // 插件返回的面板 HWND（可等于容器）
    std::wstring pluginPanelPluginId_;   // pluginPanelHwnd_ 所属插件 id
};
