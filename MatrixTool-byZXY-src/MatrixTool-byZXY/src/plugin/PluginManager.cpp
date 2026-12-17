#include "plugin/PluginManager.h"

#include "common/Logger.h"
#include "common/StringUtil.h"
#include "plugin/PluginSignature.h"

#include <algorithm>

namespace plugin {

namespace {

using CreateValidatorFn = IValidator* (MT_CALL*)(uint32_t hostSdkVersion);
using DestroyValidatorFn = void (MT_CALL*)(IValidator* validator);
using CreateSettingsPanelFn = void* (MT_CALL*)(void* parentHwnd, const MtHostServices* host);
using DestroySettingsPanelFn = void (MT_CALL*)(void* panelHwnd);

std::wstring JoinDir(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

bool IsAbsolutePath(const std::wstring& p) {
    if (p.empty()) return false;
    if (p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/')) return true; // UNC
    if (p.size() >= 2 && p[1] == L':') return true; // X:\ 或 X:/
    return false;
}

// 固定宽度 UTF-16 字段 → std::wstring（保证不越界；不依赖 wcsnlen）。
std::wstring FixedWide(const wchar_t* buf, size_t capacity) {
    size_t n = 0;
    while (n < capacity && buf[n] != L'\0') ++n;
    return std::wstring(buf, n);
}

std::wstring SdkVersionText(uint32_t v) {
    return std::to_wstring(v >> 16) + L"." + std::to_wstring(v & 0xFFFFu);
}

// ---- SEH 保护调用（这些函数内不放需要 C++ 展开的对象，避免 C2712） ----
void SetErrorLiteral(wchar_t* err, uint32_t cap, const wchar_t* text) {
    if (err == nullptr || cap == 0) return;
    size_t i = 0;
    for (; i + 1 < cap && text[i] != L'\0'; ++i) err[i] = text[i];
    err[i] = L'\0';
}

bool SafeGetInfo(IValidator* v, MtPluginInfo* info, bool& crashed) {
    crashed = false;
    __try {
        return v->getInfo(info);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
        return false;
    }
}

bool SafeInitialize(IValidator* v, const MtHostServices* host, wchar_t* err, uint32_t cap, bool& crashed) {
    crashed = false;
    __try {
        return v->initialize(host, err, cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
        SetErrorLiteral(err, cap, L"initialize 中发生访问冲突（结构化异常）");
        return false;
    }
}

bool SafeShutdown(IValidator* v, bool& crashed) {
    crashed = false;
    __try {
        v->shutdown();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
        return false;
    }
}

IValidator* SafeCreate(CreateValidatorFn fn, uint32_t hostSdkVersion, bool& crashed) {
    crashed = false;
    __try {
        return fn(hostSdkVersion);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
        return nullptr;
    }
}

void SafeDestroy(DestroyValidatorFn fn, IValidator* v, bool& crashed) {
    crashed = false;
    __try {
        fn(v);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
    }
}

void* SafeCreatePanel(CreateSettingsPanelFn fn, void* parentHwnd, const MtHostServices* host, bool& crashed) {
    crashed = false;
    __try {
        return fn(parentHwnd, host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
        return nullptr;
    }
}

void SafeDestroyPanel(DestroySettingsPanelFn fn, void* panelHwnd, bool& crashed) {
    crashed = false;
    __try {
        fn(panelHwnd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        crashed = true;
    }
}

// 插件日志回调（MtHostServices::log）。
// hostContext 被宿主用作“创建线程 ID”：仅当插件在宿主线程（加载/validate 所在线程）调用时
// 才写入 Logger；其它线程调用只 OutputDebugStringW，避免跨线程访问非线程安全的 Logger。
void MT_CALL PluginLogBridge(void* hostContext, int32_t level, const wchar_t* message) {
    try {
        if (message == nullptr) return;
        const DWORD hostTid = static_cast<DWORD>(reinterpret_cast<uintptr_t>(hostContext));
        if (hostTid == 0 || GetCurrentThreadId() != hostTid) {
            OutputDebugStringW(L"[MT_PLUGIN] ");
            OutputDebugStringW(message);
            OutputDebugStringW(L"\n");
            return;
        }
        logging::Level lv = logging::Level::Info;
        if (level == MT_LOG_ERROR) lv = logging::Level::Error;
        else if (level == MT_LOG_WARNING) lv = logging::Level::Warn;
        logging::Logger::instance().log(lv, L"PLUGIN", std::wstring(L"插件日志: ") + message);
    } catch (...) {
    }
}

const wchar_t* SignatureStateText(SignatureState s) {
    switch (s) {
        case SignatureState::Official: return L"official";
        case SignatureState::Unsigned: return L"unsigned";
        case SignatureState::Invalid: return L"invalid";
        case SignatureState::VerifyError: return L"verify_error";
    }
    return L"unknown";
}

} // namespace

PluginManager::PluginManager(int builtinOfficialCount) : builtinOfficialCount_(builtinOfficialCount) {
    hostThreadId_ = GetCurrentThreadId();
}

PluginManager::~PluginManager() {
    unloadAll();
}

void PluginManager::scanDirectory(const std::wstring& dir, const std::wstring& label,
                                  std::vector<std::wstring>& outPaths) const {
    logging::Logger& logger = logging::Logger::instance();
    if (dir.empty()) return;
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        logger.log(logging::Level::Info, L"PLUGIN", L"插件目录不存在，跳过: " + dir + L"（" + label + L"）");
        return;
    }
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(JoinDir(dir, L"*.dll").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) {
            logger.log(logging::Level::Info, L"PLUGIN", L"插件目录为空: " + dir + L"（" + label + L"）");
        } else {
            logger.log(logging::Level::Warn, L"PLUGIN",
                       L"枚举插件目录失败: " + dir + L"（" + label + L"）: " + util::FormatWin32Error(err));
        }
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        outPaths.push_back(JoinDir(dir, fd.cFileName));
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

int PluginManager::loadFromDirectories(const std::wstring& exeDir, bool enabled, const std::wstring& extraDir) {
    logging::Logger& logger = logging::Logger::instance();
    if (!enabled) {
        logger.log(logging::Level::Info, L"PLUGIN", L"plugin.enabled=false：跳过 DLL 插件扫描，仅使用内置校验器");
        return 0;
    }

    std::vector<std::wstring> paths;
    scanDirectory(JoinDir(exeDir, L"plugins"), L"plugins", paths);

    const std::wstring extra = util::Trim(extraDir);
    if (!extra.empty()) {
        const std::wstring extraAbs = IsAbsolutePath(extra) ? extra : JoinDir(exeDir, extra);
        scanDirectory(extraAbs, L"extraDir", paths);
    }

    // 按路径（不区分大小写）排序并去重：保证加载顺序确定、同一 DLL 不会因目录重叠被加载两次。
    std::sort(paths.begin(), paths.end(), [](const std::wstring& a, const std::wstring& b) {
        return util::ToLowerAscii(a) < util::ToLowerAscii(b);
    });
    paths.erase(std::unique(paths.begin(), paths.end(),
                            [](const std::wstring& a, const std::wstring& b) {
                                return util::ToLowerAscii(a) == util::ToLowerAscii(b);
                            }),
                paths.end());

    logger.log(logging::Level::Info, L"PLUGIN",
               L"开始加载 DLL 插件: 扫描到 " + std::to_wstring(paths.size()) + L" 个文件（目录: " +
                   JoinDir(exeDir, L"plugins") + (extra.empty() ? L"" : L"; extraDir=" + extra) + L"）");

    for (const std::wstring& path : paths) {
        loadOne(path);
    }

    logger.log(logging::Level::Info, L"PLUGIN",
               L"插件加载完成: 成功 " + std::to_wstring(entries_.size()) + L" 个（第三方 DLL），内置官方校验器 " +
                   std::to_wstring(builtinOfficialCount_) + L" 个；状态: " + statusText());
    return static_cast<int>(entries_.size());
}

bool PluginManager::loadOne(const std::wstring& dllPath) {
    logging::Logger& logger = logging::Logger::instance();
    const std::wstring fileName = util::FileNameOf(dllPath);

    // 1) 内嵌签名识别（在任何 LoadLibrary 之前完成；非官方需用户确认后才加载 DLL）。
    const SignatureCheck sig = VerifyEmbeddedSignatureFile(dllPath);
    const bool official = sig.isOfficial();
    logger.log(official ? logging::Level::Info : logging::Level::Warn, L"PLUGIN",
               L"签名校验: " + fileName + L" → " + (official ? L"官方插件" : L"非官方插件") + L"（state=" +
                   SignatureStateText(sig.state) + L"，" + sig.detail + L"）");

    bool approvedUnofficial = false;
    if (!official) {
        bool approved = false;
        if (confirmUnofficial_) {
            approved = confirmUnofficial_(dllPath, fileName, sig.detail);
        } else {
            approved = false; // 没有可询问的 UI：默认拒绝非官方插件
        }
        if (!approved) {
            logger.log(logging::Level::Warn, L"PLUGIN",
                       L"用户拒绝加载非官方插件: " + fileName + L"；已跳过（未调用 LoadLibrary）path=" + dllPath);
            return false;
        }
        approvedUnofficial = true;
        logger.log(logging::Level::Info, L"PLUGIN",
                   L"用户确认继续加载非官方插件: " + fileName + L"（每次启动都会重新询问，不记忆选择）");
    }

    // 2) LoadLibraryExW（使用 DLL 自身目录作为搜索路径的一部分）。
    HMODULE mod = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (mod == nullptr) {
        const DWORD err = GetLastError();
        logger.log(logging::Level::Error, L"PLUGIN",
                   L"加载 DLL 失败: " + fileName + L" LoadLibraryExW 错误 " + std::to_wstring(err) + L": " +
                       util::FormatWin32Error(err) + L" path=" + dllPath);
        return false;
    }

    // 3) 查找导出函数（必须：MtCreateValidator / MtDestroyValidator；可选：设置面板两个导出）。
    auto createFn = reinterpret_cast<CreateValidatorFn>(reinterpret_cast<void*>(GetProcAddress(mod, "MtCreateValidator")));
    auto destroyFn = reinterpret_cast<DestroyValidatorFn>(reinterpret_cast<void*>(GetProcAddress(mod, "MtDestroyValidator")));
    auto createPanelFn =
        reinterpret_cast<CreateSettingsPanelFn>(reinterpret_cast<void*>(GetProcAddress(mod, "MtCreateSettingsPanel")));
    auto destroyPanelFn =
        reinterpret_cast<DestroySettingsPanelFn>(reinterpret_cast<void*>(GetProcAddress(mod, "MtDestroySettingsPanel")));
    if (createFn == nullptr || destroyFn == nullptr) {
        logger.log(logging::Level::Error, L"PLUGIN",
                   L"导出缺失: " + fileName + L" 缺少 " +
                       (createFn == nullptr ? L"MtCreateValidator " : L"") +
                       (destroyFn == nullptr ? L"MtDestroyValidator" : L"") + L"；已跳过");
        FreeLibrary(mod);
        return false;
    }

    // 4) MtCreateValidator(MT_SDK_VERSION)。
    bool crashed = false;
    IValidator* v = SafeCreate(createFn, MT_SDK_VERSION, crashed);
    if (crashed) {
        logger.log(logging::Level::Error, L"PLUGIN", L"MtCreateValidator 发生访问冲突: " + fileName + L"；已跳过");
        FreeLibrary(mod);
        return false;
    }
    if (v == nullptr) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"MtCreateValidator 返回 nullptr（可能 SDK 主版本不匹配）: " + fileName + L" hostSdk=" +
                       SdkVersionText(MT_SDK_VERSION) + L"；已跳过");
        FreeLibrary(mod);
        return false;
    }

    const auto cleanupAfterCreate = [&]() {
        if (destroyFn != nullptr && v != nullptr) {
            bool destroyCrashed = false;
            SafeDestroy(destroyFn, v, destroyCrashed);
        }
        FreeLibrary(mod);
    };

    // 5) getInfo + 元信息校验。
    MtPluginInfo info{};
    info.structSize = static_cast<uint32_t>(sizeof(MtPluginInfo));
    bool infoCrashed = false;
    const bool infoOk = SafeGetInfo(v, &info, infoCrashed);
    if (infoCrashed) {
        logger.log(logging::Level::Error, L"PLUGIN", L"getInfo 发生访问冲突: " + fileName + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if (!infoOk) {
        logger.log(logging::Level::Warn, L"PLUGIN", L"getInfo 返回 false（插件拒绝被使用）: " + fileName + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if (info.structSize < sizeof(MtPluginInfo)) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"getInfo 返回的 structSize 过小: " + fileName + L" (" + std::to_wstring(info.structSize) + L" < " +
                       std::to_wstring(sizeof(MtPluginInfo)) + L")；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if ((info.sdkVersion >> 16) != (MT_SDK_VERSION >> 16)) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"SDK 主版本不符: " + fileName + L" 插件 sdk=" + SdkVersionText(info.sdkVersion) + L" 宿主 sdk=" +
                       SdkVersionText(MT_SDK_VERSION) + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if (info.apiVersion != MT_SDK_ABI_VERSION) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"ABI 版本不符: " + fileName + L" 插件 apiVersion=" + std::to_wstring(info.apiVersion) +
                       L" 宿主=" + std::to_wstring(MT_SDK_ABI_VERSION) + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    const std::wstring id = util::Trim(FixedWide(info.id, sizeof(info.id) / sizeof(info.id[0])));
    const std::wstring name = util::Trim(FixedWide(info.name, sizeof(info.name) / sizeof(info.name[0])));
    const std::wstring version = util::Trim(FixedWide(info.version, sizeof(info.version) / sizeof(info.version[0])));
    if (id.empty()) {
        logger.log(logging::Level::Warn, L"PLUGIN", L"getInfo 的 id 为空: " + fileName + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if (id == kBuiltinValidatorId) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"插件 id 与内置校验器冲突（" + id + L"）: " + fileName + L"；已跳过");
        cleanupAfterCreate();
        return false;
    }
    if (findEntry(id) != nullptr) {
        logger.log(logging::Level::Warn, L"PLUGIN",
                   L"插件 id 重复（" + id + L"）: " + fileName + L"（已加载: " + findEntry(id)->path + L"）；已跳过");
        cleanupAfterCreate();
        return false;
    }

    // 6) initialize（host.log 仅宿主线程写入 Logger；其它线程走 OutputDebugStringW）。
    MtHostServices host{};
    host.structSize = static_cast<uint32_t>(sizeof(MtHostServices));
    host.hostSdkVersion = MT_SDK_VERSION;
    host.hostContext = reinterpret_cast<void*>(static_cast<uintptr_t>(hostThreadId_));
    host.log = &PluginLogBridge;
    wchar_t errBuf[256] = {};
    bool initCrashed = false;
    const bool initOk = SafeInitialize(v, &host, errBuf, 256, initCrashed);
    if (initCrashed || !initOk) {
        const std::wstring reason = initCrashed ? std::wstring(L"initialize 发生访问冲突")
                                                : (errBuf[0] != L'\0' ? std::wstring(errBuf) : std::wstring(L"未提供原因"));
        logger.log(logging::Level::Error, L"PLUGIN",
                   L"initialize 失败: " + fileName + L"（id=" + id + L"）: " + reason + L"；已跳过");
        bool shutdownCrashed = false;
        SafeShutdown(v, shutdownCrashed);
        cleanupAfterCreate();
        return false;
    }

    // 7) 注册。
    PluginEntry entry;
    entry.id = id;
    entry.name = name.empty() ? id : name;
    entry.version = version;
    entry.path = dllPath;
    entry.official = official;
    entry.userApprovedUnofficial = approvedUnofficial;
    entry.module = mod;
    entry.validator = v;
    entry.destroyValidator = destroyFn;
    entry.createSettingsPanel = createPanelFn;
    entry.destroySettingsPanel = destroyPanelFn;
    entries_.push_back(std::move(entry));

    logger.log(logging::Level::Info, L"PLUGIN",
               L"已加载插件: id=" + id + L" name=" + name + L" version=" + version + L" 来源=" +
                   (official ? L"官方签名" : L"非官方(用户已确认)") + L" 设置面板=" +
                   (createPanelFn != nullptr ? L"有" : L"无") + L" path=" + dllPath);
    return true;
}

const PluginEntry* PluginManager::findEntry(const std::wstring& id) const {
    for (const PluginEntry& e : entries_) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

IValidator* PluginManager::findValidator(const std::wstring& id) const {
    for (const PluginEntry& e : entries_) {
        if (e.id == id) return (e.faulted || e.validator == nullptr) ? nullptr : e.validator;
    }
    return nullptr;
}

bool PluginManager::markFaulted(const std::wstring& id) {
    for (PluginEntry& e : entries_) {
        if (e.id == id) {
            if (!e.faulted) {
                e.faulted = true;
                logging::Logger::instance().log(logging::Level::Error, L"PLUGIN",
                                                L"插件已被禁用（本次会话不再调用）: id=" + id + L" path=" + e.path);
            }
            return true;
        }
    }
    return false;
}

std::wstring PluginManager::statusText() const {
    const int official = officialCount();
    const int third = thirdPartyCount();
    if (official + third <= 0) return std::wstring();
    std::wstring s = L"插件已加载";
    if (official > 0) s += L" · " + std::to_wstring(official) + L"官方";
    if (third > 0) s += L" · " + std::to_wstring(third) + L"第三方";
    return s;
}

void PluginManager::releaseEntry(PluginEntry& e) {
    logging::Logger& logger = logging::Logger::instance();
    if (e.validator != nullptr) {
        if (e.destroyValidator != nullptr) {
            bool shutdownCrashed = false;
            SafeShutdown(e.validator, shutdownCrashed);
            if (shutdownCrashed) {
                logger.log(logging::Level::Warn, L"PLUGIN", L"插件 shutdown() 发生访问冲突: id=" + e.id);
            }
            bool destroyCrashed = false;
            SafeDestroy(e.destroyValidator, e.validator, destroyCrashed);
            if (destroyCrashed) {
                logger.log(logging::Level::Warn, L"PLUGIN", L"插件 MtDestroyValidator 发生访问冲突: id=" + e.id);
            }
        }
        e.validator = nullptr;
    }
    if (e.module != nullptr) {
        FreeLibrary(e.module);
        e.module = nullptr;
    }
    logger.log(logging::Level::Info, L"PLUGIN",
               L"已卸载插件: id=" + e.id + L"（顺序: shutdown → MtDestroyValidator → FreeLibrary）path=" + e.path);
}

void PluginManager::unloadAll() {
    if (entries_.empty()) return;
    // 逆序卸载，与加载顺序相反。
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        releaseEntry(*it);
    }
    entries_.clear();
}

bool PluginManager::validateWithSeh(IValidator* validator, const MtValidatorContext* context, const MtPrimitiveSink* sink) {
    if (validator == nullptr || context == nullptr || sink == nullptr) return true; // 无校验器视为无输出
    ++inValidate_;
    bool ok = true;
    __try {
        validator->validate(context, sink);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    --inValidate_;
    return ok;
}

void* PluginManager::createSettingsPanel(const std::wstring& id, void* parentHwnd) {
    if (parentHwnd == nullptr) return nullptr;
    for (const PluginEntry& e : entries_) {
        if (e.id != id || e.validator == nullptr || e.faulted) continue;
        if (e.createSettingsPanel == nullptr) return nullptr;
        MtHostServices host{};
        host.structSize = static_cast<uint32_t>(sizeof(MtHostServices));
        host.hostSdkVersion = MT_SDK_VERSION;
        host.hostContext = reinterpret_cast<void*>(static_cast<uintptr_t>(hostThreadId_));
        host.log = &PluginLogBridge;
        bool crashed = false;
        void* panel = SafeCreatePanel(e.createSettingsPanel, parentHwnd, &host, crashed);
        if (crashed) {
            logging::Logger::instance().log(logging::Level::Warn, L"PLUGIN",
                                            L"插件 MtCreateSettingsPanel 发生访问冲突: id=" + id);
            return nullptr;
        }
        return panel;
    }
    return nullptr;
}

void PluginManager::destroySettingsPanel(const std::wstring& id, void* panelHwnd) {
    if (panelHwnd == nullptr) return;
    for (const PluginEntry& e : entries_) {
        if (e.id != id) continue;
        if (e.destroySettingsPanel != nullptr) {
            bool crashed = false;
            SafeDestroyPanel(e.destroySettingsPanel, panelHwnd, crashed);
            if (crashed) {
                logging::Logger::instance().log(logging::Level::Warn, L"PLUGIN",
                                                L"插件 MtDestroySettingsPanel 发生访问冲突: id=" + id);
            }
        }
        return;
    }
}

} // namespace plugin
