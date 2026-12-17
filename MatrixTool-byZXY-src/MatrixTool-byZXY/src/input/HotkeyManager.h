// 热键：低级键盘钩子（WH_KEYBOARD_LL）观察按键，不拦截、不吞键。
//
// 设计取舍（NOTE）：
//   * 不使用 RegisterHotKey：它会把未带修饰键的方向键注册为系统级热键并吞掉，导致游戏收不到
//     方向键；且与游戏/其他工具冲突的概率更高。
//   * 钩子只在“覆盖层显示中”安装；当本工具窗口是前台窗口时直接放行，避免编辑框里按方向键
//     误切换候选。钩子回调里只做匹配并 PostMessage，实际切换在 UI 线程消息循环中执行。
//   * 忽略 LLKHF_INJECTED 注入事件；按住不放的自动重复只触发一次（keyDown_ 去抖）。
#pragma once

#include "common/WinCommon.h"

#include <string>

namespace input {

enum class HotkeyAction : WPARAM {
    Previous = 1,   // ← 当前组内上一个
    Next = 2,       // → 当前组内下一个
    PrevGroup = 3,  // ↑ 上一组
    NextGroup = 4,  // ↓ 下一组
    ToggleLock = 5  // F8 锁定/解锁当前矩阵
};

struct HotkeyBindings {
    bool enabled = true;
    UINT previous = VK_LEFT;
    UINT next = VK_RIGHT;
    UINT prevGroup = VK_UP;
    UINT nextGroup = VK_DOWN;
    UINT toggleLock = VK_F8;
};

// 键名解析（大小写不敏感）：Left/Right/Up/Down/Home/End/Insert/Delete/PageUp/PageDown/
// Space/Tab/Backspace/Enter/Escape/F1..F24/单个字母或数字。
bool ParseKeyName(const std::wstring& name, UINT& vk);

// 解析配置中的 5 个键名并检查冲突（启用时不允许重复）。
bool BuildHotkeyBindings(bool enabled, const std::wstring& previous, const std::wstring& next,
                         const std::wstring& prevGroup, const std::wstring& nextGroup,
                         const std::wstring& toggleLock, HotkeyBindings& out, std::wstring& error);

class HotkeyManager {
public:
    static constexpr UINT kMessage = WM_APP + 0x41; // wParam = HotkeyAction, lParam = vk

    HotkeyManager() = default;
    ~HotkeyManager();

    HotkeyManager(const HotkeyManager&) = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    // 更新绑定与通知窗口；若正在监听会立即按新配置同步钩子。
    void configure(const HotkeyBindings& bindings, HWND notifyWindow, std::wstring* error = nullptr);

    // 覆盖层显示 -> true；隐藏/退出 -> false。enabled=false 或 notifyWindow 为空时不安装钩子。
    bool setListening(bool listening, std::wstring& error);

    bool isListening() const { return listening_; }
    bool isHookInstalled() const { return hook_ != nullptr; }

private:
    static LRESULT CALLBACK KeyboardProc(int code, WPARAM wParam, LPARAM lParam);
    LRESULT handleKeyboard(int code, WPARAM wParam, LPARAM lParam);
    bool syncHook(std::wstring& error);
    void unhook();

    HotkeyBindings bindings_;
    HWND notifyWnd_ = nullptr;
    HHOOK hook_ = nullptr;
    bool listening_ = false;
    bool keyDown_[256] = {};
};

} // namespace input
