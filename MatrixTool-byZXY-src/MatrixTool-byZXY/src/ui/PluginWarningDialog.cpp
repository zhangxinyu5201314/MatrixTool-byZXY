#include "ui/PluginWarningDialog.h"

#include "common/Logger.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"

#include <utility>

namespace pluginui {

namespace {

const wchar_t* kDialogClass = L"MatrixTool-byZXYPluginWarning";
constexpr int kBtnRejectId = IDOK;        // 默认按钮：拒绝加载（Enter / Esc 均按拒绝处理）
constexpr int kBtnContinueId = 7101;      // owner-draw 红色文字按钮
constexpr int kBaseClientW = 560;
constexpr int kBaseClientH = 204;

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

struct WarningDialogState {
    HWND hwnd = nullptr;
    HWND rejectBtn = nullptr;
    HWND continueBtn = nullptr;
    HFONT font = nullptr;
    int dpi = 96;
    bool result = false;  // 默认拒绝
    bool done = false;
    const std::wstring* bodyText = nullptr; // 正文（保存在 ConfirmUnofficialPlugin 栈上，生命周期覆盖模态循环）
};

LRESULT CALLBACK WarningWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

void PlaceControl(HWND ctrl, const WarningDialogState& st, int x, int y, int w, int h) {
    if (ctrl == nullptr) return;
    const auto S = [&st](int v) { return MulDiv(v, st.dpi, 96); };
    SetWindowPos(ctrl, nullptr, S(x), S(y), S(w), S(h), SWP_NOZORDER | SWP_NOACTIVATE);
}

bool CreateControls(HWND hwnd, WarningDialogState* st, const std::wstring* bodyText) {
    st->dpi = static_cast<int>(GetDpiForWindow(hwnd));
    if (st->dpi <= 0) st->dpi = 96;
    const auto S = [st](int v) { return MulDiv(v, st->dpi, 96); };

    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(10, st->dpi, 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lf.lfFaceName, LF_FACESIZE, L"Microsoft YaHei UI");
    st->font = CreateFontIndirectW(&lf);

    HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    const HFONT font = st->font;

    HWND body = CreateWindowExW(0, L"STATIC", (bodyText != nullptr) ? bodyText->c_str() : L"",
                                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 0, 0, hwnd, nullptr, inst, nullptr);
    if (body == nullptr) return false;
    SendMessageW(body, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

    // 拒绝加载：普通按钮 + 默认按钮样式（获得焦点；Enter/Esc 均按拒绝处理）。
    st->rejectBtn = CreateWindowExW(0, L"BUTTON", L"拒绝加载",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 0, 0, hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnRejectId)), inst, nullptr);
    if (st->rejectBtn == nullptr) return false;
    SendMessageW(st->rejectBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

    // 继续加载：owner-draw 按钮（红色文字、默认背景），需要 BS_OWNERDRAW + WS_TABSTOP。
    st->continueBtn = CreateWindowExW(0, L"BUTTON", L"继续加载",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnContinueId)), inst, nullptr);
    if (st->continueBtn == nullptr) return false;
    SendMessageW(st->continueBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

    // 布局（96 DPI 基准）：正文 3 行；按钮右侧并排，拒绝在左（默认）、继续在右。
    PlaceControl(body, *st, 26, 22, kBaseClientW - 52, 92);
    PlaceControl(st->rejectBtn, *st, kBaseClientW - 26 - 112 - 12 - 112, 152, 112, 32);
    PlaceControl(st->continueBtn, *st, kBaseClientW - 26 - 112, 152, 112, 32);
    return true;
}

void DrawContinueButton(const DRAWITEMSTRUCT* dis) {
    if (dis == nullptr || dis->CtlID != kBtnContinueId) return;
    HDC dc = dis->hDC;
    RECT rc = dis->rcItem;
    const UINT state = dis->itemState;

    // 背景默认按钮色 + 边框（按下时下沉），文字固定红色。
    FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));
    DrawEdge(dc, &rc, (state & ODS_SELECTED) ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT);

    RECT textRc = rc;
    if (state & ODS_SELECTED) OffsetRect(&textRc, 1, 1);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(200, 28, 28));
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(dis->hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ oldFont = (font != nullptr) ? SelectObject(dc, font) : nullptr;
    DrawTextW(dc, L"继续加载", -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont != nullptr) SelectObject(dc, oldFont);

    if (state & ODS_FOCUS) {
        RECT fr = rc;
        InflateRect(&fr, -3, -3);
        DrawFocusRect(dc, &fr);
    }
}

LRESULT CALLBACK WarningWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WarningDialogState* st = reinterpret_cast<WarningDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        st = static_cast<WarningDialogState*>(cs->lpCreateParams);
        if (st != nullptr) {
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (st == nullptr) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE:
            // 注意：CreateWindowExW 的 lpParam 传入的是 &st（WarningDialogState*），
            // 不是另一个结构体；正文指针保存在 st->bodyText 中。
            return CreateControls(hwnd, st, st->bodyText) ? 0 : -1;
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (dis != nullptr && dis->CtlID == kBtnContinueId) {
                DrawContinueButton(dis);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (code == BN_CLICKED) {
                if (id == kBtnRejectId || id == IDCANCEL) {
                    st->result = false;
                    st->done = true;
                    return 0;
                }
                if (id == kBtnContinueId) {
                    st->result = true;
                    st->done = true;
                    return 0;
                }
            }
            break;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                st->result = false;
                st->done = true;
                return 0;
            }
            if (wParam == VK_RETURN) {
                // 默认按钮 = 拒绝加载（即使焦点在“继续加载”上，回车也按默认按钮处理，避免误触继续）。
                st->result = false;
                st->done = true;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            st->result = false;
            st->done = true;
            return 0;
        case WM_DESTROY:
            if (st->font != nullptr) {
                DeleteObject(st->font);
                st->font = nullptr;
            }
            return 0;
        case WM_NCDESTROY: {
            const LRESULT r = DefWindowProcW(hwnd, msg, wParam, lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            st->hwnd = nullptr;
            return r;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool ConfirmUnofficialPlugin(void* ownerHwndVoid, const std::wstring& dllFileName, const std::wstring& dllPath,
                             const std::wstring& signatureDetail) {
    (void)dllPath;
    HWND owner = reinterpret_cast<HWND>(ownerHwndVoid);
    HINSTANCE inst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &WarningWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kDialogClass;
    wc.hIcon = LoadIconW(nullptr, IDI_WARNING);
    wc.hIconSm = wc.hIcon;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    const int dpi = owner != nullptr ? static_cast<int>(GetDpiForWindow(owner)) : 96;
    const int safeDpi = dpi > 0 ? dpi : 96;
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_TOPMOST;
    RECT rc{0, 0, MulDiv(kBaseClientW, safeDpi, 96), MulDiv(kBaseClientH, safeDpi, 96)};
    CallAdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, static_cast<UINT>(safeDpi));
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;
    int x = 0, y = 0;
    ComputeCenteredPosition(owner, winW, winH, x, y);

    // 正文严格使用确认过的 4 行文案（3 行提示 + 下方两个按钮）。
    const std::wstring bodyText =
        L"⚠️ 安全警告：正在加载非官方插件。\n"
        L"非官方插件可能存在安全风险，且可能因程序运行需求被提权。\n"
        L"请谨慎评估风险！";
    const std::wstring title = L"安全警告 - 非官方插件：" + dllFileName;

    WarningDialogState st;
    st.bodyText = &bodyText;

    const HWND hwnd = CreateWindowExW(exStyle, kDialogClass, title.c_str(), style, x, y, winW, winH, owner, nullptr,
                                      inst, &st);
    if (hwnd == nullptr) return false;

    if (owner != nullptr) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    if (st.rejectBtn != nullptr) SetFocus(st.rejectBtn);

    MSG msg{};
    while (!st.done) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) break;
        if (IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (owner != nullptr && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);

    logging::Logger::instance().logAction(L"非官方插件安全警告[" + dllFileName + L"]",
                                          signatureDetail.empty() ? std::wstring() : (L"签名状态: " + signatureDetail),
                                          true, st.result ? L"继续加载" : L"拒绝加载");
    return st.result;
}

} // namespace pluginui
