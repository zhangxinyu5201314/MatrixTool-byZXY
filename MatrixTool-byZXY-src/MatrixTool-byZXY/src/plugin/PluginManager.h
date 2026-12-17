// =============================================================================
//  PluginManager  --  DLL 插件加载器（扫描 / 加载 / 内嵌签名识别 / SEH 保护 / 卸载 / 热切换）
// -----------------------------------------------------------------------------
//  插件目录：<exe目录>\plugins\*.dll（另可配置 plugin.extraDir 额外目录）。
//  单个 DLL 加载流程：
//    1) VerifyEmbeddedSignatureFile：校验尾部内嵌签名（官方直接加载；未签名/验签失败 →
//       调用 ConfirmUnofficialFn 由用户选择，每次启动都询问、不记忆）；
//    2) LoadLibraryExW(LOAD_WITH_ALTERED_SEARCH_PATH)；
//    3) GetProcAddress 取 MtCreateValidator / MtDestroyValidator（可选 MtCreateSettingsPanel /
//       MtDestroySettingsPanel）；
//    4) MtCreateValidator(MT_SDK_VERSION) → getInfo 校验（structSize/sdkVersion 主版本/ABI/id/重复）→ initialize；
//    5) 注册到 entries_。任一步失败：记录日志（Logger，来源 PLUGIN）并跳过，继续其它 DLL。
//  活动插件：由 AppController 依据 config.plugin.active 解析；找不到/禁用 → 回退内置 AntennaValidator。
//  validate 崩溃：由 PluginManager::validateWithSeh 用 SEH 捕获；调用方负责禁用该插件并回退。
//  生命周期：卸载严格按 shutdown() → MtDestroyValidator → FreeLibrary；热切换只在 tick 之间进行
//  （validateWithSeh 内维护 inValidate_ 计数，供调用方/测试检查；单 UI 线程下切换只在两次 tick 间发生）。
//  注意：加载器不检查/不限制插件行为（弹窗、进程句柄、多线程、I/O 均不限制）；插件可创建线程。
//  多线程与宿主日志回调：host.log 只在创建插件的宿主线程调用时写入 Logger；其它线程调用时
//  仅 OutputDebugStringW（避免跨线程访问非线程安全的 Logger）。
// =============================================================================
#pragma once

#include "common/WinCommon.h"
#include "matrix_tool_sdk.h"

#include <functional>
#include <string>
#include <vector>

namespace plugin {

// 内置校验器 id（AntennaValidator::getInfo 返回的 id）。
constexpr const wchar_t* kBuiltinValidatorId = L"builtin.antenna";

struct PluginEntry {
    std::wstring id;
    std::wstring name;
    std::wstring version;
    std::wstring path;                 // 完整路径
    bool official = false;             // 内嵌签名验证通过
    bool userApprovedUnofficial = false; // 非官方但用户本次启动确认继续加载
    bool faulted = false;              // validate 崩溃后被禁用（本次会话不再调用）
    HMODULE module = nullptr;
    IValidator* validator = nullptr;
    void (MT_CALL* destroyValidator)(IValidator*) = nullptr;
    // 可选 UI 扩展（SDK v1.1）：插件设置面板
    void* (MT_CALL* createSettingsPanel)(void* parentHwnd, const MtHostServices* host) = nullptr;
    void (MT_CALL* destroySettingsPanel)(void* panelHwnd) = nullptr;
};

// 非官方插件确认回调：返回 true 继续加载，false 拒绝加载。在 UI 线程调用（可能弹出模态警示框）。
using ConfirmUnofficialFn =
    std::function<bool(const std::wstring& dllPath, const std::wstring& fileName, const std::wstring& reason)>;

class PluginManager {
public:
    explicit PluginManager(int builtinOfficialCount = 1);
    ~PluginManager();

    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    void setConfirmUnofficial(ConfirmUnofficialFn fn) { confirmUnofficial_ = std::move(fn); }

    // 扫描并加载插件；返回成功加载的 DLL 数量。enabled=false 时不扫描任何目录。
    int loadFromDirectories(const std::wstring& exeDir, bool enabled, const std::wstring& extraDir);

    // 卸载全部已加载插件（逆序）：shutdown() → MtDestroyValidator → FreeLibrary。
    void unloadAll();

    const std::vector<PluginEntry>& entries() const { return entries_; }

    // 按 id 查找“可用”的插件（不存在 / 已 faulted 返回 nullptr）。
    IValidator* findValidator(const std::wstring& id) const;
    // 获取条目（只读；找不到返回 nullptr）。
    const PluginEntry* findEntry(const std::wstring& id) const;
    // 标记插件已崩溃禁用；返回是否找到了该条目。
    bool markFaulted(const std::wstring& id);

    int officialCount() const { return builtinOfficialCount_; }
    int thirdPartyCount() const { return static_cast<int>(entries_.size()); }
    // "插件已加载 · X官方 · Y第三方"（按数量自动省略为 “· X官方” / “· Y第三方”；总数为 0 返回空串）。
    std::wstring statusText() const;

    // 可选 UI 扩展：在 parentHwnd（宿主“设置”页插件容器）中创建/销毁设置面板。
    // createSettingsPanel 返回插件给出的面板 HWND（或 nullptr=未提供/失败）。
    void* createSettingsPanel(const std::wstring& id, void* parentHwnd);
    void destroySettingsPanel(const std::wstring& id, void* panelHwnd);

    // SEH 包裹的 validate 调用：发生访问冲突等结构化异常返回 false（不向外抛出）。
    // 调用期间维护 inValidate_ 计数（供热切换/卸载的防御性检查）。
    bool validateWithSeh(IValidator* validator, const MtValidatorContext* context, const MtPrimitiveSink* sink);

    bool isInValidate() const { return inValidate_ != 0; }

private:
    bool loadOne(const std::wstring& dllPath);
    void scanDirectory(const std::wstring& dir, const std::wstring& label, std::vector<std::wstring>& outPaths) const;
    static void releaseEntry(PluginEntry& e);

    std::vector<PluginEntry> entries_;
    int builtinOfficialCount_ = 1;
    ConfirmUnofficialFn confirmUnofficial_;
    DWORD hostThreadId_ = 0;
    int inValidate_ = 0;
};

} // namespace plugin
