// MatrixTool-byZXY 主程序入口：
//   1) 运行期启用 Per-Monitor DPI Awareness（V2 优先）
//   2) 解析 --config <path>
//   3) 检测管理员权限，不足时提示并引导以管理员身份重启
//   4) 初始化 GDI+ / 通用控件，加载配置，创建主窗口并进入消息循环
//
// NOTE：本工具不加载任何插件 DLL；SDK 接口（include/matrix_tool_sdk.h）已就绪，
// 内置天线算法 AntennaValidator 直接实现 IValidator。

#include "app/AppController.h"
#include "common/Logger.h"
#include "common/WinCommon.h"
#include "config/Config.h"
#include "mem/Privilege.h"
#include "ui/MainWindow.h"

#include <gdiplus.h>

#include <string>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

namespace {

void EnablePerMonitorDpiAwareness() {
    // 优先 Windows 10 1703+ 的 Per-Monitor V2；失败则回退 8.1 的 shcore API，再回退系统 DPI 感知。
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr) {
        using SetDpiContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        auto setContext = reinterpret_cast<SetDpiContextFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (setContext != nullptr && setContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    }
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore != nullptr) {
        using SetDpiAwarenessFn = HRESULT(WINAPI*)(int);
        auto setAwareness = reinterpret_cast<SetDpiAwarenessFn>(
            reinterpret_cast<void*>(GetProcAddress(shcore, "SetProcessDpiAwareness")));
        if (setAwareness != nullptr && SUCCEEDED(setAwareness(2 /* PROCESS_PER_MONITOR_DPI_AWARE */))) return;
    }
    SetProcessDPIAware();
}

std::wstring ParseConfigPath() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring path;
    if (argv != nullptr) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if ((arg == L"--config" || arg == L"-c") && i + 1 < argc) {
                path = argv[++i];
            } else if (arg.rfind(L"--config=", 0) == 0) {
                path = arg.substr(9);
            }
        }
        LocalFree(argv);
    }
    if (path.empty()) path = mtcfg::DefaultConfigPath();
    return path;
}

struct GdiplusScope {
    ULONG_PTR token = 0;
    bool ok = false;
    GdiplusScope() {
        Gdiplus::GdiplusStartupInput input;
        ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
    }
    ~GdiplusScope() {
        if (ok) Gdiplus::GdiplusShutdown(token);
    }
    GdiplusScope(const GdiplusScope&) = delete;
    GdiplusScope& operator=(const GdiplusScope&) = delete;
};

} // namespace

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*lpCmdLine*/, int nCmdShow) {
    EnablePerMonitorDpiAwareness();

    const std::wstring configPath = ParseConfigPath();

    // 日志系统尽早初始化：解析 <EXE 目录>/logs 并递归创建 logs 与 logs/errors。
    // 失败也不阻止启动（日志降级为内存环，后续每次落盘前仍会重试 ensureDirectories）。
    logging::Logger::instance().initialize(nullptr);

    // 管理员检测：不足时询问并以管理员身份重启；用户拒绝则继续以受限权限运行。
    if (!privileges::IsProcessElevated()) {
        const std::wstring prompt =
            L"当前未以管理员身份运行。\n\n"
            L"读取以管理员启动或受保护的游戏进程通常需要管理员权限（并启用 SeDebugPrivilege）。\n\n"
            L"是否以管理员身份重新启动 MatrixTool-byZXY？\n\n"
            L"选择“否”将继续以当前权限运行，但部分进程可能无法打开。";
        const int choice = MessageBoxW(nullptr, prompt.c_str(), L"MatrixTool-byZXY - 管理员权限",
                                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON1 | MB_TOPMOST);
        if (choice == IDYES) {
            std::wstring error;
            if (privileges::RelaunchElevated(configPath, error)) return 0; // 新实例接管
            const std::wstring failMsg = L"未能以管理员身份重启：\n" + error + L"\n\n将继续以当前权限运行。";
            MessageBoxW(nullptr, failMsg.c_str(), L"MatrixTool-byZXY", MB_OK | MB_ICONWARNING | MB_TOPMOST);
        }
    }

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    GdiplusScope gdiplus;
    if (!gdiplus.ok) {
        MessageBoxW(nullptr, L"GDI+ 初始化失败，无法创建透明覆盖层。", L"MatrixTool-byZXY", MB_OK | MB_ICONERROR);
        return 1;
    }

    AppController controller(configPath);
    std::wstring startupMessage;
    bool configWarning = false;
    controller.loadConfigOnStartup(startupMessage, configWarning);
    if (configWarning) {
        // startupMessage 已由 AppController 组装为完整汇总（自动修复结果 / 备份路径 / 修复说明），
        // 这里只弹一次提示，避免重复或与“原文件未覆盖”旧文案矛盾。
        MessageBoxW(nullptr, startupMessage.c_str(), L"MatrixTool-byZXY - 配置提示", MB_OK | MB_ICONWARNING);
    }

    int exitCode = 0;
    {
        MainWindow window(controller);
        if (!window.create(hInstance, nCmdShow)) {
            MessageBoxW(nullptr, L"创建主窗口失败。", L"MatrixTool-byZXY", MB_OK | MB_ICONERROR);
            controller.shutdown();
            logging::Logger::instance().shutdown();
            return 1;
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        exitCode = static_cast<int>(msg.wParam);
        controller.shutdown(); // 窗口已销毁；这里确保断开进程、销毁覆盖层并保存配置
        logging::Logger::instance().shutdown(); // 退出前最后 flush full.log
    }
    return exitCode;
}
