#include "ui/PasteImportDialog.h"

#include "common/Logger.h"
#include "common/StringUtil.h"

#include <utility>
#include <vector>

namespace {

const wchar_t* kPasteDialogClass = L"MatrixTool-byZXYPasteCtDialog";
constexpr int kBaseClientW = 780;
constexpr int kBaseClientH = 500;

enum PasteControlId : int {
    IDC_PASTE_EDIT = 740,
    IDC_PASTE_STATUS,
    // 识别使用 IDOK、取消使用 IDCANCEL：让 IsDialogMessage 的 Esc / 回车默认行为直接生效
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

// 读取剪贴板文本：优先 CF_UNICODETEXT，失败回退 CF_TEXT（系统 ANSI）。
bool ReadClipboardText(HWND owner, std::wstring& out) {
    out.clear();
    if (!OpenClipboard(owner)) return false;
    bool ok = false;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
        if (p != nullptr) {
            out = p;
            GlobalUnlock(h);
            ok = true;
        }
    } else if (HANDLE h2 = GetClipboardData(CF_TEXT)) {
        const char* p = static_cast<const char*>(GlobalLock(h2));
        if (p != nullptr) {
            const int len = MultiByteToWideChar(CP_ACP, 0, p, -1, nullptr, 0);
            if (len > 1) {
                std::vector<wchar_t> buf(static_cast<size_t>(len), L'\0');
                MultiByteToWideChar(CP_ACP, 0, p, -1, buf.data(), len);
                out.assign(buf.data());
                ok = true;
            }
            GlobalUnlock(h2);
        }
    }
    CloseClipboard();
    return ok;
}

} // namespace

PasteImportDialog::PasteImportDialog(HINSTANCE instance, HWND owner, IdentifyFn onIdentify)
    : instance_(instance), owner_(owner), onIdentify_(std::move(onIdentify)) {}

PasteImportDialog::~PasteImportDialog() {
    if (hwnd_ != nullptr && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

LRESULT CALLBACK PasteImportDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PasteImportDialog* self = reinterpret_cast<PasteImportDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<PasteImportDialog*>(cs->lpCreateParams);
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self != nullptr) return self->handleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PasteImportDialog::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            return onCreate() ? 0 : -1;
        case WM_DESTROY:
            onDestroy();
            return 0;
        case WM_CLOSE:
            accepted_ = false;
            done_ = true;
            return 0;
        case WM_COMMAND:
            onCommand(LOWORD(wParam), HIWORD(wParam));
            return 0;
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

HWND PasteImportDialog::addControl(DWORD exStyle, const wchar_t* className, const wchar_t* text, DWORD style, int x,
                                   int y, int w, int h, int id) {
    HWND c = CreateWindowExW(exStyle, className, text, style, 0, 0, 0, 0, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    if (c == nullptr) return nullptr;
    if (font_ != nullptr) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    layoutItems_.push_back(LayoutItem{c, x, y, w, h});
    return c;
}

void PasteImportDialog::rebuildFont() {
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

void PasteImportDialog::applyFontToAll() {
    for (const LayoutItem& item : layoutItems_) {
        if (item.hwnd != nullptr) SendMessageW(item.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }
}

void PasteImportDialog::placeAll() {
    for (const LayoutItem& item : layoutItems_) {
        SetWindowPos(item.hwnd, nullptr, S(item.x), S(item.y), S(item.w), S(item.h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

bool PasteImportDialog::onCreate() {
    dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0) dpi_ = 96;
    rebuildFont();

    // 顶部说明
    addControl(0, L"STATIC",
               L"将 Cheat Engine 的 CT 表（XML 文本）粘贴到下方文本框，点击“识别”提取地址并【追加】到候选列表。",
               WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 20, 14, kBaseClientW - 40, 22, 0);

    // 多行文本框（显示剪贴板内容；支持 Enter 换行、Ctrl+A 全选、滚动）
    edit_ = addControl(WS_EX_CLIENTEDGE, L"EDIT", L"",
                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_LEFT |
                           ES_WANTRETURN | ES_NOHIDESEL,
                       20, 42, kBaseClientW - 40, 352, IDC_PASTE_EDIT);
    if (edit_ == nullptr) return false;

    // 状态栏（提示/错误）
    status_ = addControl(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 20, 404,
                         kBaseClientW - 40, 40, IDC_PASTE_STATUS);
    if (status_ == nullptr) return false;

    // 按钮：识别（默认按钮，IDOK）；取消（IDCANCEL，Esc 生效）
    identifyBtn_ = addControl(0, L"BUTTON", L"识别", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              kBaseClientW - 20 - 110 - 12 - 110, 456, 110, 32, IDOK);
    cancelBtn_ = addControl(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                            kBaseClientW - 20 - 110, 456, 110, 32, IDCANCEL);
    if (identifyBtn_ == nullptr || cancelBtn_ == nullptr) return false;

    placeAll();

    // 自动读取剪贴板内容（打不开剪贴板/非文本时不报错，仅提示手动粘贴）。
    std::wstring clip;
    const bool got = ReadClipboardText(hwnd_, clip);
    if (got && !clip.empty()) {
        SetWindowTextW(edit_, clip.c_str());
        setStatus(L"已自动读取剪贴板内容（" + std::to_wstring(clip.size()) +
                  L" 字符）。可继续编辑，点击“识别”解析 CT 表并追加到候选列表。");
    } else {
        setStatus(L"剪贴板中没有可用的文本：请先在外部复制 CT 表（XML）再粘贴到此处。");
    }
    SetFocus(edit_);
    const int len = GetWindowTextLengthW(edit_);
    SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    return true;
}

void PasteImportDialog::onDestroy() {
    done_ = true;
}

void PasteImportDialog::onDpiChanged(int newDpi, const RECT* suggested) {
    if (newDpi > 0) dpi_ = newDpi;
    if (suggested != nullptr) {
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    rebuildFont();
    applyFontToAll();
    placeAll();
}

void PasteImportDialog::setStatus(const std::wstring& text) {
    if (status_ != nullptr) SetWindowTextW(status_, text.c_str());
}

void PasteImportDialog::onCommand(int id, int code) {
    if (code != BN_CLICKED) return;
    if (id == IDCANCEL) {
        accepted_ = false;
        done_ = true;
        return;
    }
    if (id == IDOK) {
        std::wstring text;
        if (edit_ != nullptr) {
            const int len = GetWindowTextLengthW(edit_);
            if (len > 0) {
                text.resize(static_cast<size_t>(len) + 1, L'\0');
                const int got = GetWindowTextW(edit_, &text[0], len + 1);
                text.resize(got > 0 ? static_cast<size_t>(got) : 0);
            }
        }
        if (util::Trim(text).empty()) {
            setStatus(L"文本框为空：请先粘贴 Cheat Engine 的 CT 表（XML）内容。");
            if (edit_ != nullptr) SetFocus(edit_);
            return;
        }
        std::wstring error;
        if (onIdentify_ && onIdentify_(text, error)) {
            accepted_ = true;
            done_ = true;
            return;
        }
        // 识别失败：保持对话框打开，在状态栏显示明确错误（详细日志由调用方写入）。
        setStatus(L"识别失败：" + (error.empty() ? std::wstring(L"内容不是有效的 CT 表（XML），请检查后重试") : error));
        if (edit_ != nullptr) SetFocus(edit_);
        return;
    }
}

bool PasteImportDialog::showModal(std::wstring& errorOut) {
    errorOut.clear();
    dpi_ = owner_ != nullptr ? static_cast<int>(GetDpiForWindow(owner_)) : 96;
    if (dpi_ <= 0) dpi_ = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &PasteImportDialog::WndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kPasteDialogClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        errorOut = L"注册粘贴对话框窗口类失败：" + util::FormatWin32Error(GetLastError());
        return false;
    }

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MAXIMIZEBOX;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT rc{0, 0, MulDiv(kBaseClientW, dpi_, 96), MulDiv(kBaseClientH, dpi_, 96)};
    CallAdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, static_cast<UINT>(dpi_));
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;
    int x = 0, y = 0;
    ComputeCenteredPosition(owner_, winW, winH, x, y);

    const HWND hwnd = CreateWindowExW(exStyle, kPasteDialogClass, L"粘贴 CT 表 - MatrixTool-byZXY", style, x, y, winW,
                                      winH, owner_, nullptr, instance_, this);
    if (hwnd == nullptr) {
        errorOut = L"创建粘贴对话框失败（窗口或控件初始化失败）";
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
    return accepted_;
}
