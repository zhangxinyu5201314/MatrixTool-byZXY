#include "input/HotkeyManager.h"
#include "common/StringUtil.h"

#include <algorithm>
#include <cwctype>
#include <iterator>

namespace input {

namespace {

HotkeyManager* g_activeHotkeyManager = nullptr;

struct KeyNameEntry {
    const wchar_t* name;
    UINT vk;
};

} // namespace

bool ParseKeyName(const std::wstring& name, UINT& vk) {
    const std::wstring n = util::ToLowerAscii(util::Trim(name));
    if (n.empty()) return false;
    static const KeyNameEntry kNames[] = {
        {L"left", VK_LEFT},       {L"right", VK_RIGHT},     {L"up", VK_UP},
        {L"down", VK_DOWN},       {L"home", VK_HOME},       {L"end", VK_END},
        {L"insert", VK_INSERT},   {L"delete", VK_DELETE},   {L"del", VK_DELETE},
        {L"pageup", VK_PRIOR},    {L"pgup", VK_PRIOR},      {L"pagedown", VK_NEXT},
        {L"pgdn", VK_NEXT},       {L"space", VK_SPACE},     {L"tab", VK_TAB},
        {L"backspace", VK_BACK},  {L"enter", VK_RETURN},    {L"return", VK_RETURN},
        {L"escape", VK_ESCAPE},   {L"esc", VK_ESCAPE},
    };
    for (const auto& e : kNames) {
        if (n == e.name) {
            vk = e.vk;
            return true;
        }
    }
    if (n.size() >= 2 && n[0] == L'f') {
        uint64_t num = 0;
        if (util::ParseUIntDec(n.substr(1), num) && num >= 1 && num <= 24 && n.size() <= 3) {
            vk = static_cast<UINT>(VK_F1 + num - 1);
            return true;
        }
    }
    if (n.size() == 1) {
        wchar_t c = n[0];
        if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) {
            vk = static_cast<UINT>(towupper(c));
            return true;
        }
    }
    return false;
}

bool BuildHotkeyBindings(bool enabled, const std::wstring& previous, const std::wstring& next,
                         const std::wstring& prevGroup, const std::wstring& nextGroup,
                         const std::wstring& toggleLock, HotkeyBindings& out, std::wstring& error) {
    struct Item {
        const wchar_t* label;
        const std::wstring* text;
        UINT* vk;
    };
    HotkeyBindings b;
    b.enabled = enabled;
    Item items[5] = {
        {L"组内上一个 (previous)", &previous, &b.previous},
        {L"组内下一个 (next)", &next, &b.next},
        {L"上一组 (prevGroup)", &prevGroup, &b.prevGroup},
        {L"下一组 (nextGroup)", &nextGroup, &b.nextGroup},
        {L"锁定/解锁 (toggleLock)", &toggleLock, &b.toggleLock},
    };
    for (const Item& item : items) {
        if (!ParseKeyName(*item.text, *item.vk)) {
            error = L"热键 " + std::wstring(item.label) + L" 的键名无效：\"" + *item.text +
                    L"\"（可用名称示例：Left / Right / Up / Down / F8 / Home / End / PageUp / PageDown / A-Z / 0-9）";
            return false;
        }
    }
    if (enabled) {
        for (int i = 0; i < 5; ++i) {
            for (int j = i + 1; j < 5; ++j) {
                if (*items[i].vk == *items[j].vk) {
                    error = L"热键冲突：" + std::wstring(items[i].label) + L" 与 " +
                            items[j].label + L" 绑定到了同一个按键 \"" + *items[j].text + L"\"";
                    return false;
                }
            }
        }
    }
    out = b;
    return true;
}

HotkeyManager::~HotkeyManager() {
    unhook();
}

void HotkeyManager::unhook() {
    if (hook_ != nullptr) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    if (g_activeHotkeyManager == this) g_activeHotkeyManager = nullptr;
    std::fill(std::begin(keyDown_), std::end(keyDown_), false);
}

bool HotkeyManager::syncHook(std::wstring& error) {
    const bool need = listening_ && bindings_.enabled && notifyWnd_ != nullptr;
    if (need) {
        if (hook_ == nullptr) {
            g_activeHotkeyManager = this;
            hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &HotkeyManager::KeyboardProc, GetModuleHandleW(nullptr), 0);
            if (hook_ == nullptr) {
                g_activeHotkeyManager = nullptr;
                error = L"安装低级键盘钩子失败：" + util::FormatWin32Error(GetLastError());
                return false;
            }
            std::fill(std::begin(keyDown_), std::end(keyDown_), false);
        }
    } else if (hook_ != nullptr) {
        unhook();
    }
    return true;
}

void HotkeyManager::configure(const HotkeyBindings& bindings, HWND notifyWindow, std::wstring* error) {
    bindings_ = bindings;
    notifyWnd_ = notifyWindow;
    std::wstring localError;
    if (!syncHook(localError) && error != nullptr) *error = localError;
}

bool HotkeyManager::setListening(bool listening, std::wstring& error) {
    listening_ = listening;
    std::fill(std::begin(keyDown_), std::end(keyDown_), false);
    return syncHook(error);
}

LRESULT CALLBACK HotkeyManager::KeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && g_activeHotkeyManager != nullptr) {
        return g_activeHotkeyManager->handleKeyboard(code, wParam, lParam);
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT HotkeyManager::handleKeyboard(int code, WPARAM wParam, LPARAM lParam) {
    const KBDLLHOOKSTRUCT* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
    if (kb == nullptr) return CallNextHookEx(hook_, code, wParam, lParam);
    const UINT vk = kb->vkCode;

    if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
        // 去抖：先记录按下状态；自动重复的 keydown 不再触发动作。
        if (vk < 256) {
            if (keyDown_[vk]) return CallNextHookEx(hook_, code, wParam, lParam);
            keyDown_[vk] = true;
        }
        if ((kb->flags & LLKHF_INJECTED) != 0) return CallNextHookEx(hook_, code, wParam, lParam);

        // 本工具在前台（用户正在编辑 GUI）时不触发任何热键，按键原样交给编辑框。
        const HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg != nullptr) GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid == GetCurrentProcessId()) return CallNextHookEx(hook_, code, wParam, lParam);

        HotkeyAction action = HotkeyAction::Previous;
        bool matched = true;
        if (vk == bindings_.previous) action = HotkeyAction::Previous;
        else if (vk == bindings_.next) action = HotkeyAction::Next;
        else if (vk == bindings_.prevGroup) action = HotkeyAction::PrevGroup;
        else if (vk == bindings_.nextGroup) action = HotkeyAction::NextGroup;
        else if (vk == bindings_.toggleLock) action = HotkeyAction::ToggleLock;
        else matched = false;
        if (matched && notifyWnd_ != nullptr) {
            PostMessageW(notifyWnd_, kMessage, static_cast<WPARAM>(action), static_cast<LPARAM>(vk));
        }
    } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
        if (vk < 256) keyDown_[vk] = false;
    }
    // 无论是否匹配，始终放行：热键只“观察”，不吞掉游戏/其他程序的按键。
    return CallNextHookEx(hook_, code, wParam, lParam);
}

} // namespace input
