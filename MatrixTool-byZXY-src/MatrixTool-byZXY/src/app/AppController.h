// 主控：GUI 与各模块之间的唯一协调者。
// 负责配置、附加/断开、候选导入、定时读取→投影→图元收集→覆盖层渲染的状态机。
//
// 线程模型（NOTE）：
//   * 全部工作都在 UI 线程：GUI 消息、低级键盘钩子回调、定时器、内存读取、投影、GDI+ 绘制。
//   * 因此无需给 MemoryReader/OverlayWindow 加锁；钩子回调只 PostMessage，不做重活。
//   * 代价是 4K 全屏 UpdateLayeredWindow 偶尔会占用数毫秒 UI 时间；本工具用“图元未变化则跳过
//     重绘”把静止时的开销降到接近零。若未来要支持插件里的重算法，再把 validate/render 拆到
//     工作线程（进程句柄仍只归 MemoryReader 所有）。
#pragma once

#include "algorithm/AntennaValidator.h"
#include "algorithm/PrimitiveCollector.h"
#include "app/AppUi.h"
#include "candidates/CandidateManager.h"
#include "config/Config.h"
#include "input/HotkeyManager.h"
#include "mem/MemoryReader.h"
#include "mem/WindowFinder.h"
#include "plugin/PluginManager.h"
#include "render/OverlayWindow.h"

#include <cstdint>
#include <string>
#include <vector>

class AppController {
public:
    explicit AppController(std::wstring configPath);
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    // 由 MainWindow 在控件创建完成后调用：绑定 UI、通知窗口，并冲刷启动期日志。
    void setUi(IAppUi* ui, HWND hwnd);

    // 读取 %APPDATA% 配置（不存在则生成默认文件），并记录启动日志。失败不抛异常。
    void loadConfigOnStartup(std::wstring& startupMessage, bool& warning);

    const mtcfg::Config& config() const { return config_; }
    const CandidateManager& candidates() const { return candidates_; }
    const std::wstring& configPath() const { return configPath_; }

    // 校验并应用配置（候选地址列表以 CandidateManager 为准，会被同步覆盖），写盘；
    // 热键/校验器样式立即生效；覆盖层显示中会立刻 tick 重绘。
    bool applyConfig(const mtcfg::Config& newConfig, std::wstring& error);

    bool attach(std::wstring& error);
    // 按 PID 附加（进程选择器主路径）。真正的 OpenProcess 在 MemoryReader::attachByPid 内，
    // 本方法只负责：停旧覆盖层 -> 附加 -> 枚举模块 -> 默认选主 exe 模块 -> 重新解析候选 -> 通知 UI。
    bool attachByPid(uint32_t pid, std::wstring& error);
    void detach();
    bool isAttached() const { return memory_.isAttached(); }

    // 已附加进程的模块表（供主窗口“模块”下拉框）。
    const std::vector<memory::ModuleInfo>& modules() const { return memory_.modules(); }
    // 主 exe 模块（进程选择器附加后默认选中的模块）；未附加时为 false。
    bool mainModule(memory::ModuleInfo& out) const;
    // 当前所选模块（地址解析基址）；未附加/未选时为 false。
    bool selectedModule(memory::ModuleInfo& out) const;
    // 切换当前所选模块：写入 config.process.moduleName，重新解析候选；覆盖层显示中立即重绘。
    bool setActiveModule(const std::wstring& moduleName, std::wstring& error);

    // 进程选择器上次所在 Tab（config.ui.pickerLastTab）的记忆与保存。
    int pickerLastTab() const { return config_.ui.pickerLastTab; }
    void rememberPickerTab(int tab);

    // ---- DLL 插件（校验器） ----
    struct PluginViewItem {
        std::wstring id;          // "builtin.antenna" 或 DLL 插件的 getInfo().id
        std::wstring displayName; // 下拉框显示文本
        bool builtin = false;
        bool official = false;    // 官方签名（内置固定视为官方）
        bool active = false;      // 当前活动
        bool faulted = false;     // validate 崩溃后已禁用
    };
    // 顶部状态文本：“插件已加载 · X官方 · Y第三方”（按数量省略；总数为 0 时返回空串）。
    std::wstring pluginStatusText() const { return plugins_.statusText(); }
    // 内置 + 已加载 DLL 插件列表（供“设置”页插件下拉框/热切换）。
    std::vector<PluginViewItem> pluginList() const;
    std::wstring activePluginId() const { return activePluginId_; }
    // 热切换活动校验器（"builtin.antenna" 或已加载且可用的插件 id）；写回配置并立即重绘。
    bool setActivePlugin(const std::wstring& id, std::wstring& error);
    // 可选 UI 扩展：为当前活动插件创建设置面板（在 parentHwnd 容器内）；无/失败返回 nullptr。
    void* createActivePluginPanel(void* parentHwnd);
    // 销毁某个插件的设置面板（pluginId 为创建时的插件 id；内置/空返回）。
    void destroyPluginPanel(const std::wstring& pluginId, void* panelHwnd);

    bool showOverlay(std::wstring& error);
    void hideOverlay();
    bool isOverlayVisible() const { return overlayVisible_; }

    // 导入候选文件；append=true 追加到现有列表，false 替换。成功时 summary 为统计信息。
    bool importCandidates(const std::wstring& path, bool append, std::wstring& summary, std::wstring& error);
    // 从粘贴的 CT 表文本解析地址并“追加”到候选列表（仅支持 CT XML；失败给明确错误）。
    bool importCandidatesFromCtText(const std::wstring& text, std::wstring& summary, std::wstring& error);
    bool addCandidate(const std::wstring& spec, std::wstring& error);
    void clearCandidates();
    bool jumpToCandidate(size_t index, std::wstring& error);

    // 定时器/热键触发的刷新入口；覆盖层未显示时直接返回。
    void tick();
    void handleHotkey(input::HotkeyAction action);

    // 是否已安排“以管理员身份重启后退出当前实例”（自动修复 RelaunchAsAdmin 成功后为 true）；
    // 主窗口据此避免在提权重启提示后再弹一次“附加失败”错误框。
    bool relaunchPending() const { return relaunchScheduled_; }

    // 手动触发一次错误分析/快照（给 UI 或未来调用方用；当前主要由内部错误路径调用）。
    // 返回 true 表示本次确实新建了错误快照（未命中“同键去重”）。
    bool reportErrorAndAnalyze(const std::wstring& errorText, const std::wstring& errorKey,
                               const std::wstring& trigger, const std::wstring& extraEvidence = L"",
                               bool allowAutoFix = true, const std::wstring& autoFixNoteOverride = L"");

    // 窗口销毁前调用：停止覆盖层/钩子，解绑 UI（不保存配置）。
    void onUiClosing();
    // 进程退出前调用：确保停止渲染、断开进程并保存配置（幂等）。
    void shutdown();

    // 状态文本（供 GUI 刷新标签）。
    std::wstring connectionText() const;
    // 只读进程显示："AIpolu.exe (PID 13996, 64位)"；未附加返回 "未附加"。
    std::wstring attachProcessText() const;
    const std::wstring& runtimeText() const { return runtimeText_; }
    std::wstring candidateSummary() const;

private:
    struct EntityReadResult {
        std::vector<MtEntity> entities;
        std::wstring error;
        size_t failedSources = 0;
        size_t totalSources = 0;
    };

    void loadPlugins(); // 主窗口创建后调用一次：扫描 DLL、确认非官方、解析活动插件（失败回退内置并改写配置）
    void resolveAllCandidates();
    void syncConfigCandidates();
    bool saveConfig();
    // attach()/attachByPid() 共用：附加成功后的状态复位、默认选主 exe 模块、写回配置、候选解析。
    bool finishAttach();
    void clearSelectedModule();
    // 传给 AddressResolver：非空时所有“模块名+偏移”一律使用该模块基址（nullptr 表示按表达式模块名）。
    const memory::ModuleInfo* selectedModulePtr() const { return hasSelectedModule_ ? &selectedModule_ : nullptr; }
    bool startupUsedFallback_ = false; // 配置解析失败回退默认值：未发生修改时退出不覆盖原文件
    bool configDirty_ = false;
    bool relaunchPrompted_ = false;    // 本次会话已询问过提权重启（避免反复弹框/死循环）
    bool relaunchScheduled_ = false;   // 已成功启动管理员新实例，当前实例即将退出
    std::wstring lastConfigErrorKey_;  // 最近一次配置保存错误的去重键（保存成功后清除恢复标记）
    void log(const std::wstring& message);
    void notifyState();
    void notifyCandidates();
    void notifyActive();
    void notifyConfig();
    void publishRuntime(const std::wstring& text, const std::wstring& error);
    void stopOverlayInternal(bool logStopped);
    EntityReadResult readEntities();
    bool ensureOverlayWindow(std::wstring& error);

    // ---- 日志证据 / 规则归因 / 安全自动修复 ----
    // 安全自动修复动作（只针对工具自身配置/权限/目录；绝不写目标内存/注入/改矩阵）：
    bool autoFixEnsureConfigFile(std::wstring& error);   // 配置目录/文件不存在 → 创建目录并重试保存/生成默认配置
    bool autoFixRepairConfigBackup(std::wstring& error); // 配置格式错误 → 备份 config.bak + 写回修正版
    bool autoFixRelaunchAsAdmin(std::wstring& error);    // 权限不足 → 弹框询问 + runas 重启
    void logConfigEvent(const wchar_t* action, const std::wstring& path, bool ok, DWORD lastErr,
                        const std::wstring& note);

    std::wstring configPath_;
    mtcfg::Config config_;
    CandidateManager candidates_;
    memory::MemoryReader memory_;
    memory::ModuleInfo selectedModule_{};   // 当前所选模块（模块下拉框），地址解析的基址来源
    bool hasSelectedModule_ = false;
    OverlayWindow overlay_;
    input::HotkeyManager hotkeys_;
    input::HotkeyBindings hotkeyBindings_;
    AntennaValidator builtinValidator_;   // 内置官方校验器（AntennaValidator，id="builtin.antenna"）
    plugin::PluginManager plugins_;       // DLL 插件加载器（不拥有内置校验器）
    IValidator* activeValidator_ = nullptr; // 当前活动校验器：指向内置或已加载 DLL 插件（非拥有指针）
    std::wstring activePluginId_ = L"builtin.antenna"; // 当前活动校验器 id（用于 UI/热切换/崩溃回退）
    PrimitiveCollector collector_;

    IAppUi* ui_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<std::wstring> pendingLogs_;

    bool overlayVisible_ = false;
    HWND targetHwnd_ = nullptr;
    std::wstring runtimeText_ = L"未显示覆盖层";
    std::wstring lastPublishedError_;
    std::vector<MtPrimitive> lastRenderedLines_;
    windowutil::ClientRectScreen lastRenderedRect_;
    bool layerHasContent_ = false; // 最近一次提交给分层窗口的内容是否可能包含图元
    bool forceRender_ = true;
    bool shutdownDone_ = false;
};
