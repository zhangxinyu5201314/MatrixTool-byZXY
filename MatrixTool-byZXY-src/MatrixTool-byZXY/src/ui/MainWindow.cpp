#include "ui/MainWindow.h"
#include "ui/LogViewerDialog.h"
#include "ui/PasteImportDialog.h"
#include "ui/PluginWarningDialog.h"
#include "ui/ProcessPickerDialog.h"
#include "common/Logger.h"
#include "common/StringUtil.h"
#include "mem/AddressResolver.h"
#include "resource.h"

#include <commdlg.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <initializer_list>
#include <utility>

#pragma comment(lib, "comdlg32.lib")

namespace {

const wchar_t* kMainWindowClass = L"MatrixTool-byZXYMainWindow";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT_PTR kLogFlushTimerId = 2;       // 第 1 层 full 日志批量落盘定时器
constexpr UINT kLogFlushIntervalMs = 500;      // 每 500ms 检查一次，只写有变化的待落盘内容
constexpr int kBaseClientW = 1040;
constexpr int kTopStripOffset = 24;                // 顶部“插件已加载”状态条占用的高度（96DPI 基准）
constexpr int kBaseClientH = 800 + kTopStripOffset;
constexpr size_t kMaxLogLines = 300;

enum ControlId : int {
    IDC_TAB = 100,
    // Page 0
    IDC_PICK_PROCESS_BTN = 101, IDC_MANUAL_PID_BTN, IDC_MODULE_COMBO, IDC_DETACH_BTN, IDC_ATTACH_INFO,
    IDC_ROWS_EDIT, IDC_COLS_EDIT, IDC_ELEM_COMBO, IDC_ORDER_COMBO, IDC_MULSIDE_COMBO, IDC_IGNORE_ROW_CHK,
    IDC_OFFX_EDIT, IDC_OFFY_EDIT, IDC_OFFZ_EDIT, IDC_STRIDE_EDIT,
    IDC_SRC_LIST, IDC_SRC_MODE_COMBO, IDC_SRC_COUNT_EDIT, IDC_SRC_ADDR_EDIT,
    IDC_SRC_ADD_BTN, IDC_SRC_UPDATE_BTN, IDC_SRC_DEL_BTN, IDC_APPLY_PAGE0_BTN,
    // Page 1
    IDC_AUTO_SCREEN_CHK, IDC_SCREEN_W_EDIT, IDC_SCREEN_H_EDIT, IDC_THICKNESS_EDIT, IDC_REFRESH_EDIT,
    IDC_COLOR_R_EDIT, IDC_COLOR_G_EDIT, IDC_COLOR_B_EDIT, IDC_COLOR_A_EDIT, IDC_CAPTURE_COMBO,
    IDC_OVERLAY_SHOW_BTN, IDC_OVERLAY_HIDE_BTN,
    IDC_HOTKEY_ENABLED_CHK, IDC_HK_PREV_EDIT, IDC_HK_NEXT_EDIT, IDC_HK_PREVGROUP_EDIT,
    IDC_HK_NEXTGROUP_EDIT, IDC_HK_LOCK_EDIT,
    IDC_CT_REAL_CHK, IDC_CSV_COL_EDIT, IDC_LAST_FILE_STATIC, IDC_APPLY_PAGE1_BTN,
    // Page 2
    IDC_IMPORT_BTN, IDC_APPEND_CHK, IDC_NEW_ADDR_EDIT, IDC_ADD_CAND_BTN, IDC_CLEAR_CAND_BTN,
    IDC_JUMP_CAND_BTN, IDC_CAND_INFO_STATIC, IDC_CAND_LIST,
    // Bottom (always visible)
    IDC_CONN_STATUS_STATIC, IDC_RUNTIME_STATUS_STATIC, IDC_LOG_EDIT,
    IDC_LOG_BTN,  // “日志 / 最近错误…”：查看错误快照、导出日志、打开日志目录
    // Top strip / plugin UI / paste
    IDC_PLUGIN_STATUS_STATIC,   // Tab 上方状态条：“插件已加载 · X官方 · Y第三方”
    IDC_PASTE_BTN,              // “候选矩阵”页“粘贴”按钮
    IDC_PLUGIN_COMBO,           // “设置”页活动插件下拉框（热切换）
    IDC_PLUGIN_INFO_STATIC,
    IDC_PLUGIN_PANEL            // “设置”页插件设置面板容器（可选导出 MtCreateSettingsPanel 的挂载点）
};

struct CandidateColumnDef {
    const wchar_t* title;
    int width; // 96 DPI 基准宽度
    int format;
};

const CandidateColumnDef kCandidateColumns[] = {
    {L"#", 44, LVCFMT_RIGHT},
    {L"组", 42, LVCFMT_RIGHT},
    {L"原始地址", 190, LVCFMT_LEFT},
    {L"解析地址", 145, LVCFMT_LEFT},
    {L"来源", 130, LVCFMT_LEFT},
    {L"状态", 385, LVCFMT_LEFT},
};
constexpr size_t kCandidateColumnCount = sizeof(kCandidateColumns) / sizeof(kCandidateColumns[0]);

std::wstring FormatDoubleCompact(double value) {
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%.3f", value);
    std::wstring s = buf;
    while (!s.empty() && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    return s;
}

std::wstring FormatSourceLine(const mtcfg::EntitySourceConfig& s, size_t index) {
    std::wstring r = L"#" + std::to_wstring(index + 1) + L"  ";
    if (s.isArray) r += L"[数组 ×" + std::to_wstring(s.count) + L"]  ";
    else r += L"[单个]  ";
    r += s.address;
    return r;
}

using AdjustWindowRectExForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);

BOOL CallAdjustWindowRectExForDpi(LPRECT rc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
    static AdjustWindowRectExForDpiFn fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi")));
    if (fn != nullptr) return fn(rc, style, menu, exStyle, dpi);
    return AdjustWindowRectEx(rc, style, menu, exStyle);
}

} // namespace

MainWindow::MainWindow(AppController& controller) : controller_(controller) {}

MainWindow::~MainWindow() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

bool MainWindow::create(HINSTANCE instance, int showCommand) {
    instance_ = instance;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MainWindow::WndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kMainWindowClass;
    // 主窗口图标使用 exe 内嵌资源（resources/app.ico）；加载失败时退回系统默认图标。
    wc.hIcon = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                             GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                             LR_DEFAULTCOLOR));
    if (wc.hIcon == nullptr) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                               LR_DEFAULTCOLOR));
    if (wc.hIconSm == nullptr) wc.hIconSm = wc.hIcon;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX; // 固定尺寸（不可拉伸）
    const DWORD exStyle = WS_EX_APPWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kMainWindowClass, L"MatrixTool-byZXY - 矩阵验证工具 · ZXY与AI开发 - 交流群330864502", style, CW_USEDEFAULT,
                           CW_USEDEFAULT, 800, 600, nullptr, nullptr, instance_, this);
    if (hwnd_ == nullptr) return false;
    ShowWindow(hwnd_, showCommand);
    UpdateWindow(hwnd_);
    return true;
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self != nullptr) return self->handleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MainWindow::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            return onCreate() ? 0 : -1;
        case WM_DESTROY:
            onDestroy();
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_COMMAND:
            onCommand(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
            return 0;
        case WM_NOTIFY:
            onNotify(reinterpret_cast<NMHDR*>(lParam));
            return 0;
        case WM_TIMER:
            if (wParam == kRefreshTimerId) {
                controller_.tick();
                return 0;
            }
            if (wParam == kLogFlushTimerId) {
                logging::Logger::instance().tick(); // 定时批量落盘 full.log（500ms 节流）
                return 0;
            }
            break;
        case WM_DPICHANGED:
            onDpiChanged(static_cast<int>(HIWORD(wParam)), reinterpret_cast<const RECT*>(lParam));
            return 0;
        case input::HotkeyManager::kMessage:
            onHotkeyMessage(wParam);
            return 0;
        case WM_CTLCOLORSTATIC: {
            // 装饰性标签/分组框（ID 0）透明背景；只读日志编辑框保持白底；禁用编辑框交回系统默认。
            HWND control = reinterpret_cast<HWND>(lParam);
            HDC dc = reinterpret_cast<HDC>(wParam);
            const int ctrlId = (control != nullptr) ? GetDlgCtrlID(control) : 0;
            if (ctrlId == 0) {
                SetBkMode(dc, TRANSPARENT);
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            }
            if (control == ctl(IDC_LOG_EDIT)) {
                SetBkColor(dc, GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            break;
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

int MainWindow::S(int v) const {
    return MulDiv(v, dpi_, 96);
}

HWND MainWindow::ctl(int id) const {
    return (hwnd_ != nullptr && id != 0) ? GetDlgItem(hwnd_, id) : nullptr;
}

HWND MainWindow::addControl(int id, int page, DWORD exStyle, const wchar_t* className, const wchar_t* text,
                            DWORD style, int x, int y, int w, int h) {
    HWND ctrlHwnd = CreateWindowExW(exStyle, className, text, style, 0, 0, 0, 0, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    if (ctrlHwnd == nullptr) return nullptr;
    if (font_ != nullptr) SendMessageW(ctrlHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    layoutItems_.push_back(LayoutItem{ctrlHwnd, x, y, w, h});
    allControls_.push_back(ctrlHwnd);
    if (page >= 0 && page < 3) pageControls_[page].push_back(ctrlHwnd);
    return ctrlHwnd;
}

void MainWindow::rebuildFont() {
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

void MainWindow::applyFontToAll() {
    for (HWND h : allControls_) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }
}

void MainWindow::placeAll() {
    const HWND topStatus = ctl(IDC_PLUGIN_STATUS_STATIC);
    for (const LayoutItem& item : layoutItems_) {
        // 顶部插件状态条固定在 96DPI 基准 y=4；其余控件整体下移 kTopStripOffset 给状态条腾出空间。
        const int yOff = (item.hwnd == topStatus) ? 0 : S(kTopStripOffset);
        SetWindowPos(item.hwnd, nullptr, S(item.x), S(item.y) + yOff, S(item.w), S(item.h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void MainWindow::resizeToBaseClientAndCenter() {
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    RECT rc{0, 0, S(kBaseClientW), S(kBaseClientH)};
    CallAdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, static_cast<UINT>(dpi_));
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int workW = work.right - work.left;
    const int workH = work.bottom - work.top;
    int x = work.left + std::max(0, (workW - winW) / 2);
    int y = work.top + std::max(0, (workH - winH) / 2);
    SetWindowPos(hwnd_, nullptr, x, y, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
}

void MainWindow::initTabItems() {
    HWND tab = ctl(IDC_TAB);
    if (tab == nullptr) return;
    TabCtrl_DeleteAllItems(tab);
    const wchar_t* names[3] = {L"连接与坐标", L"候选矩阵", L"设置"};
    for (int i = 0; i < 3; ++i) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(names[i]);
        TabCtrl_InsertItem(tab, i, &item);
    }
    TabCtrl_SetCurSel(tab, 0);
    activeTab_ = 0;
}

void MainWindow::updateTabPage() {
    for (int p = 0; p < 3; ++p) {
        const int cmd = (p == activeTab_) ? SW_SHOW : SW_HIDE;
        for (HWND h : pageControls_[p]) ShowWindow(h, cmd);
    }
}

void MainWindow::initCandidateColumns() {
    HWND list = ctl(IDC_CAND_LIST);
    if (list == nullptr) return;
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    for (size_t i = 0; i < kCandidateColumnCount; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        col.fmt = kCandidateColumns[i].format;
        col.cx = S(kCandidateColumns[i].width);
        col.pszText = const_cast<wchar_t*>(kCandidateColumns[i].title);
        col.iSubItem = static_cast<int>(i);
        ListView_InsertColumn(list, static_cast<int>(i), &col);
    }
}

void MainWindow::applyCandidateColumnWidths() {
    HWND list = ctl(IDC_CAND_LIST);
    if (list == nullptr) return;
    for (size_t i = 0; i < kCandidateColumnCount; ++i) {
        ListView_SetColumnWidth(list, static_cast<int>(i), S(kCandidateColumns[i].width));
    }
}

void MainWindow::updateAutoEditState() {
    const bool autoSize = getChecked(IDC_AUTO_SCREEN_CHK);
    if (HWND w = ctl(IDC_SCREEN_W_EDIT)) EnableWindow(w, autoSize ? FALSE : TRUE);
    if (HWND h = ctl(IDC_SCREEN_H_EDIT)) EnableWindow(h, autoSize ? FALSE : TRUE);
}

bool MainWindow::onCreate() {
    dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0) dpi_ = 96;
    rebuildFont();

    // 常用控件创建 lambda；所有坐标都是 96 DPI 基准值，实际位置由 placeAll() 缩放。
    auto groupBox = [&](int page, int x, int y, int w, int h, const wchar_t* title) {
        addControl(0, page, 0, L"BUTTON", title, WS_CHILD | WS_VISIBLE | BS_GROUPBOX, x, y, w, h);
    };
    auto label = [&](int page, int x, int y, int w, int h, const wchar_t* text, DWORD align = SS_LEFT) {
        addControl(0, page, 0, L"STATIC", text, WS_CHILD | WS_VISIBLE | align, x, y, w, h);
    };
    auto edit = [&](int id, int page, int x, int y, int w, int h) {
        addControl(id, page, 0, L"EDIT", L"",
                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL | ES_LEFT, x, y, w, h);
    };
    auto button = [&](int id, int page, int x, int y, int w, int h, const wchar_t* text) {
        addControl(id, page, 0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, x, y, w, h);
    };
    auto check = [&](int id, int page, int x, int y, int w, int h, const wchar_t* text) {
        addControl(id, page, 0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, x, y, w, h);
    };
    auto combo = [&](int id, int page, int x, int y, int w, std::initializer_list<const wchar_t*> items, int sel) {
        HWND h = addControl(id, page, 0, L"COMBOBOX", L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, x, y, w, 200);
        if (h == nullptr) return;
        for (const wchar_t* s : items) SendMessageW(h, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        SendMessageW(h, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
    };

    // ------------------------------ 顶部插件状态条 + 标签页容器 ------------------------------
    // 顶部（Tab 上方）：“插件已加载 · X官方 · Y第三方”；总数为 0 时隐藏（由 syncPluginUi 控制）。
    addControl(IDC_PLUGIN_STATUS_STATIC, -1, 0, L"STATIC", L"", WS_CHILD | SS_LEFT | SS_ENDELLIPSIS, 14, 4, 1012, 20);
    addControl(IDC_TAB, -1, 0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TCS_HOTTRACK, 10, 8, 1020, 654);

    // ============================== Page 0：连接与坐标 ==============================
    groupBox(0, 24, 42, 992, 72, L"目标进程与连接（选择进程后按 PID 附加；“模块名+偏移”按当前所选模块基址解析）");
    button(IDC_PICK_PROCESS_BTN, 0, 38, 64, 112, 28, L"选择进程…");
    addControl(IDC_ATTACH_INFO, 0, 0, L"STATIC", L"未附加", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 160, 67, 316, 22);
    label(0, 488, 70, 34, 20, L"模块");
    addControl(IDC_MODULE_COMBO, 0, 0, L"COMBOBOX", L"",
               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 524, 64, 240, 240);
    button(IDC_DETACH_BTN, 0, 772, 64, 60, 28, L"断开");
    button(IDC_MANUAL_PID_BTN, 0, 840, 64, 112, 28, L"手动 PID…");

    groupBox(0, 24, 120, 992, 70, L"矩阵布局（存储顺序与乘法约定相互独立；仅支持 4×4，默认行主序·行向量 float32）");
    label(0, 38, 152, 18, 20, L"行");
    edit(IDC_ROWS_EDIT, 0, 58, 148, 36, 24);
    label(0, 104, 152, 18, 20, L"列");
    edit(IDC_COLS_EDIT, 0, 124, 148, 36, 24);
    label(0, 168, 152, 56, 20, L"元素类型");
    combo(IDC_ELEM_COMBO, 0, 224, 148, 74, {L"float32", L"float64"}, 0);
    label(0, 304, 152, 54, 20, L"存储顺序");
    combo(IDC_ORDER_COMBO, 0, 360, 148, 82, {L"行主序", L"列主序"}, 0);
    label(0, 448, 152, 54, 20, L"乘法约定");
    combo(IDC_MULSIDE_COMBO, 0, 504, 148, 118, {L"行向量 v'=v·M", L"列向量 v'=M·v"}, 0);
    check(IDC_IGNORE_ROW_CHK, 0, 626, 150, 198, 22, L"忽略最后一行 (ignoreLastRow)");
    label(0, 828, 144, 184, 40, L"存储顺序管内存排布；乘法约定管平移/w；两者独立。");

    groupBox(0, 24, 196, 992, 66, L"实体坐标布局");
    label(0, 38, 226, 48, 20, L"X 偏移");
    edit(IDC_OFFX_EDIT, 0, 88, 222, 64, 24);
    label(0, 164, 226, 48, 20, L"Y 偏移");
    edit(IDC_OFFY_EDIT, 0, 214, 222, 64, 24);
    label(0, 290, 226, 48, 20, L"Z 偏移");
    edit(IDC_OFFZ_EDIT, 0, 340, 222, 64, 24);
    label(0, 416, 226, 40, 20, L"stride");
    edit(IDC_STRIDE_EDIT, 0, 460, 222, 74, 24);
    label(0, 548, 218, 452, 38,
          L"X/Y/Z 为 float32，默认 +0x0/+0x4/+0x8；实体数组按 stride（默认 0x2C）跳过朝向/血量等额外字段。");

    groupBox(0, 24, 268, 992, 326, L"实体坐标源（单个实体基址 / 实体数组）");
    addControl(IDC_SRC_LIST, 0, WS_EX_CLIENTEDGE, L"LISTBOX", L"",
               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 38, 292, 600, 230);
    label(0, 656, 294, 34, 20, L"模式");
    combo(IDC_SRC_MODE_COMBO, 0, 694, 290, 104, {L"单个实体", L"实体数组"}, 0);
    label(0, 806, 294, 34, 20, L"数量");
    edit(IDC_SRC_COUNT_EDIT, 0, 842, 290, 60, 24);
    label(0, 656, 322, 34, 20, L"地址");
    edit(IDC_SRC_ADDR_EDIT, 0, 694, 318, 254, 24);
    button(IDC_SRC_ADD_BTN, 0, 656, 350, 112, 28, L"添加为新源");
    button(IDC_SRC_UPDATE_BTN, 0, 774, 350, 112, 28, L"更新选中");
    button(IDC_SRC_DEL_BTN, 0, 892, 350, 108, 28, L"删除选中");
    label(0, 656, 390, 340, 190,
          L"• 单个：读取该地址处的 X/Y/Z。\n"
          L"• 数组：起始地址 + 索引 × stride，数量 1–4096。\n"
          L"• 地址支持 模块名+偏移（如 game.exe+1A2B3C；按上方当前所选模块基址解析）或纯十六进制绝对地址。\n"
          L"• 添加/更新/删除会立即应用并保存配置。\n"
          L"• 选中列表项会把内容载入右侧编辑框，修改后点“更新选中”。\n"
          L"• 坐标源顺序即实体顺序；每个实体在覆盖层画一条天线。");
    button(IDC_APPLY_PAGE0_BTN, 0, 848, 606, 160, 30, L"应用矩阵 / 坐标设置");

    // ============================== Page 2：设置（覆盖层 / 热键 / 导入 / 插件） ==============================
    groupBox(2, 24, 42, 992, 192, L"覆盖层（分层窗口 · 鼠标穿透 · 置顶 · 内置插件只画天线）");
    check(IDC_AUTO_SCREEN_CHK, 2, 38, 68, 176, 22, L"自动使用目标客户区宽高");
    label(2, 224, 72, 18, 20, L"宽");
    edit(IDC_SCREEN_W_EDIT, 2, 244, 66, 56, 24);
    label(2, 308, 72, 18, 20, L"高");
    edit(IDC_SCREEN_H_EDIT, 2, 328, 66, 56, 24);
    label(2, 396, 72, 54, 20, L"线宽(px)");
    edit(IDC_THICKNESS_EDIT, 2, 454, 66, 48, 24);
    label(2, 514, 72, 58, 20, L"刷新(ms)");
    edit(IDC_REFRESH_EDIT, 2, 574, 66, 48, 24);
    label(2, 634, 62, 372, 44,
          L"自动：实时取目标客户区（物理像素）。关闭后用固定宽高投影；覆盖层窗口始终覆盖目标客户区。刷新间隔 8–1000ms。");
    label(2, 38, 106, 14, 20, L"R");
    edit(IDC_COLOR_R_EDIT, 2, 54, 100, 42, 24);
    label(2, 104, 106, 14, 20, L"G");
    edit(IDC_COLOR_G_EDIT, 2, 120, 100, 42, 24);
    label(2, 170, 106, 14, 20, L"B");
    edit(IDC_COLOR_B_EDIT, 2, 186, 100, 42, 24);
    label(2, 236, 106, 14, 20, L"A");
    edit(IDC_COLOR_A_EDIT, 2, 252, 100, 42, 24);
    label(2, 306, 104, 114, 20, L"采集方式（仅预留）");
    combo(IDC_CAPTURE_COMBO, 2, 424, 100, 250, {L"Windows.Graphics.Capture（优先）", L"BitBlt（回退）"}, 0);
    label(2, 686, 96, 312, 44, L"本轮仅预留采集接口（WGC 优先、BitBlt 回退），不实现抓屏，也不显示游戏画面。");
    button(IDC_OVERLAY_SHOW_BTN, 2, 38, 138, 124, 28, L"显示覆盖层");
    button(IDC_OVERLAY_HIDE_BTN, 2, 172, 138, 112, 28, L"停止覆盖层");
    label(2, 296, 134, 700, 40,
          L"只画天线：从屏幕顶端 (投影X, 0) 到投影点 (投影X, 投影Y)；w ≤ 0 不绘制。覆盖层鼠标穿透、置顶、不抢焦点；独占全屏游戏请改用无边框/窗口化。");

    groupBox(2, 24, 242, 992, 132, L"热键（覆盖层显示中、且本工具窗口不在前台时生效；不拦截按键）");
    check(IDC_HOTKEY_ENABLED_CHK, 2, 38, 266, 100, 22, L"启用热键");
    label(2, 38, 298, 92, 20, L"组内上一个 ←");
    edit(IDC_HK_PREV_EDIT, 2, 134, 294, 64, 24);
    label(2, 212, 298, 92, 20, L"组内下一个 →");
    edit(IDC_HK_NEXT_EDIT, 2, 308, 294, 64, 24);
    label(2, 386, 298, 68, 20, L"上一组 ↑");
    edit(IDC_HK_PREVGROUP_EDIT, 2, 458, 294, 64, 24);
    label(2, 536, 298, 68, 20, L"下一组 ↓");
    edit(IDC_HK_NEXTGROUP_EDIT, 2, 608, 294, 64, 24);
    label(2, 686, 298, 68, 20, L"锁定/解锁");
    edit(IDC_HK_LOCK_EDIT, 2, 758, 294, 64, 24);
    label(2, 832, 290, 174, 44, L"键名：Left / Right / Up / Down / F8 / Home / End / PageUp / PageDown / 字母 / 数字。");
    label(2, 38, 324, 960, 40,
          L"←/→ 在当前组的候选间循环；↑/↓ 切换组（边界循环，并回到该组上次停留的候选）；锁定后禁止任何切换。长按只触发一次。");

    groupBox(2, 24, 382, 992, 112, L"候选矩阵导入选项");
    check(IDC_CT_REAL_CHK, 2, 38, 406, 440, 22, L"CT 文件优先使用 LastState.RealAddress（关闭则用 <Address>）");
    label(2, 500, 408, 140, 20, L"CSV 地址列（0-based）");
    edit(IDC_CSV_COL_EDIT, 2, 646, 404, 44, 24);
    label(2, 698, 402, 292, 40, L"表头含 address / 地址 等列名时自动按表头识别，并跳过表头行。");
    label(2, 38, 436, 96, 20, L"最近导入文件:");
    addControl(IDC_LAST_FILE_STATIC, 2, 0, L"STATIC", L"（无）", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 136, 436, 860, 22);
    label(2, 38, 464, 960, 20,
          L"支持 .ct（CT XML）、.txt（每行一个十六进制地址，忽略空行与 # / // 注释行）、.csv（取地址列）。导入或列表变更会解除锁定。");
    button(IDC_APPLY_PAGE1_BTN, 2, 848, 606, 160, 30, L"应用覆盖层 / 热键 / 导入设置");

    // ============================== Page 1：候选矩阵 ==============================
    button(IDC_IMPORT_BTN, 1, 32, 44, 132, 28, L"导入文件...");
    button(IDC_PASTE_BTN, 1, 172, 44, 72, 28, L"粘贴");
    check(IDC_APPEND_CHK, 1, 256, 48, 92, 22, L"追加导入");
    label(1, 356, 50, 32, 20, L"地址");
    edit(IDC_NEW_ADDR_EDIT, 1, 392, 44, 244, 24);
    button(IDC_ADD_CAND_BTN, 1, 644, 44, 56, 28, L"添加");
    button(IDC_CLEAR_CAND_BTN, 1, 708, 44, 56, 28, L"清空");
    button(IDC_JUMP_CAND_BTN, 1, 772, 44, 108, 28, L"切换到选中");
    addControl(IDC_CAND_INFO_STATIC, 1, 0, L"STATIC", L"当前候选: 无", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 32, 80, 960, 22);
    addControl(IDC_CAND_LIST, 1, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
               WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 32, 108, 960, 462);
    label(1, 32, 578, 960, 58,
          L"快捷键：←/→ 当前组内切换，↑/↓ 切换组，F8 锁定/解锁（覆盖层显示且本工具不在前台时）。\n"
          L"每 10 个候选为一组；双击列表项或点击[切换到选中]可直达（锁定状态下禁止切换）。\n"
          L"导入/追加/添加/清空会解除锁定。");

    // -------- 设置页 → 插件分组（活动插件热切换 + 可选插件设置面板容器） --------
    groupBox(2, 24, 500, 992, 102, L"插件（校验器 / 活动插件热切换 / 插件设置面板）");
    label(2, 38, 524, 62, 20, L"当前插件");
    addControl(IDC_PLUGIN_COMBO, 2, 0, L"COMBOBOX", L"",
               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 104, 520, 320, 260);
    addControl(IDC_PLUGIN_INFO_STATIC, 2, 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 438, 524, 562, 20);
    addControl(IDC_PLUGIN_PANEL, 2, WS_EX_CLIENTEDGE, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 38, 552, 962, 42);

    // ============================== 底部状态与日志（始终可见） ==============================
    addControl(IDC_CONN_STATUS_STATIC, -1, 0, L"STATIC", L"连接: 未附加", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 14, 668, 850, 20);
    addControl(IDC_RUNTIME_STATUS_STATIC, -1, 0, L"STATIC", L"未显示覆盖层", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 14, 690, 850, 20);
    button(IDC_LOG_BTN, -1, 880, 672, 146, 28, L"日志 / 最近错误…");
    addControl(IDC_LOG_EDIT, -1, 0, L"EDIT", L"",
               WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_LEFT,
               14, 714, 1012, 76);

    if (ctl(IDC_TAB) == nullptr || ctl(IDC_PICK_PROCESS_BTN) == nullptr || ctl(IDC_MODULE_COMBO) == nullptr ||
        ctl(IDC_CAND_LIST) == nullptr || ctl(IDC_LOG_EDIT) == nullptr || ctl(IDC_LOG_BTN) == nullptr ||
        ctl(IDC_PASTE_BTN) == nullptr || ctl(IDC_PLUGIN_STATUS_STATIC) == nullptr ||
        ctl(IDC_PLUGIN_COMBO) == nullptr || ctl(IDC_PLUGIN_PANEL) == nullptr) {
        return false;
    }
    pluginPanelHost_ = ctl(IDC_PLUGIN_PANEL);

    setText(IDC_SRC_COUNT_EDIT, L"1"); // 单个实体模式默认数量；切到数组时用户再改

    initTabItems();
    placeAll();
    initCandidateColumns();
    applyCandidateColumnWidths();
    updateTabPage();
    resizeToBaseClientAndCenter();
    updateAutoEditState();

    SetTimer(hwnd_, kRefreshTimerId, static_cast<UINT>(controller_.config().overlay.refreshIntervalMs), nullptr);
    // 日志批量落盘定时器：tick() 内部只在距上次落盘 ≥500ms 且有待写内容时才真正写盘，不会每帧刷盘。
    SetTimer(hwnd_, kLogFlushTimerId, kLogFlushIntervalMs, nullptr);
    controller_.setUi(this, hwnd_);
    refreshStateLabels();
    return true;
}

void MainWindow::onDestroy() {
    KillTimer(hwnd_, kRefreshTimerId);
    KillTimer(hwnd_, kLogFlushTimerId);
    // 通知插件销毁设置面板（若导出 MtDestroySettingsPanel）；容器子窗口随主窗口一起销毁。
    if (pluginPanelHwnd_ != nullptr) {
        controller_.destroyPluginPanel(pluginPanelPluginId_, pluginPanelHwnd_);
        pluginPanelHwnd_ = nullptr;
    }
    controller_.onUiClosing();
    PostQuitMessage(0);
}

void MainWindow::onDpiChanged(int newDpi, const RECT* suggested) {
    if (newDpi <= 0) newDpi = 96;
    dpi_ = newDpi;
    if (suggested != nullptr) {
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    rebuildFont();
    applyFontToAll();
    placeAll();
    applyCandidateColumnWidths();
}

void MainWindow::onTabChanged() {
    const int oldTab = activeTab_;
    const int sel = TabCtrl_GetCurSel(ctl(IDC_TAB));
    if (sel >= 0 && sel < 3) activeTab_ = sel;
    if (activeTab_ != oldTab) {
        static const wchar_t* kNames[3] = {L"连接与坐标", L"候选矩阵", L"设置"};
        logging::Logger::instance().logAction(L"切换Tab[主窗口]",
                                              L"页 " + std::to_wstring(oldTab + 1) + L" → " +
                                                  std::to_wstring(activeTab_ + 1),
                                              true, kNames[activeTab_]);
    }
    updateTabPage();
    SetFocus(hwnd_);
}

std::wstring MainWindow::getText(int id) const {
    HWND h = ctl(id);
    if (h == nullptr) return std::wstring();
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) return std::wstring();
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(h, &text[0], len + 1);
    text.resize(got > 0 ? static_cast<size_t>(got) : 0);
    return text;
}

void MainWindow::setText(int id, const std::wstring& text) {
    if (ctl(id) != nullptr) SetDlgItemTextW(hwnd_, id, text.c_str());
}

bool MainWindow::getChecked(int id) const {
    return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED;
}

void MainWindow::setChecked(int id, bool checked) {
    if (ctl(id) != nullptr) CheckDlgButton(hwnd_, id, checked ? BST_CHECKED : BST_UNCHECKED);
}

int MainWindow::getCurSel(int id) const {
    if (ctl(id) == nullptr) return -1;
    return static_cast<int>(SendDlgItemMessageW(hwnd_, id, CB_GETCURSEL, 0, 0));
}

void MainWindow::setCurSel(int id, int sel) {
    if (ctl(id) != nullptr) SendDlgItemMessageW(hwnd_, id, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
}

bool MainWindow::readIntEdit(int id, const wchar_t* label, int& out, std::wstring& error) const {
    const std::wstring s = util::Trim(getText(id));
    int v = 0;
    if (!util::ParseIntDec(s, v)) {
        error = std::wstring(L"字段“") + label + L"”必须是十进制整数（当前值: \"" + s + L"\"）";
        return false;
    }
    out = v;
    return true;
}

bool MainWindow::readDoubleEdit(int id, const wchar_t* label, double& out, std::wstring& error) const {
    const std::wstring s = util::Trim(getText(id));
    double v = 0.0;
    if (!util::ParseDoubleDec(s, v)) {
        error = std::wstring(L"字段“") + label + L"”必须是有限小数（当前值: \"" + s + L"\"）";
        return false;
    }
    out = v;
    return true;
}

bool MainWindow::readUInt32NumberEdit(int id, const wchar_t* label, uint32_t& out, std::wstring& error) const {
    const std::wstring s = util::Trim(getText(id));
    uint64_t v = 0;
    if (!util::ParseUInt64Number(s, v) || v > 0xFFFFFFFFull) {
        error = std::wstring(L"字段“") + label + L"”必须是 0x 十六进制或十进制非负整数（≤ 0xFFFFFFFF；当前值: \"" + s + L"\"）";
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

void MainWindow::syncSourceList() {
    HWND list = ctl(IDC_SRC_LIST);
    if (list == nullptr) return;
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    const auto& sources = controller_.config().entity.sources;
    for (size_t i = 0; i < sources.size(); ++i) {
        const std::wstring line = FormatSourceLine(sources[i], i);
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
    }
    SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
}

void MainWindow::syncSourceEditorFromSelection() {
    HWND list = ctl(IDC_SRC_LIST);
    if (list == nullptr) return;
    const int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
    const auto& sources = controller_.config().entity.sources;
    if (sel < 0 || static_cast<size_t>(sel) >= sources.size()) return;
    const mtcfg::EntitySourceConfig& src = sources[static_cast<size_t>(sel)];
    setCurSel(IDC_SRC_MODE_COMBO, src.isArray ? 1 : 0);
    setText(IDC_SRC_ADDR_EDIT, src.address);
    setText(IDC_SRC_COUNT_EDIT, std::to_wstring(src.isArray ? src.count : 1));
}

void MainWindow::syncControlsFromConfig() {
    const mtcfg::Config& c = controller_.config();

    // 进程名/模块名不再由编辑框输入（进程选择器 + 模块下拉框取代），这里不再回填旧编辑框。
    setText(IDC_ROWS_EDIT, std::to_wstring(c.matrix.rows));
    setText(IDC_COLS_EDIT, std::to_wstring(c.matrix.cols));
    setCurSel(IDC_ELEM_COMBO, c.matrix.elementType == matrixmath::MatrixElementType::Float64 ? 1 : 0);
    setCurSel(IDC_ORDER_COMBO, c.matrix.order == matrixmath::MatrixStorageOrder::ColumnMajor ? 1 : 0);
    setCurSel(IDC_MULSIDE_COMBO, c.matrix.mulSide == matrixmath::MatrixMulSide::ColumnVector ? 1 : 0);
    setChecked(IDC_IGNORE_ROW_CHK, c.matrix.ignoreLastRow);

    setText(IDC_OFFX_EDIT, util::Hex(c.entity.offsetX));
    setText(IDC_OFFY_EDIT, util::Hex(c.entity.offsetY));
    setText(IDC_OFFZ_EDIT, util::Hex(c.entity.offsetZ));
    setText(IDC_STRIDE_EDIT, util::Hex(c.entity.stride));
    syncSourceList();

    setChecked(IDC_AUTO_SCREEN_CHK, c.screen.autoSize);
    setText(IDC_SCREEN_W_EDIT, std::to_wstring(c.screen.width));
    setText(IDC_SCREEN_H_EDIT, std::to_wstring(c.screen.height));

    setText(IDC_COLOR_R_EDIT, std::to_wstring(c.overlay.lineColor.r));
    setText(IDC_COLOR_G_EDIT, std::to_wstring(c.overlay.lineColor.g));
    setText(IDC_COLOR_B_EDIT, std::to_wstring(c.overlay.lineColor.b));
    setText(IDC_COLOR_A_EDIT, std::to_wstring(c.overlay.lineColor.a));
    setText(IDC_THICKNESS_EDIT, FormatDoubleCompact(c.overlay.thickness));
    setText(IDC_REFRESH_EDIT, std::to_wstring(c.overlay.refreshIntervalMs));
    setCurSel(IDC_CAPTURE_COMBO, util::EqualsIgnoreCase(c.capture.method, L"bitblt") ? 1 : 0);

    setChecked(IDC_HOTKEY_ENABLED_CHK, c.hotkeys.enabled);
    setText(IDC_HK_PREV_EDIT, c.hotkeys.previous);
    setText(IDC_HK_NEXT_EDIT, c.hotkeys.next);
    setText(IDC_HK_PREVGROUP_EDIT, c.hotkeys.prevGroup);
    setText(IDC_HK_NEXTGROUP_EDIT, c.hotkeys.nextGroup);
    setText(IDC_HK_LOCK_EDIT, c.hotkeys.toggleLock);

    setChecked(IDC_CT_REAL_CHK, c.import.ctPreferRealAddress);
    setText(IDC_CSV_COL_EDIT, std::to_wstring(c.import.csvAddressColumn));
    setText(IDC_LAST_FILE_STATIC, c.import.lastFilePath.empty() ? std::wstring(L"（无）") : c.import.lastFilePath);

    updateAutoEditState();
    syncModuleCombo();
}

void MainWindow::syncActiveCandidateInList() {
    HWND list = ctl(IDC_CAND_LIST);
    if (list == nullptr) return;
    const CandidateManager& cand = controller_.candidates();
    syncingList_ = true;
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (cand.hasCurrent()) {
        const int idx = static_cast<int>(cand.activeIndex());
        ListView_SetItemState(list, idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, idx, FALSE);
    }
    syncingList_ = false;
}

void MainWindow::rebuildCandidateList() {
    HWND list = ctl(IDC_CAND_LIST);
    if (list == nullptr) return;
    syncingList_ = true;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);

    const auto& items = controller_.candidates().items();
    for (size_t i = 0; i < items.size(); ++i) {
        const std::wstring indexText = std::to_wstring(i + 1);
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = static_cast<int>(i);
        item.iSubItem = 0;
        item.pszText = const_cast<wchar_t*>(indexText.c_str());
        item.lParam = static_cast<LPARAM>(i);
        const int row = ListView_InsertItem(list, &item);
        if (row < 0) continue;

        const std::wstring groupText = std::to_wstring(i / CandidateManager::kGroupSize + 1);
        const std::wstring resolvedText = items[i].resolvedOk ? util::Hex(items[i].resolved) : std::wstring(L"—");
        const std::wstring& spec = items[i].spec;
        const std::wstring& source = items[i].source;
        const std::wstring& status = items[i].status;
        ListView_SetItemText(list, row, 1, const_cast<wchar_t*>(groupText.c_str()));
        ListView_SetItemText(list, row, 2, const_cast<wchar_t*>(spec.c_str()));
        ListView_SetItemText(list, row, 3, const_cast<wchar_t*>(resolvedText.c_str()));
        ListView_SetItemText(list, row, 4, const_cast<wchar_t*>(source.c_str()));
        ListView_SetItemText(list, row, 5, const_cast<wchar_t*>(status.c_str()));
    }

    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
    syncingList_ = false;
    syncActiveCandidateInList();
}

void MainWindow::refreshStateLabels() {
    setText(IDC_ATTACH_INFO, controller_.attachProcessText());
    setText(IDC_CONN_STATUS_STATIC, controller_.connectionText());
    setText(IDC_RUNTIME_STATUS_STATIC, controller_.runtimeText());
    setText(IDC_CAND_INFO_STATIC, controller_.candidateSummary());
    const std::wstring& lastFile = controller_.config().import.lastFilePath;
    setText(IDC_LAST_FILE_STATIC, lastFile.empty() ? std::wstring(L"（无）") : lastFile);
    syncModuleCombo();
    if (HWND h = ctl(IDC_DETACH_BTN)) EnableWindow(h, controller_.isAttached() ? TRUE : FALSE);
    if (HWND h = ctl(IDC_MODULE_COMBO)) EnableWindow(h, controller_.isAttached() ? TRUE : FALSE);
    if (HWND h = ctl(IDC_OVERLAY_HIDE_BTN)) EnableWindow(h, controller_.isOverlayVisible() ? TRUE : FALSE);
    syncPluginUi();
}

// 同步“模块”下拉框：显示“模块名  @ 0x基址”，默认选中主 exe 模块 / 控制器当前所选模块。
// 用签名判断是否需要重建，避免每帧状态通知都重置下拉框（用户正在展开下拉框时尤其重要）。
void MainWindow::syncModuleCombo() {
    HWND combo = ctl(IDC_MODULE_COMBO);
    if (combo == nullptr) return;

    const bool attached = controller_.isAttached();
    const std::vector<memory::ModuleInfo>& modules = controller_.modules();
    std::wstring sig;
    if (attached) {
        sig = L"pid=" + controller_.config().process.processName + L"|n=" + std::to_wstring(modules.size()) +
              L"|sel=" + controller_.config().process.moduleName;
        if (!modules.empty()) {
            sig += L"|first=" + util::Hex(modules.front().base) + L"|last=" + util::Hex(modules.back().base);
        }
    } else {
        sig = L"detached";
    }
    if (sig == moduleComboSignature_) return;
    moduleComboSignature_ = sig;

    updatingModuleCombo_ = true;
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    if (!attached || modules.empty()) {
        updatingModuleCombo_ = false;
        return;
    }

    // 主 exe 模块排第一（默认选中）；其余模块按名称排序，DLL 较多时便于查找。
    memory::ModuleInfo mainInfo;
    const bool hasMain = controller_.mainModule(mainInfo);
    std::vector<const memory::ModuleInfo*> ordered;
    ordered.reserve(modules.size());
    for (const memory::ModuleInfo& m : modules) {
        if (hasMain && m.base == mainInfo.base && util::EqualsIgnoreCase(m.name, mainInfo.name)) {
            ordered.insert(ordered.begin(), &m);
        } else {
            ordered.push_back(&m);
        }
    }
    const size_t firstRest = (hasMain && !ordered.empty()) ? 1 : 0;
    std::sort(ordered.begin() + static_cast<std::ptrdiff_t>(firstRest), ordered.end(),
              [](const memory::ModuleInfo* a, const memory::ModuleInfo* b) {
                  return util::ToLowerAscii(a->name) < util::ToLowerAscii(b->name);
              });

    const std::wstring& selectedName = controller_.config().process.moduleName;
    int selectedIndex = 0; // 默认主 exe 模块（排第一）
    for (const memory::ModuleInfo* m : ordered) {
        const std::wstring text = m->name + L"  @ " + util::Hex(m->base);
        const LRESULT pos = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        if (pos == CB_ERR) continue;
        if (!selectedName.empty() && util::EqualsIgnoreCase(m->name, selectedName)) {
            selectedIndex = static_cast<int>(pos);
        }
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selectedIndex), 0);
    updatingModuleCombo_ = false;
}

void MainWindow::appendLogLine(const std::wstring& line) {
    logLines_.push_back(line);
    while (logLines_.size() > kMaxLogLines) logLines_.pop_front();
    std::wstring all;
    for (const std::wstring& l : logLines_) {
        all += l;
        all += L"\r\n";
    }
    HWND log = ctl(IDC_LOG_EDIT);
    if (log == nullptr) return;
    SetWindowTextW(log, all.c_str());
    const int len = GetWindowTextLengthW(log);
    SendMessageW(log, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    SendMessageW(log, EM_SCROLLCARET, 0, 0);
}

void MainWindow::appendLogText(const std::wstring& message) {
    appendLogLine(util::FormatTimestamp() + message);
}

void MainWindow::uiNotifyConfigLoaded() {
    syncControlsFromConfig();
    refreshStateLabels();
}

void MainWindow::uiNotifyCandidatesChanged() {
    rebuildCandidateList();
    refreshStateLabels();
}

void MainWindow::uiNotifyActiveCandidate() {
    syncActiveCandidateInList();
    refreshStateLabels();
}

void MainWindow::uiNotifyState() {
    refreshStateLabels();
}

void MainWindow::uiNotifyLog(const std::wstring& line) {
    appendLogLine(line);
}

void MainWindow::restartTimer() {
    KillTimer(hwnd_, kRefreshTimerId);
    const int interval = controller_.config().overlay.refreshIntervalMs;
    SetTimer(hwnd_, kRefreshTimerId, static_cast<UINT>(std::max(8, std::min(1000, interval))), nullptr);
}

void MainWindow::showErrorBox(const wchar_t* title, const std::wstring& message) const {
    MessageBoxW(hwnd_, message.c_str(), title, MB_OK | MB_ICONWARNING);
}

bool MainWindow::collectConfig(mtcfg::Config& draft, std::wstring& error) const {
    draft = controller_.config();
    // process.name / process.module 由“选择进程 + 模块下拉框”维护，界面不再有对应编辑框，保持 controller 值。

    if (!readIntEdit(IDC_ROWS_EDIT, L"矩阵行数", draft.matrix.rows, error)) return false;
    if (!readIntEdit(IDC_COLS_EDIT, L"矩阵列数", draft.matrix.cols, error)) return false;
    const int elemSel = getCurSel(IDC_ELEM_COMBO);
    if (elemSel < 0 || elemSel > 1) {
        error = L"元素类型下拉框未选择";
        return false;
    }
    draft.matrix.elementType = (elemSel == 1) ? matrixmath::MatrixElementType::Float64
                                              : matrixmath::MatrixElementType::Float32;
    const int orderSel = getCurSel(IDC_ORDER_COMBO);
    if (orderSel < 0 || orderSel > 1) {
        error = L"存储顺序下拉框未选择";
        return false;
    }
    draft.matrix.order = (orderSel == 1) ? matrixmath::MatrixStorageOrder::ColumnMajor
                                         : matrixmath::MatrixStorageOrder::RowMajor;
    const int mulSideSel = getCurSel(IDC_MULSIDE_COMBO);
    if (mulSideSel < 0 || mulSideSel > 1) {
        error = L"乘法约定下拉框未选择";
        return false;
    }
    draft.matrix.mulSide = (mulSideSel == 1) ? matrixmath::MatrixMulSide::ColumnVector
                                             : matrixmath::MatrixMulSide::RowVector;
    draft.matrix.ignoreLastRow = getChecked(IDC_IGNORE_ROW_CHK);

    if (!readUInt32NumberEdit(IDC_OFFX_EDIT, L"X 偏移", draft.entity.offsetX, error)) return false;
    if (!readUInt32NumberEdit(IDC_OFFY_EDIT, L"Y 偏移", draft.entity.offsetY, error)) return false;
    if (!readUInt32NumberEdit(IDC_OFFZ_EDIT, L"Z 偏移", draft.entity.offsetZ, error)) return false;
    if (!readUInt32NumberEdit(IDC_STRIDE_EDIT, L"实体 stride", draft.entity.stride, error)) return false;
    // draft.entity.sources 来自 controller_.config()，只能由坐标源按钮修改并立即应用。

    draft.screen.autoSize = getChecked(IDC_AUTO_SCREEN_CHK);
    if (!readIntEdit(IDC_SCREEN_W_EDIT, L"屏幕宽", draft.screen.width, error)) return false;
    if (!readIntEdit(IDC_SCREEN_H_EDIT, L"屏幕高", draft.screen.height, error)) return false;

    if (!readIntEdit(IDC_COLOR_R_EDIT, L"颜色 R", draft.overlay.lineColor.r, error)) return false;
    if (!readIntEdit(IDC_COLOR_G_EDIT, L"颜色 G", draft.overlay.lineColor.g, error)) return false;
    if (!readIntEdit(IDC_COLOR_B_EDIT, L"颜色 B", draft.overlay.lineColor.b, error)) return false;
    if (!readIntEdit(IDC_COLOR_A_EDIT, L"颜色 A", draft.overlay.lineColor.a, error)) return false;
    if (!readDoubleEdit(IDC_THICKNESS_EDIT, L"线宽", draft.overlay.thickness, error)) return false;
    if (!readIntEdit(IDC_REFRESH_EDIT, L"刷新间隔", draft.overlay.refreshIntervalMs, error)) return false;

    const int captureSel = getCurSel(IDC_CAPTURE_COMBO);
    if (captureSel < 0 || captureSel > 1) {
        error = L"采集方式下拉框未选择";
        return false;
    }
    draft.capture.method = (captureSel == 1) ? L"bitblt" : L"wgc";

    draft.hotkeys.enabled = getChecked(IDC_HOTKEY_ENABLED_CHK);
    draft.hotkeys.previous = util::Trim(getText(IDC_HK_PREV_EDIT));
    draft.hotkeys.next = util::Trim(getText(IDC_HK_NEXT_EDIT));
    draft.hotkeys.prevGroup = util::Trim(getText(IDC_HK_PREVGROUP_EDIT));
    draft.hotkeys.nextGroup = util::Trim(getText(IDC_HK_NEXTGROUP_EDIT));
    draft.hotkeys.toggleLock = util::Trim(getText(IDC_HK_LOCK_EDIT));

    draft.import.ctPreferRealAddress = getChecked(IDC_CT_REAL_CHK);
    if (!readIntEdit(IDC_CSV_COL_EDIT, L"CSV 地址列", draft.import.csvAddressColumn, error)) return false;
    return true;
}

bool MainWindow::collectApplyAndSync(bool showErrors, std::wstring* errorOut) {
    mtcfg::Config draft;
    std::wstring error;
    if (!collectConfig(draft, error) || !controller_.applyConfig(draft, error)) {
        if (showErrors) showErrorBox(L"设置无效", error);
        appendLogText(L"应用设置失败: " + error);
        if (errorOut != nullptr) *errorOut = error;
        return false;
    }
    syncControlsFromConfig();
    restartTimer();
    refreshStateLabels();
    return true;
}

bool MainWindow::applyDraft(mtcfg::Config& draft, const wchar_t* errorTitle) {
    std::wstring error;
    if (!controller_.applyConfig(draft, error)) {
        showErrorBox(errorTitle, error);
        appendLogText(std::wstring(L"应用失败: ") + error);
        return false;
    }
    syncControlsFromConfig();
    restartTimer();
    refreshStateLabels();
    return true;
}

void MainWindow::onPickProcess() {
    logging::ActionScope act(L"点击[选择进程…]");
    // 打开模态进程选择器（记住上次所在 Tab）。选择器只枚举并返回 PID，不持有任何进程句柄；
    // 真正的附加在关闭后由本窗口调用 controller_.attachByPid() 完成（句柄只归 MemoryReader）。
    ProcessPickerDialog dialog(GetModuleHandleW(nullptr), hwnd_, controller_.pickerLastTab());
    ProcessPickerResult result;
    std::wstring error;
    const bool shown = dialog.showModal(result, error);
    if (!shown) {
        act.fail(error);
        showErrorBox(L"选择进程", error);
        appendLogText(L"打开进程选择器失败: " + error);
        refreshStateLabels();
        return;
    }
    controller_.rememberPickerTab(result.lastTab);
    if (!result.accepted || result.pid == 0) {
        act.ok(L"已取消");
        refreshStateLabels();
        return;
    }
    std::wstring attachError;
    if (!controller_.attachByPid(result.pid, attachError)) {
        act.fail(attachError);
        // 自动修复可能已发起“以管理员身份重启”，此时不再弹错误框（窗口即将关闭）。
        if (!controller_.relaunchPending()) showErrorBox(L"附加失败", attachError);
        appendLogText(L"附加失败: " + attachError);
    } else {
        act.ok(L"PID=" + std::to_wstring(result.pid) + L" 已附加");
    }
    refreshStateLabels();
}

void MainWindow::onManualPid() {
    logging::ActionScope act(L"点击[手动 PID…]");
    DWORD pid = 0;
    if (!ProcessPickerDialog::PromptForPid(hwnd_, pid)) {
        act.ok(L"已取消");
        return;
    }
    std::wstring error;
    if (!controller_.attachByPid(pid, error)) {
        act.fail(error);
        if (!controller_.relaunchPending()) showErrorBox(L"附加失败", error);
        appendLogText(L"附加失败: " + error);
    } else {
        act.ok(L"PID=" + std::to_wstring(pid) + L" 已附加");
    }
    refreshStateLabels();
}

void MainWindow::onModuleChanged() {
    if (updatingModuleCombo_) return;
    HWND combo = ctl(IDC_MODULE_COMBO);
    if (combo == nullptr || !controller_.isAttached()) return;
    const int sel = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    if (sel < 0) return;
    wchar_t buf[512] = {};
    const LRESULT len = SendMessageW(combo, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(buf));
    if (len <= 0) return;
    std::wstring text(buf, static_cast<size_t>(len));
    const size_t sep = text.find(L"  @ ");
    const std::wstring moduleName = util::Trim(sep == std::wstring::npos ? text : text.substr(0, sep));
    if (moduleName.empty()) return;

    logging::ActionScope act(L"切换模块", moduleName);
    std::wstring error;
    if (!controller_.setActiveModule(moduleName, error)) {
        act.fail(error);
        showErrorBox(L"切换模块失败", error);
        appendLogText(L"切换模块失败: " + error);
        moduleComboSignature_.clear(); // 强制按控制器当前状态恢复下拉框选中项
        syncModuleCombo();
        refreshStateLabels();
        return;
    }
    act.ok(L"地址解析基址已切换");
    refreshStateLabels();
}

void MainWindow::onDetach() {
    logging::ActionScope act(L"点击[断开]");
    controller_.detach();
    act.ok(L"已断开");
    refreshStateLabels();
}

void MainWindow::onShowOverlay() {
    logging::ActionScope act(L"点击[显示覆盖层]");
    if (!collectApplyAndSync(true)) {
        act.fail(L"设置校验/应用失败");
        return;
    }
    std::wstring error;
    if (!controller_.showOverlay(error)) {
        act.fail(error);
        if (!controller_.relaunchPending()) showErrorBox(L"无法显示覆盖层", error);
    } else {
        act.ok(L"覆盖层已显示");
    }
    refreshStateLabels();
}

void MainWindow::onHideOverlay() {
    logging::ActionScope act(L"点击[停止覆盖层]");
    controller_.hideOverlay();
    act.ok(L"覆盖层已停止");
    refreshStateLabels();
}

void MainWindow::onSourceAdd() {
    logging::ActionScope act(L"点击[添加为新源]");
    mtcfg::Config draft;
    std::wstring error;
    if (!collectConfig(draft, error)) {
        act.fail(error);
        showErrorBox(L"实体坐标源", error);
        appendLogText(L"添加实体坐标源失败: " + error);
        return;
    }
    mtcfg::EntitySourceConfig src;
    src.isArray = (getCurSel(IDC_SRC_MODE_COMBO) == 1);
    src.address = util::Trim(getText(IDC_SRC_ADDR_EDIT));
    int count = 1;
    if (src.isArray && !readIntEdit(IDC_SRC_COUNT_EDIT, L"数组数量", count, error)) {
        act.fail(error);
        showErrorBox(L"实体坐标源", error);
        appendLogText(L"添加实体坐标源失败: " + error);
        return;
    }
    src.count = src.isArray ? count : 1;
    const memory::ParsedAddress parsed = memory::ParseAddressSpec(src.address);
    if (parsed.kind == memory::AddressKind::Invalid) {
        act.fail(parsed.error);
        showErrorBox(L"实体坐标源", L"地址无效：" + parsed.error);
        appendLogText(L"添加实体坐标源失败: " + parsed.error);
        return;
    }
    draft.entity.sources.push_back(src);
    if (!applyDraft(draft, L"实体坐标源无效")) {
        act.fail(L"应用失败");
        return;
    }
    act.ok(src.address);
    appendLogText(L"已添加实体坐标源 " + FormatSourceLine(src, controller_.config().entity.sources.size() - 1));
}

void MainWindow::onSourceUpdate() {
    logging::ActionScope act(L"点击[更新选中坐标源]");
    HWND list = ctl(IDC_SRC_LIST);
    const int sel = (list != nullptr) ? static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0)) : -1;
    if (sel < 0) {
        act.fail(L"未选择坐标源");
        showErrorBox(L"实体坐标源", L"请先在左侧列表中选择要更新的坐标源。");
        return;
    }
    mtcfg::Config draft;
    std::wstring error;
    if (!collectConfig(draft, error)) {
        act.fail(error);
        showErrorBox(L"实体坐标源", error);
        appendLogText(L"更新实体坐标源失败: " + error);
        return;
    }
    if (static_cast<size_t>(sel) >= draft.entity.sources.size()) {
        act.fail(L"列表选中项失效");
        showErrorBox(L"实体坐标源", L"列表选中项已失效，请重新选择。");
        return;
    }
    mtcfg::EntitySourceConfig src;
    src.isArray = (getCurSel(IDC_SRC_MODE_COMBO) == 1);
    src.address = util::Trim(getText(IDC_SRC_ADDR_EDIT));
    int count = 1;
    if (src.isArray && !readIntEdit(IDC_SRC_COUNT_EDIT, L"数组数量", count, error)) {
        act.fail(error);
        showErrorBox(L"实体坐标源", error);
        appendLogText(L"更新实体坐标源失败: " + error);
        return;
    }
    src.count = src.isArray ? count : 1;
    const memory::ParsedAddress parsed = memory::ParseAddressSpec(src.address);
    if (parsed.kind == memory::AddressKind::Invalid) {
        act.fail(parsed.error);
        showErrorBox(L"实体坐标源", L"地址无效：" + parsed.error);
        appendLogText(L"更新实体坐标源失败: " + parsed.error);
        return;
    }
    draft.entity.sources[static_cast<size_t>(sel)] = src;
    if (!applyDraft(draft, L"实体坐标源无效")) {
        act.fail(L"应用失败");
        return;
    }
    act.ok(src.address);
    appendLogText(L"已更新实体坐标源 " + FormatSourceLine(src, static_cast<size_t>(sel)));
}

void MainWindow::onSourceDelete() {
    logging::ActionScope act(L"点击[删除选中坐标源]");
    HWND list = ctl(IDC_SRC_LIST);
    const int sel = (list != nullptr) ? static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0)) : -1;
    if (sel < 0) {
        act.fail(L"未选择坐标源");
        showErrorBox(L"实体坐标源", L"请先在左侧列表中选择要删除的坐标源。");
        return;
    }
    mtcfg::Config draft;
    std::wstring error;
    if (!collectConfig(draft, error)) {
        act.fail(error);
        showErrorBox(L"实体坐标源", error);
        appendLogText(L"删除实体坐标源失败: " + error);
        return;
    }
    if (static_cast<size_t>(sel) >= draft.entity.sources.size()) {
        act.fail(L"列表选中项失效");
        showErrorBox(L"实体坐标源", L"列表选中项已失效，请重新选择。");
        return;
    }
    const std::wstring removed = FormatSourceLine(draft.entity.sources[static_cast<size_t>(sel)], static_cast<size_t>(sel));
    draft.entity.sources.erase(draft.entity.sources.begin() + sel);
    if (!applyDraft(draft, L"无法删除实体坐标源")) {
        act.fail(L"应用失败");
        return;
    }
    act.ok(removed);
    appendLogText(L"已删除实体坐标源 " + removed);
}

void MainWindow::onImport() {
    logging::ActionScope act(L"点击[导入文件…]");
    if (!collectApplyAndSync(true)) {
        act.fail(L"设置校验/应用失败");
        return;
    }

    std::vector<wchar_t> fileBuffer(32768, L'\0');
    const std::wstring& last = controller_.config().import.lastFilePath;
    const std::wstring initialDir = last.empty() ? std::wstring() : util::DirectoryOf(last);
    static const wchar_t kFilter[] =
        L"支持的候选文件 (*.ct;*.csv;*.txt)\0*.ct;*.csv;*.txt\0"
        L"Cheat Engine 表格 (*.ct)\0*.ct\0"
        L"CSV (*.csv)\0*.csv\0"
        L"文本 (*.txt)\0*.txt\0"
        L"所有文件 (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = kFilter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = fileBuffer.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuffer.size());
    ofn.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
    ofn.lpstrTitle = L"导入候选矩阵地址（.ct / .txt / .csv）";
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&ofn) == FALSE) {
        act.ok(L"已取消文件选择");
        return;
    }

    const std::wstring path = fileBuffer.data();
    const bool append = getChecked(IDC_APPEND_CHK);
    std::wstring summary;
    std::wstring error;
    if (!controller_.importCandidates(path, append, summary, error)) {
        act.fail(error);
        showErrorBox(L"导入失败", error);
        return;
    }
    act.ok(summary);
    syncControlsFromConfig(); // 更新“最近导入文件”等控件；导入选项已在打开对话框前应用
    restartTimer();
    refreshStateLabels();
}

void MainWindow::onAddCandidate() {
    const std::wstring spec = util::Trim(getText(IDC_NEW_ADDR_EDIT));
    logging::ActionScope act(L"点击[添加候选]", spec);
    std::wstring error;
    if (!controller_.addCandidate(spec, error)) {
        act.fail(error);
        showErrorBox(L"添加候选失败", error);
        return;
    }
    act.ok(L"已添加");
    if (HWND editHwnd = ctl(IDC_NEW_ADDR_EDIT)) SetWindowTextW(editHwnd, L"");
    refreshStateLabels();
}

void MainWindow::onJumpSelected() {
    logging::ActionScope act(L"点击[切换到选中]");
    HWND list = ctl(IDC_CAND_LIST);
    const int sel = (list != nullptr) ? ListView_GetNextItem(list, -1, LVNI_SELECTED) : -1;
    if (sel < 0) {
        act.fail(L"未选择候选");
        appendLogText(L"切换候选: 请先在列表中选择一项");
        return;
    }
    std::wstring error;
    if (!controller_.jumpToCandidate(static_cast<size_t>(sel), error)) {
        act.fail(error);
        showErrorBox(L"无法切换候选", error);
        return;
    }
    act.ok(L"切到 #" + std::to_wstring(controller_.candidates().activeIndex() + 1));
    refreshStateLabels();
}

void MainWindow::onCandidateDoubleClick(int index) {
    if (index < 0) return;
    logging::ActionScope act(L"双击候选列表", L"行 " + std::to_wstring(index + 1));
    std::wstring error;
    if (!controller_.jumpToCandidate(static_cast<size_t>(index), error)) {
        act.fail(error);
        showErrorBox(L"无法切换候选", error);
        return;
    }
    act.ok(L"切到 #" + std::to_wstring(controller_.candidates().activeIndex() + 1));
    refreshStateLabels();
}

void MainWindow::onClearCandidates() {
    logging::ActionScope act(L"点击[清空候选]");
    const size_t count = controller_.candidates().count();
    if (count == 0) {
        act.ok(L"列表已为空");
        return;
    }
    const std::wstring message = L"确定清空全部 " + std::to_wstring(count) +
                                 L" 个候选矩阵吗？\n当前矩阵、分组记忆位置与锁定状态都会被清除（已导入文件不受影响）。";
    if (MessageBoxW(hwnd_, message.c_str(), L"清空候选矩阵", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        act.ok(L"已取消");
        return;
    }
    controller_.clearCandidates();
    act.ok(L"已清空 " + std::to_wstring(count) + L" 个候选");
    refreshStateLabels();
}

void MainWindow::onOpenLogViewer() {
    logging::ActionScope act(L"点击[日志 / 最近错误…]");
    LogViewerDialog dialog(GetModuleHandleW(nullptr), hwnd_);
    std::wstring error;
    if (!dialog.showModal(error)) {
        act.fail(error);
        showErrorBox(L"日志查看器", error);
        return;
    }
    act.ok(L"已关闭");
}

bool MainWindow::uiConfirmUnofficialPlugin(const std::wstring& dllPath, const std::wstring& dllFileName,
                                           const std::wstring& signatureDetail) {
    // 非官方插件（未签名/验签失败）：每次启动都弹安全警告框；默认“拒绝加载”，红色“继续加载”。
    return pluginui::ConfirmUnofficialPlugin(hwnd_, dllFileName, dllPath, signatureDetail);
}

void MainWindow::syncPluginUi() {
    // 1) 顶部状态条：“插件已加载 · X官方 · Y第三方”；总数为 0 时隐藏。
    const std::wstring status = controller_.pluginStatusText();
    if (HWND h = ctl(IDC_PLUGIN_STATUS_STATIC)) {
        setText(IDC_PLUGIN_STATUS_STATIC, status);
        ShowWindow(h, status.empty() ? SW_HIDE : SW_SHOW);
    }

    // 2) 插件下拉框（活动插件 + 已加载 DLL 插件）。仅内容签名变化时重建，避免每帧打断下拉操作。
    const std::vector<AppController::PluginViewItem> items = controller_.pluginList();
    std::wstring sig;
    for (const AppController::PluginViewItem& it : items) {
        sig += it.id + (it.active ? L"*" : L"-") + (it.faulted ? L"F" : L"") + (it.official ? L"O" : L"U") + L"|";
    }
    HWND combo = ctl(IDC_PLUGIN_COMBO);
    if (combo != nullptr && sig != pluginComboSignature_) {
        pluginComboSignature_ = sig;
        updatingPluginCombo_ = true;
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        int activeSel = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            const LRESULT pos = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i].displayName.c_str()));
            if (pos != CB_ERR) SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(pos), static_cast<LPARAM>(i));
            if (items[i].active) activeSel = static_cast<int>(i);
        }
        if (items.empty()) activeSel = -1;
        SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(activeSel), 0);
        updatingPluginCombo_ = false;
    }

    // 3) 说明行：活动校验器 + 第三方 DLL 数量提示。
    const size_t dllCount = items.empty() ? 0 : items.size() - 1;
    std::wstring info = L"活动校验器: " + controller_.activePluginId() + L" | 第三方 DLL: " +
                        std::to_wstring(dllCount) + L" 个" +
                        (dllCount == 0 ? L"（将插件放入 <exe目录>\\plugins\\ 后启动）" : L"");
    setText(IDC_PLUGIN_INFO_STATIC, info);

    // 4) 活动插件变化（热切换 / 崩溃回退 / 启动）→ 重建插件设置面板容器内容。
    const std::wstring activeId = controller_.activePluginId();
    if (activeId != pluginPanelShownId_) {
        rebuildPluginPanel();
        pluginPanelShownId_ = activeId;
    }
}

void MainWindow::rebuildPluginPanel() {
    if (pluginPanelHost_ == nullptr) pluginPanelHost_ = ctl(IDC_PLUGIN_PANEL);
    if (pluginPanelHost_ == nullptr) return;

    // 先通知旧插件销毁它的面板（若导出 MtDestroySettingsPanel），再清空容器内全部子窗口。
    if (pluginPanelHwnd_ != nullptr) {
        controller_.destroyPluginPanel(pluginPanelPluginId_, pluginPanelHwnd_);
        pluginPanelHwnd_ = nullptr;
    }
    pluginPanelPluginId_.clear();
    for (HWND child = GetWindow(pluginPanelHost_, GW_CHILD); child != nullptr;) {
        HWND next = GetWindow(child, GW_HWNDNEXT);
        DestroyWindow(child);
        child = next;
    }

    const std::wstring activeId = controller_.activePluginId();
    if (activeId == L"builtin.antenna") return; // 内置校验器无设置面板
    void* panel = controller_.createActivePluginPanel(pluginPanelHost_);
    if (panel != nullptr) {
        pluginPanelHwnd_ = reinterpret_cast<HWND>(panel);
        pluginPanelPluginId_ = activeId;
    }
}

void MainWindow::onPluginChanged() {
    if (updatingPluginCombo_) return;
    HWND combo = ctl(IDC_PLUGIN_COMBO);
    if (combo == nullptr) return;
    const int sel = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    if (sel < 0) return;
    const LRESULT itemIndex = SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0);
    const std::vector<AppController::PluginViewItem> items = controller_.pluginList();
    if (itemIndex == CB_ERR || static_cast<size_t>(itemIndex) >= items.size()) return;
    const std::wstring id = items[static_cast<size_t>(itemIndex)].id;
    if (id == controller_.activePluginId()) return;

    logging::ActionScope act(L"切换活动插件", id);
    std::wstring error;
    if (!controller_.setActivePlugin(id, error)) {
        act.fail(error);
        showErrorBox(L"切换插件失败", error);
        appendLogText(L"切换插件失败: " + error);
        pluginComboSignature_.clear(); // 强制按控制器当前状态恢复下拉框
        syncPluginUi();
        return;
    }
    act.ok(L"活动插件: " + id);
    refreshStateLabels();
}

void MainWindow::onPasteCt() {
    logging::ActionScope act(L"点击[粘贴]");
    std::wstring summary;
    PasteImportDialog dlg(GetModuleHandleW(nullptr), hwnd_,
                          [this, &summary](const std::wstring& text, std::wstring& err) {
                              std::wstring localSummary;
                              if (!controller_.importCandidatesFromCtText(text, localSummary, err)) return false;
                              summary = localSummary;
                              return true;
                          });
    std::wstring modalError;
    const bool accepted = dlg.showModal(modalError);
    if (!modalError.empty()) {
        act.fail(modalError);
        showErrorBox(L"粘贴 CT 表", modalError);
        appendLogText(L"粘贴 CT 表失败: " + modalError);
        return;
    }
    if (!accepted) {
        act.ok(L"已取消");
        return;
    }
    act.ok(summary); // 导入摘要已由 AppController 写入日志与界面
    refreshStateLabels();
}

void MainWindow::onCommand(int id, int code, HWND ctrl) {
    if (code == BN_CLICKED) {
        switch (id) {
            case IDC_PICK_PROCESS_BTN: onPickProcess(); return;
            case IDC_MANUAL_PID_BTN: onManualPid(); return;
            case IDC_DETACH_BTN: onDetach(); return;
            case IDC_APPLY_PAGE0_BTN:
            case IDC_APPLY_PAGE1_BTN: {
                logging::ActionScope act(id == IDC_APPLY_PAGE0_BTN ? L"点击[应用矩阵/坐标设置]"
                                                                   : L"点击[应用覆盖层/热键/导入设置]");
                if (collectApplyAndSync(true)) act.ok(L"已应用");
                else act.fail(L"设置无效");
                return;
            }
            case IDC_SRC_ADD_BTN: onSourceAdd(); return;
            case IDC_SRC_UPDATE_BTN: onSourceUpdate(); return;
            case IDC_SRC_DEL_BTN: onSourceDelete(); return;
            case IDC_AUTO_SCREEN_CHK: {
                updateAutoEditState();
                const bool checked = getChecked(IDC_AUTO_SCREEN_CHK);
                logging::Logger::instance().logAction(L"点击[自动使用目标客户区宽高]", checked ? L"勾选" : L"取消勾选",
                                                      true, checked ? L"投影宽高改为自动" : L"投影宽高改为手动");
                return;
            }
            case IDC_OVERLAY_SHOW_BTN: onShowOverlay(); return;
            case IDC_OVERLAY_HIDE_BTN: onHideOverlay(); return;
            case IDC_IMPORT_BTN: onImport(); return;
            case IDC_PASTE_BTN: onPasteCt(); return;
            case IDC_ADD_CAND_BTN: onAddCandidate(); return;
            case IDC_CLEAR_CAND_BTN: onClearCandidates(); return;
            case IDC_JUMP_CAND_BTN: onJumpSelected(); return;
            case IDC_LOG_BTN: onOpenLogViewer(); return;
            default: break;
        }
        // 其余按钮/勾选框（如 追加导入 / 热键启用 / CT RealAddress）：至少记一条用户动作。
        wchar_t text[128] = {};
        const int len = (ctrl != nullptr) ? GetWindowTextW(ctrl, text, 128) : 0;
        const std::wstring name = (len > 0) ? util::Trim(std::wstring(text, static_cast<size_t>(len)))
                                            : (L"控件#" + std::to_wstring(id));
        bool checked = false;
        if (ctrl != nullptr) checked = (SendMessageW(ctrl, BM_GETCHECK, 0, 0) == BST_CHECKED);
        logging::Logger::instance().logAction(L"点击[" + name + L"]", checked ? L"勾选" : L"点击", true, L"已处理");
        return;
    } else if (id == IDC_SRC_LIST && code == LBN_SELCHANGE) {
        syncSourceEditorFromSelection();
        return;
    } else if (id == IDC_MODULE_COMBO && code == CBN_SELCHANGE) {
        onModuleChanged();
        return;
    } else if (id == IDC_PLUGIN_COMBO && code == CBN_SELCHANGE) {
        onPluginChanged();
        return;
    }
}

void MainWindow::onNotify(NMHDR* hdr) {
    if (hdr == nullptr) return;
    if (hdr->idFrom == IDC_TAB && hdr->code == TCN_SELCHANGE) {
        onTabChanged();
        return;
    }
    if (hdr->idFrom == IDC_CAND_LIST && hdr->code == NM_DBLCLK) {
        const NMITEMACTIVATE* info = reinterpret_cast<const NMITEMACTIVATE*>(hdr);
        onCandidateDoubleClick(info->iItem);
        return;
    }
}

void MainWindow::onHotkeyMessage(WPARAM action) {
    const input::HotkeyAction act = static_cast<input::HotkeyAction>(action);
    const wchar_t* name = L"未知";
    switch (act) {
        case input::HotkeyAction::Previous: name = L"上一个矩阵(组内)"; break;
        case input::HotkeyAction::Next: name = L"下一个矩阵(组内)"; break;
        case input::HotkeyAction::PrevGroup: name = L"上一组"; break;
        case input::HotkeyAction::NextGroup: name = L"下一组"; break;
        case input::HotkeyAction::ToggleLock: name = L"锁定/解锁"; break;
    }
    const uint64_t startTick = GetTickCount64();
    const bool hadCurrent = controller_.candidates().hasCurrent();
    const size_t before = controller_.candidates().activeIndex();
    const bool wasLocked = controller_.candidates().locked();

    controller_.handleHotkey(act);

    const bool nowLocked = controller_.candidates().locked();
    const size_t after = controller_.candidates().activeIndex();
    std::wstring resultText;
    if (act == input::HotkeyAction::ToggleLock) {
        resultText = nowLocked ? L"已锁定" : L"已解锁";
    } else if (!hadCurrent) {
        resultText = L"无候选，忽略";
    } else if (wasLocked) {
        resultText = L"已锁定，忽略";
    } else if (after != before) {
        resultText = L"切到 #" + std::to_wstring(after + 1);
    } else {
        resultText = L"未切换";
    }
    const uint64_t elapsed = (GetTickCount64() >= startTick) ? (GetTickCount64() - startTick) : 0;
    logging::Logger::instance().logAction(std::wstring(L"热键[") + name + L"]",
                                          L"当前 #" + std::to_wstring(before + 1), true, resultText, elapsed);
}
