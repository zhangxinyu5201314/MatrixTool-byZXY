#include "ui/ProcessPickerDialog.h"

#include "common/Logger.h"
#include "common/StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <unordered_set>

#ifndef EM_SETCUEBANNER
#  define EM_SETCUEBANNER (ECM_FIRST + 1)
#endif

namespace {

const wchar_t* kPickerClass = L"MatrixTool-byZXYProcessPicker";
const wchar_t* kManualPidClass = L"MatrixTool-byZXYManualPidDialog";

constexpr UINT_PTR kPickerTimerId = 1;
constexpr UINT kPickerRefreshIntervalMs = 1500; // 自动刷新间隔（需求建议 1500~2000ms）
constexpr int kBaseClientW = 760;               // 96 DPI 基准客户区
constexpr int kBaseClientH = 520;
constexpr int kManualClientW = 400;
constexpr int kManualClientH = 176;

constexpr UINT kManualPidMenuCmd = 4001; // 右键菜单命令：手动输入 PID

enum PickerControlId : int {
    IDC_PICKER_TAB = 300,
    IDC_PICKER_FILTER_EDIT,
    IDC_PICKER_HIDE_SYSTEM_CHK,
    IDC_PICKER_LIST_APP,
    IDC_PICKER_LIST_PROC,
    IDC_PICKER_LIST_WIN,
    IDC_PICKER_STATUS,
    IDC_PICKER_REFRESH_BTN,
    // “打开”按钮使用 IDOK(1)、“取消”按钮使用 IDCANCEL(2)，让 IsDialogMessage 的 Enter/Esc 直接生效。
};

enum ManualPidControlId : int {
    IDC_MANUAL_HINT = 500,
    IDC_MANUAL_EDIT,
    IDC_MANUAL_ERROR,
};

using AdjustWindowRectExForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);

// user32!AdjustWindowRectExForDpi 在 Win10 1607+ 才有；动态加载，失败回退旧 API（与 MainWindow 相同做法）。
BOOL CallAdjustWindowRectExForDpi(LPRECT rc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
    static AdjustWindowRectExForDpiFn fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi")));
    if (fn != nullptr) return fn(rc, style, menu, exStyle, dpi);
    return AdjustWindowRectEx(rc, style, menu, exStyle);
}

struct ColumnDef {
    const wchar_t* title;
    int width;      // 96 DPI 基准宽度
    int format;     // LVCFMT_*
};

struct ListDef {
    const ColumnDef* cols;
    size_t count;
};

const ColumnDef kAppColumns[] = {
    {L"程序名 (exe)", 180, LVCFMT_LEFT},
    {L"PID", 64, LVCFMT_RIGHT},
    {L"窗口标题", 366, LVCFMT_LEFT},
    {L"位数", 96, LVCFMT_LEFT},
};
const ColumnDef kProcColumns[] = {
    {L"PID", 70, LVCFMT_RIGHT},
    {L"进程名 (exe)", 470, LVCFMT_LEFT},
    {L"位数", 130, LVCFMT_LEFT},
};
const ColumnDef kWinColumns[] = {
    {L"窗口标题", 286, LVCFMT_LEFT},
    {L"窗口类名", 180, LVCFMT_LEFT},
    {L"PID", 64, LVCFMT_RIGHT},
    {L"所属 exe", 166, LVCFMT_LEFT},
};

const ListDef& DefForTab(int tab) {
    static const ListDef kDefs[3] = {
        {kAppColumns, sizeof(kAppColumns) / sizeof(kAppColumns[0])},
        {kProcColumns, sizeof(kProcColumns) / sizeof(kProcColumns[0])},
        {kWinColumns, sizeof(kWinColumns) / sizeof(kWinColumns[0])},
    };
    if (tab < 0 || tab > 2) return kDefs[0];
    return kDefs[tab];
}

// 把窗口居中到 owner（或鼠标所在显示器工作区），并夹紧在工作区内。
void ComputeCenteredPosition(HWND owner, int width, int height, int& x, int& y) {
    RECT work{};
    HMONITOR mon = MonitorFromWindow(owner != nullptr ? owner : GetDesktopWindow(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    }
    RECT anchor = work;
    RECT ownerRect{};
    if (owner != nullptr && IsWindow(owner) && GetWindowRect(owner, &ownerRect)) anchor = ownerRect;
    x = anchor.left + ((anchor.right - anchor.left) - width) / 2;
    y = anchor.top + ((anchor.bottom - anchor.top) - height) / 2;
    if (x + width > work.right) x = work.right - width;
    if (y + height > work.bottom) y = work.bottom - height;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
}

DWORD PidFromLParam(LPARAM value) {
    return static_cast<DWORD>(static_cast<uintptr_t>(value));
}

// =============================================================================
//  “手动输入 PID…” 小模态窗口（程序化创建；不依赖 .rc）
// =============================================================================
class ManualPidWindow {
public:
    ManualPidWindow(HINSTANCE instance, HWND owner, DWORD& outPid)
        : instance_(instance), owner_(owner), outPid_(outPid) {}
    ~ManualPidWindow() {
        if (font_ != nullptr) DeleteObject(font_);
    }

    ManualPidWindow(const ManualPidWindow&) = delete;
    ManualPidWindow& operator=(const ManualPidWindow&) = delete;

    bool show() {
        dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
        if (dpi_ <= 0) dpi_ = 96;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &ManualPidWindow::WndProc;
        wc.hInstance = instance_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kManualPidClass;
        if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

        const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
        const DWORD exStyle = WS_EX_DLGMODALFRAME;
        RECT rc{0, 0, S(kManualClientW), S(kManualClientH)};
        CallAdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, static_cast<UINT>(dpi_));
        const int winW = rc.right - rc.left;
        const int winH = rc.bottom - rc.top;
        int x = 0;
        int y = 0;
        ComputeCenteredPosition(owner_, winW, winH, x, y);

        const HWND hwnd = CreateWindowExW(exStyle, kManualPidClass, L"手动输入 PID", style, x, y, winW, winH, owner_,
                                          nullptr, instance_, this);
        if (hwnd == nullptr) return false;

        if (owner_ != nullptr) EnableWindow(owner_, FALSE);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        if (edit_ != nullptr) {
            SetFocus(edit_);
            SendMessageW(edit_, EM_SETSEL, 0, -1);
        }

        MSG msg{};
        while (!done_) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) break;
            if (IsDialogMessageW(hwnd, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (owner_ != nullptr && IsWindow(owner_)) {
            EnableWindow(owner_, TRUE);
            SetForegroundWindow(owner_);
        }
        if (hwnd_ != nullptr && IsWindow(hwnd_)) DestroyWindow(hwnd_);
        return accepted_;
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        ManualPidWindow* self = reinterpret_cast<ManualPidWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<ManualPidWindow*>(cs->lpCreateParams);
            if (self != nullptr) {
                self->hwnd_ = hwnd;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        if (self != nullptr) return self->handleMessage(msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_CREATE:
                return onCreate() ? 0 : -1;
            case WM_DESTROY:
                done_ = true;
                return 0;
            case WM_CLOSE:
                if (hwnd_ != nullptr) DestroyWindow(hwnd_);
                return 0;
            case WM_COMMAND: {
                const int id = LOWORD(wParam);
                if (id == IDOK) {
                    submit();
                    return 0;
                }
                if (id == IDCANCEL) {
                    if (hwnd_ != nullptr) DestroyWindow(hwnd_);
                    return 0;
                }
                break;
            }
            case WM_DPICHANGED: {
                const int newDpi = static_cast<int>(HIWORD(wParam));
                if (newDpi > 0) dpi_ = newDpi;
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                if (suggested != nullptr) {
                    SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                                 suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                }
                rebuildFont();
                applyFontToAll();
                placeAll();
                return 0;
            }
            case WM_CTLCOLORSTATIC: {
                HDC dc = reinterpret_cast<HDC>(wParam);
                SetBkMode(dc, TRANSPARENT);
                if (reinterpret_cast<HWND>(lParam) == errorLabel_) SetTextColor(dc, RGB(190, 30, 30));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            }
            case WM_NCDESTROY: {
                const LRESULT result = DefWindowProcW(hwnd_, msg, wParam, lParam);
                SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
                hwnd_ = nullptr;
                return result;
            }
            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    int S(int v) const { return MulDiv(v, dpi_, 96); }

    HWND makeControl(DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style, int id, int x, int y,
                     int w, int h) {
        HWND ctrl = CreateWindowExW(exStyle, className, text, style, 0, 0, 0, 0, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        if (ctrl != nullptr && font_ != nullptr) SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        LayoutItem item;
        item.hwnd = ctrl;
        item.x = x;
        item.y = y;
        item.w = w;
        item.h = h;
        items_.push_back(item);
        return ctrl;
    }

    bool onCreate() {
        dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
        if (dpi_ <= 0) dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
        if (dpi_ <= 0) dpi_ = 96;
        rebuildFont();

        hintLabel_ = makeControl(0, L"STATIC", L"请输入进程 PID（十进制，或 0x 前缀十六进制）：",
                                 WS_CHILD | WS_VISIBLE | SS_LEFT, IDC_MANUAL_HINT, 16, 16, 368, 22);
        edit_ = makeControl(WS_EX_CLIENTEDGE, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT, IDC_MANUAL_EDIT, 16, 44, 368, 26);
        errorLabel_ = makeControl(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, IDC_MANUAL_ERROR, 16,
                                  76, 368, 20);
        okBtn_ = makeControl(0, L"BUTTON", L"附加", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, 216, 122, 80,
                             28);
        cancelBtn_ = makeControl(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL, 304,
                                 122, 80, 28);
        if (hintLabel_ == nullptr || edit_ == nullptr || errorLabel_ == nullptr || okBtn_ == nullptr ||
            cancelBtn_ == nullptr) {
            return false;
        }
        placeAll();
        return true;
    }

    void rebuildFont() {
        if (font_ != nullptr) {
            DeleteObject(font_);
            font_ = nullptr;
        }
        LOGFONTW lf{};
        lf.lfHeight = -MulDiv(9, dpi_, 72);
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(lf.lfFaceName, LF_FACESIZE, L"Microsoft YaHei UI");
        font_ = CreateFontIndirectW(&lf);
        if (font_ == nullptr) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    }

    void applyFontToAll() {
        for (const LayoutItem& item : items_) {
            if (item.hwnd != nullptr) SendMessageW(item.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        }
    }

    void placeAll() {
        for (const LayoutItem& item : items_) {
            if (item.hwnd == nullptr) continue;
            SetWindowPos(item.hwnd, nullptr, S(item.x), S(item.y), S(item.w), S(item.h), SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    void submit() {
        wchar_t buf[128] = {};
        const int len = GetWindowTextW(edit_, buf, 128);
        const std::wstring text = util::Trim(std::wstring(buf, len > 0 ? static_cast<size_t>(len) : 0));
        uint64_t value = 0;
        // 允许十进制（13996）或 0x 前缀十六进制（0x36AC）；范围 1..4294967295。
        if (text.empty() || !util::ParseUInt64Number(text, value) || value < 1 || value > 0xFFFFFFFFull) {
            SetWindowTextW(errorLabel_, L"PID 无效：请输入 1..4294967295 的十进制数，或 0x 前缀十六进制数。");
            SetFocus(edit_);
            SendMessageW(edit_, EM_SETSEL, 0, -1);
            MessageBeep(MB_OK);
            return;
        }
        outPid_ = static_cast<DWORD>(value);
        accepted_ = true;
        if (hwnd_ != nullptr) DestroyWindow(hwnd_);
    }

    struct LayoutItem {
        HWND hwnd = nullptr;
        int x = 0, y = 0, w = 0, h = 0;
    };

    HINSTANCE instance_ = nullptr;
    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int dpi_ = 96;
    HWND hintLabel_ = nullptr;
    HWND edit_ = nullptr;
    HWND errorLabel_ = nullptr;
    HWND okBtn_ = nullptr;
    HWND cancelBtn_ = nullptr;
    std::vector<LayoutItem> items_;
    DWORD& outPid_;
    bool done_ = false;
    bool accepted_ = false;
};

} // namespace

// =============================================================================
//  ProcessPickerDialog
// =============================================================================
ProcessPickerDialog::ProcessPickerDialog(HINSTANCE instance, HWND owner, int initialTab)
    : instance_(instance), owner_(owner), activeTab_(std::max(0, std::min(2, initialTab))) {}

ProcessPickerDialog::~ProcessPickerDialog() {
    if (hwnd_ != nullptr && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

LRESULT CALLBACK ProcessPickerDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ProcessPickerDialog* self = reinterpret_cast<ProcessPickerDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<ProcessPickerDialog*>(cs->lpCreateParams);
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self != nullptr) return self->handleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ProcessPickerDialog::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            return onCreate() ? 0 : -1;
        case WM_DESTROY:
            onDestroy();
            return 0;
        case WM_CLOSE:
            cancelDialog();
            return 0;
        case WM_COMMAND:
            onCommand(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
            return 0;
        case WM_NOTIFY:
            onNotify(reinterpret_cast<NMHDR*>(lParam));
            return 0;
        case WM_TIMER:
            if (wParam == kPickerTimerId) {
                // 定时刷新：只重新枚举并差量更新当前 Tab（不整表清空，保留选中/滚动）。
                refreshNow(false);
                return 0;
            }
            break;
        case WM_DPICHANGED:
            onDpiChanged(static_cast<int>(HIWORD(wParam)), reinterpret_cast<const RECT*>(lParam));
            return 0;
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_NCDESTROY: {
            const LRESULT result = DefWindowProcW(hwnd_, msg, wParam, lParam);
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return result;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

int ProcessPickerDialog::S(int v) const {
    return MulDiv(v, dpi_, 96);
}

HWND ProcessPickerDialog::ctl(int id) const {
    return (hwnd_ != nullptr && id != 0) ? GetDlgItem(hwnd_, id) : nullptr;
}

HWND ProcessPickerDialog::addControl(int id, int page, DWORD exStyle, const wchar_t* className, const wchar_t* text,
                                     DWORD style, int x, int y, int w, int h) {
    HWND child = CreateWindowExW(exStyle, className, text, style, 0, 0, 0, 0, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    if (child == nullptr) return nullptr;
    if (font_ != nullptr) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    layoutItems_.push_back(LayoutItem{child, x, y, w, h});
    allControls_.push_back(child);
    if (page >= 0 && page < 3) pageControls_[page].push_back(child);
    return child;
}

void ProcessPickerDialog::rebuildFont() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(9, dpi_, 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    wcscpy_s(lf.lfFaceName, LF_FACESIZE, L"Microsoft YaHei UI");
    font_ = CreateFontIndirectW(&lf);
    if (font_ == nullptr) {
        wcscpy_s(lf.lfFaceName, LF_FACESIZE, L"Segoe UI");
        font_ = CreateFontIndirectW(&lf);
    }
    if (font_ == nullptr) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

void ProcessPickerDialog::applyFontToAll() {
    for (HWND child : allControls_) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }
}

void ProcessPickerDialog::placeAll() {
    for (const LayoutItem& item : layoutItems_) {
        SetWindowPos(item.hwnd, nullptr, S(item.x), S(item.y), S(item.w), S(item.h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void ProcessPickerDialog::initTabs() {
    HWND tab = ctl(IDC_PICKER_TAB);
    if (tab == nullptr) return;
    TabCtrl_DeleteAllItems(tab);
    const wchar_t* names[3] = {L"应用程序", L"进程", L"窗口"};
    for (int i = 0; i < 3; ++i) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(names[i]);
        TabCtrl_InsertItem(tab, i, &item);
    }
    TabCtrl_SetCurSel(tab, activeTab_);
}

void ProcessPickerDialog::initListColumns() {
    for (int tab = 0; tab < 3; ++tab) {
        HWND list = listHwnd_[tab];
        if (list == nullptr) continue;
        const ListDef& def = DefForTab(tab);
        for (size_t i = 0; i < def.count; ++i) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
            col.fmt = def.cols[i].format;
            col.cx = S(def.cols[i].width);
            col.pszText = const_cast<wchar_t*>(def.cols[i].title);
            col.iSubItem = static_cast<int>(i);
            SendMessageW(list, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&col));
        }
    }
}

void ProcessPickerDialog::applyColumnWidths() {
    for (int tab = 0; tab < 3; ++tab) {
        HWND list = listHwnd_[tab];
        if (list == nullptr) continue;
        const ListDef& def = DefForTab(tab);
        for (size_t i = 0; i < def.count; ++i) {
            SendMessageW(list, LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(i), MAKELPARAM(S(def.cols[i].width), 0));
        }
    }
}

void ProcessPickerDialog::syncTabUi() {
    for (int p = 0; p < 3; ++p) {
        const int cmd = (p == activeTab_) ? SW_SHOW : SW_HIDE;
        for (HWND child : pageControls_[p]) ShowWindow(child, cmd);
    }
}

HWND ProcessPickerDialog::activeList() const {
    return (activeTab_ >= 0 && activeTab_ < 3) ? listHwnd_[activeTab_] : nullptr;
}

bool ProcessPickerDialog::onCreate() {
    dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0) dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
    if (dpi_ <= 0) dpi_ = 96;
    rebuildFont();

    // 黑名单：EXE 同目录 commonProcessesList.txt 存在且有效 → 用它；否则内置默认。失败静默。
    processenum::ProcessEnumerator::LoadProcessBlacklist(processBlacklist_, blacklistFromFile_);

    addControl(IDC_PICKER_TAB, -1, 0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TCS_HOTTRACK, 10, 10, 740,
               438);

    // 过滤框：三个 Tab 共用，实时按 exe 名 / PID / 标题过滤（不区分大小写）。
    addControl(0, -1, 0, L"STATIC", L"过滤:", WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 46, 40, 20);
    filterEdit_ = addControl(IDC_PICKER_FILTER_EDIT, -1, WS_EX_CLIENTEDGE, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT, 62, 42, 360, 24);
    if (filterEdit_ != nullptr) {
        SendMessageW(filterEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"按程序名 / PID / 窗口标题过滤"));
    }

    // “隐藏系统进程”只属于“进程”页（page=1，切到其它 Tab 自动隐藏）。
    hideSystemChk_ = addControl(IDC_PICKER_HIDE_SYSTEM_CHK, 1, 0, L"BUTTON", L"隐藏系统进程",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 452, 45, 200, 22);

    // 三个 ListView：Report 模式、单选、整行选中、无图标、不自绘。
    const DWORD listStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
                            LVS_NOSORTHEADER;
    listHwnd_[0] = addControl(IDC_PICKER_LIST_APP, 0, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", listStyle, 20, 76, 720, 356);
    listHwnd_[1] = addControl(IDC_PICKER_LIST_PROC, 1, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", listStyle, 20, 76, 720, 356);
    listHwnd_[2] = addControl(IDC_PICKER_LIST_WIN, 2, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", listStyle, 20, 76, 720, 356);
    for (int tab = 0; tab < 3; ++tab) {
        if (listHwnd_[tab] != nullptr) {
            ListView_SetExtendedListViewStyle(listHwnd_[tab], LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        }
    }

    // 底部：状态文本 + 刷新 / 打开(IDOK，默认按钮) / 取消(IDCANCEL)。
    statusLabel_ = addControl(IDC_PICKER_STATUS, -1, 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                              14, 462, 500, 20);
    addControl(IDC_PICKER_REFRESH_BTN, -1, 0, L"BUTTON", L"刷新", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 528,
               458, 64, 28);
    openBtn_ = addControl(IDOK, -1, 0, L"BUTTON", L"打开", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 600,
                          458, 72, 28);
    cancelBtn_ = addControl(IDCANCEL, -1, 0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 680,
                            458, 66, 28);

    if (ctl(IDC_PICKER_TAB) == nullptr || filterEdit_ == nullptr || hideSystemChk_ == nullptr ||
        listHwnd_[0] == nullptr || listHwnd_[1] == nullptr || listHwnd_[2] == nullptr || statusLabel_ == nullptr ||
        openBtn_ == nullptr || cancelBtn_ == nullptr) {
        return false;
    }

    SendMessageW(hideSystemChk_, BM_SETCHECK, hideSystem_ ? BST_CHECKED : BST_UNCHECKED, 0);

    initTabs();
    initListColumns();
    applyColumnWidths();
    syncTabUi();
    placeAll();

    SetTimer(hwnd_, kPickerTimerId, kPickerRefreshIntervalMs, nullptr);
    refreshNow(false); // 首次枚举（黑名单已加载）
    if (filterEdit_ != nullptr) SetFocus(filterEdit_);
    return true;
}

void ProcessPickerDialog::onDestroy() {
    if (hwnd_ != nullptr) KillTimer(hwnd_, kPickerTimerId);
    done_ = true;
}

void ProcessPickerDialog::onDpiChanged(int newDpi, const RECT* suggested) {
    if (newDpi > 0) dpi_ = newDpi;
    if (suggested != nullptr) {
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    rebuildFont();
    applyFontToAll();
    placeAll();
    applyColumnWidths();
}

void ProcessPickerDialog::onCommand(int id, int code, HWND /*ctrl*/) {
    if (code == BN_CLICKED) {
        switch (id) {
            case IDOK: tryAcceptSelected(); return;
            case IDCANCEL: cancelDialog(); return;
            case IDC_PICKER_REFRESH_BTN: {
                // 手动刷新时顺便重新读取黑名单文件（用户可能刚改了 commonProcessesList.txt）。
                const uint64_t startTick = GetTickCount64();
                refreshNow(true);
                const uint64_t elapsed = (GetTickCount64() >= startTick) ? (GetTickCount64() - startTick) : 0;
                logging::Logger::instance().logAction(L"点击[刷新]", L"进程选择器", true, L"已刷新", elapsed);
                return;
            }
            case IDC_PICKER_HIDE_SYSTEM_CHK: onHideSystemChanged(); return;
            default: break;
        }
    } else if (id == IDC_PICKER_FILTER_EDIT && code == EN_CHANGE) {
        onFilterChanged();
        return;
    }
}

void ProcessPickerDialog::onNotify(NMHDR* hdr) {
    if (hdr == nullptr) return;
    if (hdr->idFrom == IDC_PICKER_TAB && hdr->code == TCN_SELCHANGE) {
        onTabChanged();
        return;
    }
    int tab = -1;
    if (hdr->idFrom == IDC_PICKER_LIST_APP) tab = 0;
    else if (hdr->idFrom == IDC_PICKER_LIST_PROC) tab = 1;
    else if (hdr->idFrom == IDC_PICKER_LIST_WIN) tab = 2;
    if (tab < 0) return;

    if (hdr->code == NM_DBLCLK) {
        const NMITEMACTIVATE* info = reinterpret_cast<const NMITEMACTIVATE*>(hdr);
        onListDoubleClick(tab, info->iItem);
    } else if (hdr->code == NM_RCLICK) {
        const NMITEMACTIVATE* info = reinterpret_cast<const NMITEMACTIVATE*>(hdr);
        // 与 CE 一致：右键点在某一行上时先选中该行，再弹菜单。
        if (info->iItem >= 0 && listHwnd_[tab] != nullptr) {
            ListView_SetItemState(listHwnd_[tab], info->iItem, LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
        }
        onListRightClick(tab);
    }
}

void ProcessPickerDialog::onTabChanged() {
    const int oldTab = activeTab_;
    const int sel = TabCtrl_GetCurSel(ctl(IDC_PICKER_TAB));
    if (sel >= 0 && sel < 3) activeTab_ = sel;
    if (activeTab_ != oldTab) {
        static const wchar_t* kNames[3] = {L"应用程序", L"进程", L"窗口"};
        logging::Logger::instance().logAction(L"切换Tab[进程选择器]",
                                              L"页 " + std::to_wstring(oldTab + 1) + L" → " +
                                                  std::to_wstring(activeTab_ + 1),
                                              true, kNames[activeTab_]);
    }
    syncTabUi();
    // 切换 Tab 时刷新对应列表（重新枚举；exe 路径有按 PID 缓存，重复枚举不贵）。
    refreshNow(false);
    if (HWND list = activeList()) SetFocus(list);
}

void ProcessPickerDialog::onFilterChanged() {
    if (filterEdit_ == nullptr) return;
    wchar_t buf[512] = {};
    const int len = GetWindowTextW(filterEdit_, buf, 512);
    filterText_.assign(buf, len > 0 ? static_cast<size_t>(len) : 0);
    applyCurrentSnapshot(); // 过滤不重新枚举，只重算行并差量更新
}

void ProcessPickerDialog::onHideSystemChanged() {
    const bool checked = (SendMessageW(hideSystemChk_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (checked == hideSystem_) return;
    hideSystem_ = checked;
    applyCurrentSnapshot();
}

void ProcessPickerDialog::refreshNow(bool reloadBlacklist) {
    if (reloadBlacklist) {
        processenum::ProcessEnumerator::LoadProcessBlacklist(processBlacklist_, blacklistFromFile_);
    }
    snapshot_ = enumerator_.enumerate();
    hasSnapshot_ = true;
    applyCurrentSnapshot();
}

void ProcessPickerDialog::applyCurrentSnapshot() {
    if (!hasSnapshot_) return;
    const int tab = activeTab_;
    if (tab < 0 || tab > 2 || listHwnd_[tab] == nullptr) return;
    const std::vector<Row> desired = buildRows(tab);
    applyRows(listHwnd_[tab], rowsByTab_[tab], desired);
    updateStatusText(tab, desired.size());
}

std::vector<ProcessPickerDialog::Row> ProcessPickerDialog::buildRows(int tab) const {
    std::vector<Row> rows;
    if (!hasSnapshot_) return rows;

    const std::wstring needle = util::ToLowerAscii(util::Trim(filterText_));
    auto contains = [&](const std::wstring& lowerText) {
        return needle.empty() || lowerText.find(needle) != std::wstring::npos;
    };
    auto pidHit = [&](DWORD pid) {
        if (needle.empty()) return true;
        return std::to_wstring(pid).find(needle) != std::wstring::npos;
    };

    if (tab == 0) {
        // 应用程序页（有可见主窗口 + 非空标题）。NOTE：系统进程黑名单只作用于“进程”页。
        rows.reserve(snapshot_.applications.size());
        for (const processenum::Item& item : snapshot_.applications) {
            const std::wstring exe = item.exeName.empty() ? std::wstring(L"?") : item.exeName;
            const std::wstring exeLower = util::ToLowerAscii(exe);
            const std::wstring titleLower = util::ToLowerAscii(item.windowTitle);
            if (!(contains(exeLower) || pidHit(item.pid) || contains(titleLower))) continue;
            Row r;
            r.key = item.pid;
            r.pid = item.pid;
            r.cells[0] = exe;
            r.cells[1] = std::to_wstring(item.pid);
            r.cells[2] = item.windowTitle;
            r.cells[3] = processenum::BitnessText(item);
            r.sortKey = exeLower;
            rows.push_back(std::move(r));
        }
    } else if (tab == 1) {
        // 进程页（全部进程，可隐藏系统进程）。
        rows.reserve(snapshot_.processes.size());
        for (const processenum::Item& item : snapshot_.processes) {
            const std::wstring exe = item.exeName.empty() ? std::wstring(L"?") : item.exeName;
            if (hideSystem_ && processenum::ProcessEnumerator::IsBlacklistedProcess(exe, processBlacklist_)) continue;
            const std::wstring exeLower = util::ToLowerAscii(exe);
            if (!(contains(exeLower) || pidHit(item.pid))) continue;
            Row r;
            r.key = item.pid;
            r.pid = item.pid;
            r.cells[0] = std::to_wstring(item.pid);
            r.cells[1] = exe;
            r.cells[2] = processenum::BitnessText(item);
            r.sortKey = exeLower;
            rows.push_back(std::move(r));
        }
    } else {
        // 窗口页（全部顶层窗口，过滤系统杂窗口）。
        rows.reserve(snapshot_.windows.size());
        for (const processenum::Item& item : snapshot_.windows) {
            if (processenum::ProcessEnumerator::IsNoiseWindow(item)) continue;
            const std::wstring exe = item.exeName.empty() ? std::wstring(L"?") : item.exeName;
            const std::wstring exeLower = util::ToLowerAscii(exe);
            const std::wstring titleLower = util::ToLowerAscii(item.windowTitle);
            if (!(contains(exeLower) || pidHit(item.pid) || contains(titleLower))) continue;
            Row r;
            // NOTE：窗口页同一 PID 可能有多个窗口，差量 key 必须用 HWND 而不是 PID。
            r.key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(item.hwnd));
            r.pid = item.pid;
            r.cells[0] = item.windowTitle;
            r.cells[1] = item.className;
            r.cells[2] = std::to_wstring(item.pid);
            r.cells[3] = exe;
            r.sortKey = exeLower + L"\x1f" + titleLower;
            rows.push_back(std::move(r));
        }
    }

    // 固定顺序（exe 名 → 标题 → key），保证每帧枚举顺序稳定，差量刷新才能“只动变化的行”。
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.sortKey != b.sortKey) return a.sortKey < b.sortKey;
        return a.key < b.key;
    });
    return rows;
}

bool ProcessPickerDialog::insertRow(HWND list, int index, const Row& row) {
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = index;
    item.pszText = const_cast<wchar_t*>(row.cells[0].c_str());
    item.lParam = static_cast<LPARAM>(row.pid);
    if (ListView_InsertItem(list, &item) == -1) return false;
    for (int col = 1; col < 4; ++col) {
        if (!row.cells[col].empty()) {
            ListView_SetItemText(list, index, col, const_cast<wchar_t*>(row.cells[col].c_str()));
        }
    }
    return true;
}

void ProcessPickerDialog::updateRowTexts(HWND list, int index, const Row& oldRow, const Row& newRow) {
    for (int col = 0; col < 4; ++col) {
        if (oldRow.cells[col] != newRow.cells[col]) {
            ListView_SetItemText(list, index, col, const_cast<wchar_t*>(newRow.cells[col].c_str()));
        }
    }
    if (oldRow.pid != newRow.pid) {
        LVITEMW it{};
        it.mask = LVIF_PARAM;
        it.iItem = index;
        it.iSubItem = 0;
        it.lParam = static_cast<LPARAM>(newRow.pid);
        ListView_SetItem(list, &it);
    }
}

void ProcessPickerDialog::applyRows(HWND list, std::vector<Row>& current, const std::vector<Row>& desired) {
    if (list == nullptr) return;

    // 1) 记住原选中行（按稳定 key）与顶部可见行号。
    const int oldSel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    bool hadSelection = false;
    uint64_t selectedKey = 0;
    if (oldSel >= 0 && static_cast<size_t>(oldSel) < current.size()) {
        selectedKey = current[static_cast<size_t>(oldSel)].key;
        hadSelection = true;
    }
    const int oldTop = ListView_GetTopIndex(list);

    // ListView 没有公开的 BeginUpdate/EndUpdate；用 WM_SETREDRAW FALSE/TRUE 包裹批量增删改
    // （等价于 BeginUpdate/EndUpdate），配合 LVS_EX_DOUBLEBUFFER 避免闪烁。
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);

    // 2) 删除已消失的 key（从后往前，避免下标变化）。
    std::unordered_set<uint64_t> wantedKeys;
    wantedKeys.reserve(desired.size() * 2 + 1);
    for (const Row& r : desired) wantedKeys.insert(r.key);
    for (int i = static_cast<int>(current.size()) - 1; i >= 0; --i) {
        if (wantedKeys.find(current[static_cast<size_t>(i)].key) == wantedKeys.end()) {
            ListView_DeleteItem(list, i);
            current.erase(current.begin() + i);
        }
    }

    // 3) 按目标顺序：新增的插入、顺序变化的移动、位置没变的就地更新文本。
    for (size_t i = 0; i < desired.size(); ++i) {
        size_t j = i;
        while (j < current.size() && current[j].key != desired[i].key) ++j;
        if (j == current.size()) {
            // 新出现的行
            insertRow(list, static_cast<int>(i), desired[i]);
            current.insert(current.begin() + static_cast<std::ptrdiff_t>(i), desired[i]);
        } else if (j != i) {
            // 已存在但顺序变了：移除旧位置，在目标位置插入
            ListView_DeleteItem(list, static_cast<int>(j));
            current.erase(current.begin() + static_cast<std::ptrdiff_t>(j));
            insertRow(list, static_cast<int>(i), desired[i]);
            current.insert(current.begin() + static_cast<std::ptrdiff_t>(i), desired[i]);
        } else {
            updateRowTexts(list, static_cast<int>(i), current[i], desired[i]);
            current[i] = desired[i];
        }
    }
    // 兜底：理论上 current.size() == desired.size()；多余尾部行删除。
    while (current.size() > desired.size()) {
        ListView_DeleteItem(list, static_cast<int>(current.size()) - 1);
        current.pop_back();
    }

    // 4) 恢复选中项（按 PID / HWND key）；选中项若已消失则自然清空。
    //    先清掉所有选中/焦点（增删行是按索引生效的，旧索引可能已落到别的行上）。
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (hadSelection) {
        for (size_t i = 0; i < current.size(); ++i) {
            if (current[i].key == selectedKey) {
                ListView_SetItemState(list, static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED,
                                      LVIS_SELECTED | LVIS_FOCUSED);
                ListView_SetSelectionMark(list, static_cast<int>(i));
                break;
            }
        }
    }
    // 5) 近似恢复滚动位置：让刷新前的顶部行重新可见（ListView 没有“设顶行”消息）。
    if (!current.empty()) {
        const int newTop = std::max(0, std::min(oldTop, static_cast<int>(current.size()) - 1));
        SendMessageW(list, LVM_ENSUREVISIBLE, static_cast<WPARAM>(newTop), FALSE);
    }

    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

void ProcessPickerDialog::updateStatusText(int tab, size_t shown) {
    std::wstring s;
    if (!snapshot_.processError.empty()) s = snapshot_.processError + L" | ";
    switch (tab) {
        case 0:
            s += L"应用程序: " + std::to_wstring(shown) + L" 个（可见主窗口且标题非空）";
            break;
        case 1:
            s += L"进程: 显示 " + std::to_wstring(shown) + L" / 共 " + std::to_wstring(snapshot_.processes.size()) + L" 个";
            s += hideSystem_ ? L"（已隐藏系统进程，黑名单: " : L"（黑名单: ";
            s += blacklistFromFile_ ? L"commonProcessesList.txt）" : L"内置默认）";
            break;
        default:
            s += L"窗口: 显示 " + std::to_wstring(shown) + L" / 共 " + std::to_wstring(snapshot_.windows.size()) +
                 L" 个（已过滤系统杂窗口）";
            break;
    }
    setStatus(s);
}

void ProcessPickerDialog::setStatus(const std::wstring& text) {
    if (statusLabel_ != nullptr) SetWindowTextW(statusLabel_, text.c_str());
}

void ProcessPickerDialog::onListDoubleClick(int tab, int item) {
    if (tab != activeTab_ || item < 0) return;
    HWND list = listHwnd_[tab];
    if (list == nullptr) return;
    LVITEMW it{};
    it.mask = LVIF_PARAM;
    it.iItem = item;
    it.iSubItem = 0;
    if (!ListView_GetItem(list, &it)) return;
    const DWORD pid = PidFromLParam(it.lParam);
    if (pid == 0) {
        setStatus(L"PID 0（System Idle Process）不可附加，请选择其它进程");
        MessageBeep(MB_OK);
        return;
    }
    acceptPid(pid);
}

void ProcessPickerDialog::onListRightClick(int tab) {
    (void)tab;
    showListContextMenu();
}

void ProcessPickerDialog::showListContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) return;
    AppendMenuW(menu, MF_STRING, kManualPidMenuCmd, L"手动输入 PID…");
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const int cmd = static_cast<int>(TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0,
                                                    hwnd_, nullptr));
    DestroyMenu(menu);
    PostMessageW(hwnd_, WM_NULL, 0, 0); // 菜单关闭后恢复模态窗口激活状态的常规做法
    if (cmd == static_cast<int>(kManualPidMenuCmd)) {
        logging::Logger::instance().logAction(L"菜单[手动输入 PID…]", L"进程选择器", true, L"打开输入框");
        DWORD pid = 0;
        if (PromptForPid(hwnd_, pid)) acceptPid(pid);
    }
}

bool ProcessPickerDialog::tryAcceptSelected() {
    HWND list = activeList();
    if (list == nullptr) return false;
    const int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (sel < 0) {
        setStatus(L"请先选择一个进程（或右键选择“手动输入 PID…”）");
        logging::Logger::instance().logAction(L"点击[打开]", L"进程选择器", false, L"未选择任何进程");
        MessageBeep(MB_OK);
        return false;
    }
    LVITEMW it{};
    it.mask = LVIF_PARAM;
    it.iItem = sel;
    it.iSubItem = 0;
    if (!ListView_GetItem(list, &it)) {
        setStatus(L"读取选中项失败，请刷新后重试");
        logging::Logger::instance().logAction(L"点击[打开]", L"进程选择器", false, L"读取选中项失败");
        return false;
    }
    const DWORD pid = PidFromLParam(it.lParam);
    if (pid == 0) {
        setStatus(L"PID 0（System Idle Process）不可附加，请选择其它进程");
        logging::Logger::instance().logAction(L"点击[打开]", L"进程选择器", false, L"PID 0 不可附加");
        MessageBeep(MB_OK);
        return false;
    }
    acceptPid(pid);
    return true;
}

void ProcessPickerDialog::acceptPid(DWORD pid) {
    resultPid_ = pid;
    accepted_ = true;
    logging::Logger::instance().logAction(L"选择进程[打开/双击]", L"PID=" + std::to_wstring(pid), true, L"确认并关闭");
    closeDialog();
}

void ProcessPickerDialog::cancelDialog() {
    accepted_ = false;
    logging::Logger::instance().logAction(L"取消[进程选择器]", L"", true, L"已取消");
    closeDialog();
}

void ProcessPickerDialog::closeDialog() {
    if (hwnd_ != nullptr) DestroyWindow(hwnd_);
}

bool ProcessPickerDialog::showModal(ProcessPickerResult& result, std::wstring& error) {
    result = ProcessPickerResult{};
    result.lastTab = activeTab_;
    error.clear();

    dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
    if (dpi_ <= 0) dpi_ = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &ProcessPickerDialog::WndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kPickerClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = L"注册进程选择窗口类失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT rc{0, 0, S(kBaseClientW), S(kBaseClientH)};
    CallAdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, static_cast<UINT>(dpi_));
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;
    int x = 0;
    int y = 0;
    ComputeCenteredPosition(owner_, winW, winH, x, y);

    const HWND hwnd = CreateWindowExW(exStyle, kPickerClass, L"选择进程 - MatrixTool-byZXY", style, x, y, winW, winH, owner_,
                                      nullptr, instance_, this);
    if (hwnd == nullptr) {
        error = L"创建进程选择窗口失败（窗口或控件初始化失败）";
        return false;
    }

    // 模态：禁用 owner，显示并把焦点交给过滤框，然后跑本地消息循环直到窗口销毁。
    if (owner_ != nullptr) EnableWindow(owner_, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    if (filterEdit_ != nullptr) SetFocus(filterEdit_);

    MSG msg{};
    while (!done_) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) break; // 罕见：WM_QUIT/错误；退出循环后清理
        if (IsDialogMessageW(hwnd, &msg)) continue; // Tab 焦点切换 / Enter 默认按钮 / Esc 取消
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (owner_ != nullptr && IsWindow(owner_)) {
        EnableWindow(owner_, TRUE);
        SetForegroundWindow(owner_);
    }
    if (hwnd_ != nullptr && IsWindow(hwnd_)) DestroyWindow(hwnd_);

    result.accepted = accepted_;
    result.pid = resultPid_;
    result.lastTab = activeTab_;
    return true;
}

bool ProcessPickerDialog::PromptForPid(HWND owner, DWORD& outPid) {
    ManualPidWindow window(GetModuleHandleW(nullptr), owner, outPid);
    return window.show();
}

