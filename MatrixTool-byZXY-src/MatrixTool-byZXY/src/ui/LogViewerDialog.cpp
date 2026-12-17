#include "ui/LogViewerDialog.h"

#include "common/FileUtil.h"
#include "common/Logger.h"
#include "common/StringUtil.h"

#include <commdlg.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

#pragma comment(lib, "comdlg32.lib")

namespace {

const wchar_t* kLogViewerClass = L"MatrixTool-byZXYLogViewer";
constexpr int kBaseClientW = 920;
constexpr int kBaseClientH = 612;

enum LogViewerControlId : int {
    IDC_LOGVIEW_STATUS = 600,
    IDC_LOGVIEW_LIST,
    IDC_LOGVIEW_TEXT,
    IDC_LOGVIEW_REFRESH_BTN,
    IDC_LOGVIEW_OPEN_DIR_BTN,
    IDC_LOGVIEW_EXPORT_BTN,
    // 关闭按钮使用 IDCANCEL(2)，让 IsDialogMessage 的 Esc 直接生效
};

using AdjustWindowRectExForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);

BOOL CallAdjustWindowRectExForDpi(LPRECT rc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
    static AdjustWindowRectExForDpiFn fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi")));
    if (fn != nullptr) return fn(rc, style, menu, exStyle, dpi);
    return AdjustWindowRectEx(rc, style, menu, exStyle);
}

void ComputeCenteredPosition(HWND owner, int width, int height, int& x, int& y) {
    RECT work{};
    HMONITOR mon = MonitorFromWindow(owner != nullptr ? owner : GetDesktopWindow(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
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

// 读取快照头部字段：以 "prefix" 开头的第一行，返回冒号/空格后的内容。
std::wstring ExtractHeaderField(const std::wstring& text, const wchar_t* prefix) {
    const std::wstring pre(prefix);
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find_first_of(L"\r\n", pos);
        if (end == std::wstring::npos) end = text.size();
        if (end - pos >= pre.size() && text.compare(pos, pre.size(), pre) == 0) {
            return util::Trim(text.substr(pos + pre.size(), end - pos - pre.size()));
        }
        if (end >= text.size()) break;
        pos = end + 1;
    }
    return std::wstring();
}

} // namespace

LogViewerDialog::LogViewerDialog(HINSTANCE instance, HWND owner) : instance_(instance), owner_(owner) {}

LogViewerDialog::~LogViewerDialog() {
    if (hwnd_ != nullptr && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

LRESULT CALLBACK LogViewerDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LogViewerDialog* self = reinterpret_cast<LogViewerDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<LogViewerDialog*>(cs->lpCreateParams);
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self != nullptr) return self->handleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT LogViewerDialog::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            return onCreate() ? 0 : -1;
        case WM_DESTROY:
            onDestroy();
            return 0;
        case WM_CLOSE:
            if (hwnd_ != nullptr) DestroyWindow(hwnd_);
            return 0;
        case WM_COMMAND:
            onCommand(LOWORD(wParam), HIWORD(wParam));
            return 0;
        case WM_NOTIFY:
            onNotify(reinterpret_cast<NMHDR*>(lParam));
            return 0;
        case WM_DPICHANGED:
            onDpiChanged(static_cast<int>(HIWORD(wParam)), reinterpret_cast<const RECT*>(lParam));
            return 0;
        case WM_CTLCOLORSTATIC: {
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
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

int LogViewerDialog::S(int v) const {
    return MulDiv(v, dpi_, 96);
}

HWND LogViewerDialog::ctl(int id) const {
    return (hwnd_ != nullptr && id != 0) ? GetDlgItem(hwnd_, id) : nullptr;
}

HWND LogViewerDialog::addControl(int id, DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style,
                                 int x, int y, int w, int h) {
    HWND child = CreateWindowExW(exStyle, className, text, style, 0, 0, 0, 0, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    if (child == nullptr) return nullptr;
    if (font_ != nullptr) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    layoutItems_.push_back(LayoutItem{child, x, y, w, h});
    allControls_.push_back(child);
    return child;
}

void LogViewerDialog::rebuildFont() {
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

void LogViewerDialog::applyFontToAll() {
    for (HWND child : allControls_) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
}

void LogViewerDialog::placeAll() {
    for (const LayoutItem& item : layoutItems_) {
        SetWindowPos(item.hwnd, nullptr, S(item.x), S(item.y), S(item.w), S(item.h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void LogViewerDialog::initListColumns() {
    if (list_ == nullptr) return;
    struct ColDef {
        const wchar_t* title;
        int width;
        int format;
    };
    static const ColDef kCols[] = {
        {L"时间", 170, LVCFMT_LEFT},
        {L"错误摘要", 400, LVCFMT_LEFT},
        {L"归因", 322, LVCFMT_LEFT},
    };
    for (size_t i = 0; i < sizeof(kCols) / sizeof(kCols[0]); ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        col.fmt = kCols[i].format;
        col.cx = S(kCols[i].width);
        col.pszText = const_cast<wchar_t*>(kCols[i].title);
        col.iSubItem = static_cast<int>(i);
        SendMessageW(list_, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&col));
    }
}

void LogViewerDialog::applyColumnWidths() {
    if (list_ == nullptr) return;
    static const int kWidths[] = {170, 400, 322};
    for (int i = 0; i < 3; ++i) {
        SendMessageW(list_, LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(i), MAKELPARAM(S(kWidths[i]), 0));
    }
}

bool LogViewerDialog::onCreate() {
    dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0) dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
    if (dpi_ <= 0) dpi_ = 96;
    rebuildFont();

    statusLabel_ = addControl(IDC_LOGVIEW_STATUS, 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, 14,
                              12, 892, 20);

    list_ = addControl(IDC_LOGVIEW_LIST, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
                           LVS_NOSORTHEADER,
                       14, 38, 892, 160);
    if (list_ != nullptr) {
        ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    }

    textEdit_ = addControl(IDC_LOGVIEW_TEXT, WS_EX_CLIENTEDGE, L"EDIT", L"",
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                               ES_LEFT,
                           14, 206, 892, 352);
    refreshBtn_ = addControl(IDC_LOGVIEW_REFRESH_BTN, 0, L"BUTTON", L"刷新列表",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 14, 568, 88, 28);
    openDirBtn_ = addControl(IDC_LOGVIEW_OPEN_DIR_BTN, 0, L"BUTTON", L"打开日志目录",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 110, 568, 112, 28);
    exportBtn_ = addControl(IDC_LOGVIEW_EXPORT_BTN, 0, L"BUTTON", L"导出日志…",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 230, 568, 100, 28);
    closeBtn_ = addControl(IDCANCEL, 0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 826, 568,
                           80, 28);

    if (statusLabel_ == nullptr || list_ == nullptr || textEdit_ == nullptr || refreshBtn_ == nullptr ||
        openDirBtn_ == nullptr || exportBtn_ == nullptr || closeBtn_ == nullptr) {
        return false;
    }

    initListColumns();
    applyColumnWidths();
    placeAll();
    reloadEntries();
    if (list_ != nullptr) SetFocus(list_);
    return true;
}

void LogViewerDialog::onDestroy() {
    done_ = true;
}

void LogViewerDialog::onDpiChanged(int newDpi, const RECT* suggested) {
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

void LogViewerDialog::onCommand(int id, int code) {
    if (code == BN_CLICKED) {
        switch (id) {
            case IDCANCEL:
                logging::Logger::instance().logAction(L"关闭[日志查看器]", L"", true, L"已关闭");
                if (hwnd_ != nullptr) DestroyWindow(hwnd_);
                return;
            case IDC_LOGVIEW_REFRESH_BTN: {
                logging::ActionScope act(L"点击[刷新错误列表]");
                const bool ok = reloadEntries();
                if (ok) act.ok(L"已刷新");
                else act.fail(L"读取错误快照失败");
                return;
            }
            case IDC_LOGVIEW_OPEN_DIR_BTN:
                openLogDirectory();
                return;
            case IDC_LOGVIEW_EXPORT_BTN:
                exportLogs();
                return;
            default:
                break;
        }
    }
}

void LogViewerDialog::onNotify(NMHDR* hdr) {
    if (hdr == nullptr) return;
    if (hdr->idFrom != IDC_LOGVIEW_LIST || hdr->code != LVN_ITEMCHANGED) return;
    const NMLISTVIEW* info = reinterpret_cast<const NMLISTVIEW*>(hdr);
    if ((info->uChanged & LVIF_STATE) != 0 && (info->uNewState & LVIS_SELECTED) != 0) {
        showSelectedSnapshot();
    }
}

std::wstring LogViewerDialog::readTextFile(const std::wstring& path) const {
    std::vector<uint8_t> bytes;
    std::wstring error;
    if (!util::ReadAllBytes(path, bytes, error)) return std::wstring();
    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) offset = 3;
    const std::string utf8(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);
    bool ok = false;
    std::wstring text = util::Utf8ToWide(utf8, &ok);
    if (ok) return text;
    // 回退 ANSI（正常快照均为 UTF-8 BOM，只有用户手工放入的旧文件才会走到这里）。
    const int n = MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), &out[0], n);
    return out;
}

bool LogViewerDialog::reloadEntries() {
    entries_.clear();
    logging::Logger& logger = logging::Logger::instance();
    logger.ensureDirectories(nullptr);
    const std::vector<std::wstring> files = logger.listErrorSnapshots();
    entries_.reserve(files.size());
    for (const std::wstring& path : files) {
        const std::wstring text = readTextFile(path);
        Entry e;
        e.filePath = path;
        e.timeText = ExtractHeaderField(text, L"时间: ");
        e.errorSummary = ExtractHeaderField(text, L"错误原文: ");
        e.diagnosis = ExtractHeaderField(text, L"归因: ");
        if (e.timeText.empty()) e.timeText = util::FileNameOf(path);
        if (e.errorSummary.empty()) e.errorSummary = L"（无法读取头部字段，点击查看全文）";
        if (e.diagnosis.empty()) e.diagnosis = L"（未知）";
        entries_.push_back(std::move(e));
    }

    if (list_ != nullptr) {
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list_);
        for (size_t i = 0; i < entries_.size(); ++i) {
            LVITEMW item{};
            item.mask = LVIF_TEXT | LVIF_PARAM;
            item.iItem = static_cast<int>(i);
            item.pszText = const_cast<wchar_t*>(entries_[i].timeText.c_str());
            item.lParam = static_cast<LPARAM>(i);
            ListView_InsertItem(list_, &item);
            ListView_SetItemText(list_, static_cast<int>(i), 1, const_cast<wchar_t*>(entries_[i].errorSummary.c_str()));
            ListView_SetItemText(list_, static_cast<int>(i), 2, const_cast<wchar_t*>(entries_[i].diagnosis.c_str()));
        }
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, TRUE);
    }

    std::wstring status = L"日志目录: " + logger.logDir() + L"  |  错误快照: " + std::to_wstring(entries_.size()) + L" 份";
    if (entries_.empty()) status += L"（暂无：发生错误时会在此生成快照）";
    setStatus(status);

    if (entries_.empty()) {
        if (textEdit_ != nullptr) {
            SetWindowTextW(textEdit_,
                           L"暂无错误快照。\r\n\r\n"
                           L"当工具报告新错误时，会在 <EXE 目录>\\logs\\errors 下生成“快照_时间戳.log”，"
                           L"其中包含：错误原文、关联事件 ID、规则归因/依据/建议、自动修复结果、"
                           L"判定时刻原始证据（如 isProcessAlive 的 handle/ok/ec/lastErr）以及 [T-1000ms, T] 的完整日志切片。\r\n\r\n"
                           L"可点击[打开日志目录]查看 full.log / actions.log，或用[导出日志…]打包反馈。");
        }
        return true;
    }

    if (list_ != nullptr) {
        ListView_SetItemState(list_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list_, 0, FALSE);
    }
    showSelectedSnapshot();
    return true;
}

void LogViewerDialog::showSelectedSnapshot() {
    if (textEdit_ == nullptr || list_ == nullptr) return;
    const int sel = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    if (sel < 0 || static_cast<size_t>(sel) >= entries_.size()) {
        SetWindowTextW(textEdit_, L"请在列表中选择一条错误快照。");
        return;
    }
    const std::wstring text = readTextFile(entries_[static_cast<size_t>(sel)].filePath);
    if (text.empty()) {
        SetWindowTextW(textEdit_, (L"无法读取快照文件：\r\n" + entries_[static_cast<size_t>(sel)].filePath).c_str());
        return;
    }
    SetWindowTextW(textEdit_, text.c_str());
    SendMessageW(textEdit_, EM_SETSEL, 0, 0);
    SendMessageW(textEdit_, EM_SCROLLCARET, 0, 0);
}

void LogViewerDialog::openLogDirectory() {
    logging::ActionScope act(L"点击[打开日志目录]");
    logging::Logger& logger = logging::Logger::instance();
    logger.ensureDirectories(nullptr);
    const std::wstring dir = logger.logDir();
    const HINSTANCE result = ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        act.fail(L"ShellExecuteW 失败");
        MessageBoxW(hwnd_, (L"无法打开日志目录：\n" + dir).c_str(), L"打开日志目录", MB_OK | MB_ICONWARNING);
        return;
    }
    act.ok(dir);
}

void LogViewerDialog::exportLogs() {
    logging::ActionScope act(L"点击[导出日志…]");
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t defaultName[MAX_PATH] = {};
    swprintf_s(defaultName, L"MatrixTool-byZXY-logs-%04u%02u%02u-%02u%02u%02u.zip", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);

    std::vector<wchar_t> fileBuffer(32768, L'\0');
    wcscpy_s(fileBuffer.data(), fileBuffer.size(), defaultName);
    static const wchar_t kFilter[] = L"ZIP 压缩包 (*.zip)\0*.zip\0所有文件 (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = kFilter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = fileBuffer.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuffer.size());
    ofn.lpstrTitle = L"导出日志（full.log / actions.log / errors 快照）";
    ofn.lpstrDefExt = L"zip";
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (GetSaveFileNameW(&ofn) == FALSE) {
        act.ok(L"已取消");
        return;
    }

    const std::wstring path = fileBuffer.data();
    std::wstring error;
    if (!logging::Logger::instance().exportLogsZip(path, error)) {
        act.fail(error);
        MessageBoxW(hwnd_, (L"导出日志失败：\n" + error).c_str(), L"导出日志", MB_OK | MB_ICONWARNING);
        return;
    }
    act.ok(path);
    MessageBoxW(hwnd_, (L"日志已导出到：\n" + path).c_str(), L"导出日志", MB_OK | MB_ICONINFORMATION);
}

void LogViewerDialog::setStatus(const std::wstring& text) {
    if (statusLabel_ != nullptr) SetWindowTextW(statusLabel_, text.c_str());
}

bool LogViewerDialog::showModal(std::wstring& error) {
    error.clear();
    dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
    if (dpi_ <= 0) dpi_ = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &LogViewerDialog::WndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kLogViewerClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = L"注册日志查看器窗口类失败：" + util::FormatWin32Error(GetLastError());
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

    const HWND hwnd = CreateWindowExW(exStyle, kLogViewerClass, L"日志与最近错误 - MatrixTool-byZXY", style, x, y, winW, winH,
                                      owner_, nullptr, instance_, this);
    if (hwnd == nullptr) {
        error = L"创建日志查看器窗口失败（窗口或控件初始化失败）";
        return false;
    }

    if (owner_ != nullptr) EnableWindow(owner_, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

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
    return true;
}
