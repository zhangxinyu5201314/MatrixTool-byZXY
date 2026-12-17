// AppController 通知 GUI 的回调接口（由 MainWindow 实现）。
// 所有回调都在 UI 线程、且 AppController 已更新完内部状态之后调用。
#pragma once

#include <string>

class IAppUi {
public:
    virtual ~IAppUi() = default;

    // 配置对象整体变化（加载/应用/导入更新了 import.lastFilePath 等）：把 config() 重新填入控件。
    virtual void uiNotifyConfigLoaded() = 0;
    // 候选列表结构或解析状态变化：重建候选 ListView 与实体坐标源列表等。
    virtual void uiNotifyCandidatesChanged() = 0;
    // 仅当前候选变化：同步 ListView 选中项（不重建列表）。
    virtual void uiNotifyActiveCandidate() = 0;
    // 刷新状态标签/按钮状态（连接、运行信息、候选摘要、锁定等）。
    virtual void uiNotifyState() = 0;
    // 追加一行日志（AppController 已加 [HH:MM:SS] 前缀）。
    virtual void uiNotifyLog(const std::wstring& line) = 0;

    // 非官方插件风险确认（主窗口弹出安全警告框，模态）。返回 true=继续加载，false=拒绝加载。
    // 默认实现拒绝（无 UI 的无头场景/测试不会加载非官方插件）。
    virtual bool uiConfirmUnofficialPlugin(const std::wstring& dllPath, const std::wstring& dllFileName,
                                           const std::wstring& signatureDetail) {
        (void)dllPath;
        (void)dllFileName;
        (void)signatureDetail;
        return false;
    }
};
