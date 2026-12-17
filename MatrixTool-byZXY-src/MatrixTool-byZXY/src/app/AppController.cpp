#include "app/AppController.h"
#include "common/ErrorAnalyzer.h"
#include "common/FileUtil.h"
#include "common/Logger.h"
#include "common/StringUtil.h"
#include "mem/AddressResolver.h"
#include "mem/CandidateImporter.h"
#include "mem/Privilege.h"
#include "render/Capture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

namespace {

const wchar_t* TargetBitnessLabel(const memory::MemoryReader& mem) {
#if defined(_WIN64)
    return mem.isTargetWow64() ? L"32 位 WOW64" : L"64 位";
#else
    (void)mem;
    return L"32 位";
#endif
}

// 只读进程显示用（无空格紧凑版）："64位" / "32位 WOW64" / "32位"。
std::wstring TargetBitnessShort(const memory::MemoryReader& mem) {
#if defined(_WIN64)
    return mem.isTargetWow64() ? L"32位 WOW64" : L"64位";
#else
    (void)mem;
    return L"32位";
#endif
}

std::wstring CandidateDedupeKey(const std::wstring& spec) {
    return util::ToLowerAscii(util::Trim(spec));
}

// <EXE 所在目录>：插件默认目录 = <exe目录>\plugins。
std::wstring ExecutableDirectory() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return util::DirectoryOf(std::wstring(buf, n));
    return std::wstring();
}

const wchar_t* ConfigStatusText(mtcfg::LoadStatus status) {
    switch (status) {
        case mtcfg::LoadStatus::Loaded: return L"Loaded";
        case mtcfg::LoadStatus::CreatedDefault: return L"CreatedDefault";
        case mtcfg::LoadStatus::InvalidUsedDefaults: return L"InvalidUsedDefaults";
    }
    return L"Unknown";
}

// 把当前“存储顺序 × 乘法约定”翻译成可读文本，并标出平移在原始内存里的元素序号。
// 目的：列向量/行向量选错时，用户能从状态栏与日志直接看出“平移现在是从哪几个元素取的”。
std::wstring MatrixConventionText(const matrixmath::MatrixLayout& layout) {
    int trans[3] = {0, 0, 0};
    const bool hasTrans = matrixmath::TranslationRawIndices(layout, trans);
    const bool colVec = layout.mulSide == matrixmath::MatrixMulSide::ColumnVector;
    const bool colMajor = layout.order == matrixmath::MatrixStorageOrder::ColumnMajor;
    std::wstring s = colMajor ? L"列主序" : L"行主序";
    s += colVec ? L"·列向量 v'=M·v" : L"·行向量 v'=v·M";
    if (hasTrans) {
        s += L"（平移@原始元素 " + std::to_wstring(trans[0]) + L"/" + std::to_wstring(trans[1]) + L"/" +
             std::to_wstring(trans[2]) + L"）";
    }
    return s;
}

} // namespace

AppController::AppController(std::wstring configPath) : configPath_(std::move(configPath)) {
    if (configPath_.empty()) configPath_ = mtcfg::DefaultConfigPath();
    builtinValidator_.initialize(nullptr, nullptr, 0);
    activeValidator_ = &builtinValidator_;
}

AppController::~AppController() {
    shutdown();
}

void AppController::setUi(IAppUi* ui, HWND hwnd) {
    ui_ = ui;
    hwnd_ = hwnd;
    if (hwnd_ == nullptr) ui_ = nullptr; // 没有通知窗口就无法启用热键，也不能回调 UI

    std::wstring hookErr;
    hotkeys_.configure(hotkeyBindings_, hwnd_, &hookErr);
    if (!hookErr.empty()) log(L"热键: " + hookErr);

    if (ui_ != nullptr) {
        ui_->uiNotifyConfigLoaded();
        ui_->uiNotifyCandidatesChanged();
        // 主窗口创建完成后再加载 DLL 插件：非官方插件警示框以主窗口为 owner 模态弹出。
        loadPlugins();
        ui_->uiNotifyState();
        std::vector<std::wstring> logs = std::move(pendingLogs_);
        pendingLogs_.clear();
        for (const std::wstring& line : logs) ui_->uiNotifyLog(line);
    }
}

void AppController::loadConfigOnStartup(std::wstring& startupMessage, bool& warning) {
    logging::Logger& logger = logging::Logger::instance();
    std::wstring logInitError;
    logger.initialize(&logInitError);
    logger.log(logging::Level::Info, L"LOG",
               L"日志目录: " + logger.logDir() +
                   (logInitError.empty() ? L"" : L"（初始化警告: " + logInitError + L"；日志将降级为内存环）"));

    // 配置目录：不存在则先递归创建（安全自动修复动作之一：只针对工具自身配置目录）。
    const std::wstring configDir = util::DirectoryOf(configPath_);
    bool dirCreated = false;
    logger.log(logging::Level::Info, L"CFG", L"配置路径: " + configPath_);
    if (!configDir.empty()) {
        const DWORD attr = GetFileAttributesW(configDir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            std::wstring dirErr;
            if (util::EnsureDirectory(configDir, dirErr)) {
                dirCreated = true;
                logger.log(logging::Level::Info, L"CFG", L"自动修复: 已创建配置目录 " + configDir);
            } else {
                logger.log(logging::Level::Warn, L"CFG", L"创建配置目录失败: " + configDir + L" " + dirErr);
            }
        }
    }

    SetLastError(ERROR_SUCCESS);
    mtcfg::LoadResult lr = mtcfg::LoadOrCreate(configPath_, config_);
    const DWORD loadLastErr = GetLastError();
    startupUsedFallback_ = false;
    configDirty_ = false;
    warning = false;
    startupMessage = lr.message;

    bool autoRepairHappened = false;
    std::wstring autoRepairNote;
    bool configBackupWritten = false; // 仅“原文件存在并被自动修复”时为 true；首次生成默认配置不算备份

    if (lr.status == mtcfg::LoadStatus::CreatedDefault) {
        // 配置文件不存在：LoadOrCreate 已经（必要时创建目录并）生成默认配置 → 自动修复完成。
        autoRepairHappened = true;
        autoRepairNote = dirCreated ? L"已创建配置目录并生成默认配置文件（首次运行）"
                                    : L"未找到配置文件，已生成默认配置文件（首次运行）";
    } else if (lr.status == mtcfg::LoadStatus::InvalidUsedDefaults || !lr.warnings.empty()) {
        // 配置文件存在读取/格式/字段问题：尝试安全自动修复（备份 config.bak + 逐字段容错写回修正版）。
        const std::wstring originalMessage = lr.message;
        const bool configInvalid = lr.parseOrValidateFailed ||
                                   originalMessage.find(L"解析失败") != std::wstring::npos ||
                                   originalMessage.find(L"内容无效") != std::wstring::npos;
        const std::wstring errorKey = configInvalid ? std::wstring(L"配置文件格式不正确") : std::wstring(L"配置读取失败");
        logger.log(logging::Level::Warn, L"CFG",
                   L"config 读取: path=" + configPath_ + L" status=" + ConfigStatusText(lr.status) +
                       L" lastErr=" + std::to_wstring(loadLastErr) +
                       L" problems=1；尝试自动修复（备份 config.bak + 写回修正版）");

        mtcfg::Config repaired;
        std::wstring backupPath;
        std::wstring repairError;
        std::vector<std::wstring> repairWarnings;
        bool hadBackup = false;
        const bool repairedOk =
            mtcfg::RepairConfigFile(configPath_, repaired, backupPath, repairWarnings, repairError, hadBackup);
        if (repairedOk) {
            config_ = std::move(repaired);
            autoRepairHappened = true;
            configBackupWritten = hadBackup;
            autoRepairNote = L"已自动修复: 原文件备份为 " + backupPath + L"，并写回修正版";
            if (!repairWarnings.empty()) {
                autoRepairNote += L"（" + repairWarnings.front() + (repairWarnings.size() > 1 ? L" 等" : L"") + L"）";
            }
            warning = true; // 弹一次汇总提示
            startupMessage = L"配置文件存在问题，已自动修复：\n\n" + autoRepairNote +
                             L"\n\n修复后的配置已生效。";
            for (const std::wstring& w : repairWarnings) log(L"配置修复: " + w);
            startupUsedFallback_ = false;
            reportErrorAndAnalyze(originalMessage, errorKey, L"AppController::loadConfigOnStartup",
                                  L"configPath: " + configPath_ + L"\nbackup: " + backupPath, false, autoRepairNote);
            // 已成功修复并写回：清除去重标记，允许以后同类配置问题再次生成快照。
            logger.markErrorRecovered(errorKey);
        } else {
            config_ = mtcfg::Config{};
            warning = true;
            startupUsedFallback_ = true;
            autoRepairNote = L"自动修复失败: " + repairError;
            startupMessage = L"配置文件无法读取或修复，本次使用默认配置（原文件未被覆盖）：\n\n" + originalMessage +
                             L"\n\n" + autoRepairNote;
            reportErrorAndAnalyze(originalMessage, errorKey, L"AppController::loadConfigOnStartup",
                                  L"configPath: " + configPath_ + L"\nautoRepair: " + autoRepairNote, false,
                                  autoRepairNote);
        }
    }

    // 证据埋点 e：配置读取（路径、成功/失败、lastErr、是否触发自动修复）。
    {
        const bool readOk = (lr.status == mtcfg::LoadStatus::Loaded || lr.status == mtcfg::LoadStatus::CreatedDefault) ||
                            autoRepairHappened;
        logger.log(readOk ? logging::Level::Info : logging::Level::Error, L"CFG",
                   L"config 读取结果: path=" + configPath_ + L" status=" + ConfigStatusText(lr.status) +
                       L" ok=" + std::wstring(readOk ? L"1" : L"0") + L" lastErr=" + std::to_wstring(loadLastErr) +
                       L" warnings=" + std::to_wstring(lr.warnings.size()) + L" autoRepair=" +
                       std::wstring(autoRepairHappened ? L"1" : L"0") +
                       (autoRepairNote.empty() ? L"" : L" note=" + autoRepairNote));
    }

    log(L"配置: " + startupMessage);
    for (const std::wstring& w : lr.warnings) log(L"配置警告: " + w);
    log(L"矩阵约定: " + MatrixConventionText(config_.matrix) +
        (config_.matrix.ignoreLastRow ? L"，ignoreLastRow=开" : L"，ignoreLastRow=关"));

    // 热键配置解析（键名/冲突）。失败时禁用热键并记录，不阻止程序启动。
    hotkeyBindings_ = input::HotkeyBindings{};
    std::wstring hkError;
    if (!input::BuildHotkeyBindings(config_.hotkeys.enabled, config_.hotkeys.previous, config_.hotkeys.next,
                                    config_.hotkeys.prevGroup, config_.hotkeys.nextGroup,
                                    config_.hotkeys.toggleLock, hotkeyBindings_, hkError)) {
        log(L"热键配置无效，已禁用热键: " + hkError);
        hotkeyBindings_.enabled = false;
    }
    hotkeys_.configure(hotkeyBindings_, nullptr, nullptr);

    // 载入候选列表（此时尚未附加进程，状态为待解析）。
    std::vector<std::pair<std::wstring, std::wstring>> items;
    items.reserve(config_.candidates.addresses.size());
    for (const std::wstring& a : config_.candidates.addresses) items.emplace_back(a, L"配置");
    size_t active = 0;
    if (!items.empty() && config_.candidates.activeIndex >= 0 &&
        static_cast<size_t>(config_.candidates.activeIndex) < items.size()) {
        active = static_cast<size_t>(config_.candidates.activeIndex);
    }
    candidates_.reset(items, active);

    // 权限与能力说明。
    log(privileges::IsProcessElevated() ? L"权限: 当前进程已以管理员身份运行"
                                        : L"权限: 当前进程未以管理员身份运行（部分受保护进程可能无法打开）");
    std::wstring privilegeDetail;
    const bool privilegeOk = privileges::EnableDebugPrivilege(privilegeDetail);
    log(L"权限: " + privilegeDetail + (privilegeOk ? L"" : L"（附加时会再次请求）"));
    log(L"采集: " + std::wstring(capture::DisplayName(capture::MethodFromConfig(config_.capture.method))) +
        L"；本轮不采集、不显示游戏画面");
    log(L"热键: " + std::wstring(hotkeyBindings_.enabled ? L"已启用" : L"已禁用") +
        L"（覆盖层显示中且本工具不在前台时生效；默认 ←/→ 组内切换，↑/↓ 换组，F8 锁定/解锁）");
    log(L"候选: 从配置载入 " + std::to_wstring(candidates_.count()) + L" 个；" +
        std::wstring(configBackupWritten
                         ? L"配置已自动修复并写回（原文件备份为 config.bak）"
                         : (autoRepairHappened ? autoRepairNote
                                               : (warning ? L"原配置文件未被覆盖，应用设置后才写回" : L"就绪"))));
}

void AppController::resolveAllCandidates() {
    const bool attached = memory_.isAttached();
    for (CandidateManager::Candidate& c : candidates_.itemsMutable()) {
        c.resolved = 0;
        c.resolvedOk = false;
        if (!attached) {
            c.status = L"未附加（待解析）";
            continue;
        }
        const memory::ParsedAddress parsed = memory::ParseAddressSpec(c.spec);
        if (parsed.kind == memory::AddressKind::Invalid) {
            c.status = L"地址语法错误: " + parsed.error;
            continue;
        }
        uint64_t addr = 0;
        std::wstring err;
        if (memory::ResolveParsedAddress(parsed, memory_, selectedModulePtr(), addr, err)) {
            c.resolvedOk = true;
            c.resolved = addr;
            if (parsed.kind == memory::AddressKind::ModuleOffset && hasSelectedModule_) {
                c.status = L"已解析（按所选模块 " + selectedModule_.name + L"）";
                // 地址文本里的模块名与所选模块不一致时明确标注“已忽略”，避免用户误以为两者都在生效。
                if (!util::EqualsIgnoreCase(parsed.moduleName, selectedModule_.name) &&
                    !util::EqualsIgnoreCase(util::FileNameOf(parsed.moduleName), selectedModule_.name)) {
                    c.status += L"；地址中 " + parsed.moduleName + L" 已忽略";
                }
            } else {
                c.status = L"已解析";
            }
        } else {
            c.status = L"解析失败: " + err;
        }
    }
}

void AppController::syncConfigCandidates() {
    config_.candidates.addresses = candidates_.specs();
    config_.candidates.activeIndex = candidates_.hasCurrent() ? static_cast<int>(candidates_.activeIndex()) : 0;
}

bool AppController::saveConfig() {
    syncConfigCandidates();
    logging::Logger& logger = logging::Logger::instance();
    std::wstring err;
    SetLastError(ERROR_SUCCESS);
    if (!mtcfg::Save(configPath_, config_, err)) {
        const DWORD lastErr = GetLastError();
        configDirty_ = true;
        // 证据埋点 e：配置写入失败（路径、lastErr、是否自动修复）。
        logger.log(logging::Level::Error, L"CFG",
                   L"config 写入失败: path=" + configPath_ + L" ok=0 lastErr=" + std::to_wstring(lastErr) +
                       L" error=" + err + L" autoRepair=0");
        log(L"保存配置失败: " + err);
        lastConfigErrorKey_ = L"保存配置失败";
        reportErrorAndAnalyze(L"保存配置失败: " + err, lastConfigErrorKey_, L"AppController::saveConfig",
                              L"configPath: " + configPath_ + L"\nlastErr=" + std::to_wstring(lastErr), true);
        return false;
    }
    configDirty_ = false;
    logger.log(logging::Level::Info, L"CFG", L"config 写入成功: path=" + configPath_ + L" ok=1 lastErr=0 autoRepair=0");
    if (!lastConfigErrorKey_.empty()) {
        logger.markErrorRecovered(lastConfigErrorKey_);
        lastConfigErrorKey_.clear();
    }
    return true;
}

bool AppController::applyConfig(const mtcfg::Config& newConfig, std::wstring& error) {
    mtcfg::Config c = newConfig;
    // 候选列表/当前索引由 CandidateManager 权威维护，不接受 UI 草稿里的旧值。
    c.candidates.addresses = candidates_.specs();
    c.candidates.activeIndex = candidates_.hasCurrent() ? static_cast<int>(candidates_.activeIndex()) : 0;

    if (!mtcfg::ValidateConfig(c, error)) return false;

    input::HotkeyBindings bindings;
    if (!input::BuildHotkeyBindings(c.hotkeys.enabled, c.hotkeys.previous, c.hotkeys.next, c.hotkeys.prevGroup,
                                    c.hotkeys.nextGroup, c.hotkeys.toggleLock, bindings, error)) {
        return false;
    }

    config_ = std::move(c);
    hotkeyBindings_ = bindings;
    configDirty_ = true;

    // 先落盘再切换运行状态：如果保存失败，内存中的新配置仍生效并标记 dirty，退出时会再试。
    logging::Logger& logger = logging::Logger::instance();
    std::wstring saveError;
    SetLastError(ERROR_SUCCESS);
    const bool saved = mtcfg::Save(configPath_, config_, saveError);
    const DWORD saveLastErr = saved ? 0 : GetLastError();
    if (saved) {
        configDirty_ = false;
    }
    logger.log(saved ? logging::Level::Info : logging::Level::Error, L"CFG",
               L"config 写入: path=" + configPath_ + L" ok=" + std::wstring(saved ? L"1" : L"0") +
                   L" lastErr=" + std::to_wstring(saveLastErr) + L" source=AppController::applyConfig" +
                   (saved ? L"" : L" error=" + saveError));

    std::wstring hookError;
    hotkeys_.configure(hotkeyBindings_, hwnd_, &hookError);
    if (!hookError.empty()) log(L"热键: " + hookError);

    if (saved) {
        log(L"配置已应用并保存");
        if (!lastConfigErrorKey_.empty()) {
            logger.markErrorRecovered(lastConfigErrorKey_);
            lastConfigErrorKey_.clear();
        }
    } else {
        // saveError 已经包含完整原因；单独记录，避免误以为已持久化。
        log(L"配置已在内存中应用，但保存失败: " + saveError);
        lastConfigErrorKey_ = L"保存配置失败";
        reportErrorAndAnalyze(L"保存配置失败: " + saveError, lastConfigErrorKey_, L"AppController::applyConfig",
                              L"configPath: " + configPath_ + L"\nlastErr=" + std::to_wstring(saveLastErr), true);
    }
    log(L"矩阵约定: " + MatrixConventionText(config_.matrix) +
        (config_.matrix.ignoreLastRow ? L"，ignoreLastRow=开" : L"，ignoreLastRow=关"));

    if (overlayVisible_) {
        forceRender_ = true;
        tick();
    }
    notifyState();
    return true;
}

bool AppController::attach(std::wstring& error) {
    if (overlayVisible_) stopOverlayInternal(true);

    clearSelectedModule();
    std::wstring localError;
    if (!memory_.attach(config_.process.processName, localError)) {
        error = localError;
        log(L"附加失败: " + localError);
        candidates_.resetResolution(memory_.isAttached() ? L"未解析" : L"未附加（待解析）");
        reportErrorAndAnalyze(L"附加失败: " + localError, L"附加失败", L"AppController::attach(按进程名)",
                              L"processName: " + config_.process.processName, true);
        notifyCandidates();
        notifyState();
        return false;
    }
    return finishAttach();
}

bool AppController::attachByPid(uint32_t pid, std::wstring& error) {
    if (overlayVisible_) stopOverlayInternal(true);

    clearSelectedModule();
    std::wstring localError;
    if (!memory_.attachByPid(static_cast<DWORD>(pid), localError)) {
        error = localError;
        log(L"附加失败: " + localError);
        candidates_.resetResolution(memory_.isAttached() ? L"未解析" : L"未附加（待解析）");
        reportErrorAndAnalyze(L"附加失败: " + localError, L"附加失败", L"AppController::attachByPid",
                              L"pid=" + std::to_wstring(pid), true);
        notifyCandidates();
        notifyState();
        return false;
    }
    return finishAttach();
}

bool AppController::finishAttach() {
    logging::Logger& logger = logging::Logger::instance();
    // 新会话成功附加：清除上一轮错误的去重标记，允许以后再次抓快照。
    logger.markErrorRecovered(L"目标进程已退出");
    logger.markErrorRecovered(L"附加失败");
    targetHwnd_ = nullptr;
    lastRenderedLines_.clear();
    lastRenderedRect_ = {};
    layerHasContent_ = false;
    forceRender_ = true;
    lastPublishedError_.clear();
    runtimeText_ = L"未显示覆盖层";

    // 默认选中主 exe 模块（需求）；配置里的 process.name / process.module 记录当前进程与所选模块。
    // NOTE：旧配置里的 process.moduleName 在本轮之后表示“当前所选模块”，不再是附加前必须校验的前提。
    clearSelectedModule();
    if (memory_.hasMainModule()) {
        selectedModule_ = memory_.mainModule();
        hasSelectedModule_ = true;
    } else if (!memory_.modules().empty()) {
        selectedModule_ = memory_.modules().front();
        hasSelectedModule_ = true;
    }
    config_.process.processName = memory_.processName();
    config_.process.moduleName = hasSelectedModule_ ? selectedModule_.name : std::wstring();
    configDirty_ = true;
    saveConfig(); // 立即持久化当前进程/模块；失败由 saveConfig() 记录日志，不影响附加

    resolveAllCandidates();
    size_t okCount = 0;
    for (const auto& c : candidates_.items()) {
        if (c.resolvedOk) ++okCount;
    }

    log(L"已附加进程 " + memory_.processName() + L"（PID " + std::to_wstring(memory_.pid()) + L"，目标 " +
        TargetBitnessLabel(memory_) + L"），枚举到 " + std::to_wstring(memory_.modules().size()) + L" 个模块");
    if (hasSelectedModule_) {
        log(L"当前模块（地址解析基址）: " + selectedModule_.name + L" @ " + util::Hex(selectedModule_.base) +
            L"；所有“模块名+偏移”地址按此基址解析，可在模块下拉框切换");
    }
    log(L"候选解析完成: 共 " + std::to_wstring(candidates_.count()) + L" 个，成功 " + std::to_wstring(okCount) +
        L" 个，失败 " + std::to_wstring(candidates_.count() - okCount) + L" 个");
    if (candidates_.count() == 0) {
        log(L"当前没有候选矩阵：请导入 .ct/.txt/.csv 或手动添加地址");
    }
    notifyCandidates();
    notifyState();
    return true;
}

void AppController::clearSelectedModule() {
    selectedModule_ = memory::ModuleInfo{};
    hasSelectedModule_ = false;
}

bool AppController::selectedModule(memory::ModuleInfo& out) const {
    if (!hasSelectedModule_) return false;
    out = selectedModule_;
    return true;
}

bool AppController::mainModule(memory::ModuleInfo& out) const {
    if (!memory_.isAttached() || !memory_.hasMainModule()) return false;
    out = memory_.mainModule();
    return true;
}

bool AppController::setActiveModule(const std::wstring& moduleName, std::wstring& error) {
    if (!memory_.isAttached()) {
        error = L"尚未附加目标进程，无法切换模块";
        return false;
    }
    memory::ModuleInfo module;
    std::wstring findError;
    if (!memory_.findModule(moduleName, module, findError)) {
        error = findError;
        return false;
    }
    if (hasSelectedModule_ && selectedModule_.base == module.base &&
        util::EqualsIgnoreCase(selectedModule_.name, module.name)) {
        return true; // 选择未变化（例如下拉框重建时同步选中项）
    }

    selectedModule_ = module;
    hasSelectedModule_ = true;
    config_.process.moduleName = module.name;
    configDirty_ = true;
    saveConfig();

    log(L"当前模块切换为 " + module.name + L" @ " + util::Hex(module.base) +
        L"（所有“模块名+偏移”地址改为按此基址解析）");
    resolveAllCandidates();
    forceRender_ = true;
    if (overlayVisible_) tick();
    notifyCandidates();
    notifyState();
    return true;
}

void AppController::rememberPickerTab(int tab) {
    if (tab < 0) tab = 0;
    if (tab > 2) tab = 2;
    if (config_.ui.pickerLastTab == tab) return;
    config_.ui.pickerLastTab = tab;
    configDirty_ = true;
    saveConfig();
}

// ---- DLL 插件（校验器） ---------------------------------------------------------------------

void AppController::loadPlugins() {
    logging::Logger& logger = logging::Logger::instance();
    activeValidator_ = &builtinValidator_;
    activePluginId_ = plugin::kBuiltinValidatorId;

    // 非官方插件确认：交给主窗口弹安全警告框（模态）；无 UI 时默认拒绝。
    plugins_.setConfirmUnofficial([this](const std::wstring& dllPath, const std::wstring& fileName,
                                         const std::wstring& reason) {
        if (ui_ == nullptr) return false;
        return ui_->uiConfirmUnofficialPlugin(dllPath, fileName, reason);
    });

    const std::wstring exeDir = ExecutableDirectory();
    const bool enabled = config_.plugin.enabled;
    logger.log(logging::Level::Info, L"PLUGIN",
               L"插件配置: enabled=" + std::wstring(enabled ? L"1" : L"0") + L" active=\"" + config_.plugin.active +
                   L"\" extraDir=\"" + config_.plugin.extraDir + L"\" exeDir=" + exeDir);
    plugins_.loadFromDirectories(exeDir, enabled, config_.plugin.extraDir);

    const std::wstring wanted = util::Trim(config_.plugin.active);
    if (wanted.empty() || wanted == plugin::kBuiltinValidatorId) {
        activeValidator_ = &builtinValidator_;
        activePluginId_ = plugin::kBuiltinValidatorId;
        logger.log(logging::Level::Info, L"PLUGIN", L"活动校验器: builtin.antenna（内置 AntennaValidator）");
        log(L"插件: 活动校验器为 builtin.antenna（内置）；" + plugins_.statusText());
        return;
    }

    IValidator* v = plugins_.findValidator(wanted);
    if (v != nullptr) {
        activeValidator_ = v;
        activePluginId_ = wanted;
        logger.log(logging::Level::Info, L"PLUGIN", L"活动校验器: " + wanted + L"（DLL 插件）");
        log(L"插件: 活动校验器已设为 DLL 插件 " + wanted + L"；" + plugins_.statusText());
        return;
    }

    // 活动插件丢失（未找到 / 加载失败 / 已被禁用）：回退内置并改写配置保存，保持配置与实际一致。
    const std::wstring old = wanted;
    activeValidator_ = &builtinValidator_;
    activePluginId_ = plugin::kBuiltinValidatorId;
    logger.log(logging::Level::Warn, L"PLUGIN",
               L"活动插件丢失: \"" + old + L"\" 不可用（未找到/加载失败/已禁用）→ 回退 builtin.antenna，并改写配置");
    log(L"插件: 活动插件 \"" + old + L"\" 不可用，已回退内置 AntennaValidator 并改写配置");
    config_.plugin.active = plugin::kBuiltinValidatorId;
    configDirty_ = true;
    syncConfigCandidates();
    std::wstring saveErr;
    SetLastError(ERROR_SUCCESS);
    if (!mtcfg::Save(configPath_, config_, saveErr)) {
        const DWORD err = GetLastError();
        logger.log(logging::Level::Error, L"CFG",
                   L"config 写入失败: path=" + configPath_ + L" ok=0 lastErr=" + std::to_wstring(err) +
                       L" error=" + saveErr + L" source=AppController::loadPlugins(活动插件回退)");
        log(L"插件: 回退后保存配置失败: " + saveErr);
    } else {
        configDirty_ = false;
        logger.log(logging::Level::Info, L"CFG",
                   L"config 写入成功: path=" + configPath_ + L" ok=1 lastErr=0 source=AppController::loadPlugins(活动插件回退)");
    }
}

std::vector<AppController::PluginViewItem> AppController::pluginList() const {
    std::vector<PluginViewItem> out;
    {
        PluginViewItem b;
        b.id = plugin::kBuiltinValidatorId;
        b.displayName = L"内置天线算法 (builtin.antenna)";
        b.builtin = true;
        b.official = true;
        b.active = (activePluginId_ == plugin::kBuiltinValidatorId);
        b.faulted = false;
        out.push_back(std::move(b));
    }
    for (const plugin::PluginEntry& e : plugins_.entries()) {
        PluginViewItem it;
        it.id = e.id;
        it.displayName = e.name + L" (" + e.id + L")" + (e.version.empty() ? L"" : L" v" + e.version) +
                         (e.official ? L" [官方]" : L" [非官方]") + (e.faulted ? L" [已禁用]" : L"");
        it.builtin = false;
        it.official = e.official;
        it.active = (activePluginId_ == e.id && !e.faulted);
        it.faulted = e.faulted;
        out.push_back(std::move(it));
    }
    return out;
}

bool AppController::setActivePlugin(const std::wstring& idIn, std::wstring& error) {
    const std::wstring id = util::Trim(idIn);
    logging::Logger& logger = logging::Logger::instance();
    if (id == plugin::kBuiltinValidatorId) {
        activeValidator_ = &builtinValidator_;
        activePluginId_ = plugin::kBuiltinValidatorId;
    } else {
        IValidator* v = plugins_.findValidator(id);
        if (v == nullptr) {
            const plugin::PluginEntry* e = plugins_.findEntry(id);
            error = (e == nullptr) ? (L"未找到插件: " + id)
                                   : (L"插件不可用（已因崩溃禁用或未初始化）: " + id);
            logger.log(logging::Level::Warn, L"PLUGIN", L"热切换失败: " + error);
            return false;
        }
        // 热切换只在 tick 之间发生（UI 线程）；validateWithSeh 内的 inValidate_ 计数用于防御性检查。
        activeValidator_ = v;
        activePluginId_ = id;
    }

    config_.plugin.active = activePluginId_;
    configDirty_ = true;
    forceRender_ = true;        // 换校验器后下一帧必须重绘
    lastRenderedLines_.clear(); // 避免旧校验器图元被当成“未变化”而跳过重绘
    if (saveConfig()) {
        logger.log(logging::Level::Info, L"PLUGIN", L"热切换活动插件: " + activePluginId_ + L"（已写回配置）");
    } else {
        logger.log(logging::Level::Warn, L"PLUGIN", L"热切换活动插件: " + activePluginId_ + L"（内存生效，配置保存失败）");
    }
    log(L"插件: 活动校验器切换为 " + activePluginId_ +
        (activePluginId_ == plugin::kBuiltinValidatorId ? L"（内置）" : L"（DLL 插件）"));
    if (overlayVisible_) tick();
    notifyState();
    return true;
}

void* AppController::createActivePluginPanel(void* parentHwnd) {
    if (parentHwnd == nullptr) return nullptr;
    if (activePluginId_ == plugin::kBuiltinValidatorId || activeValidator_ == &builtinValidator_) return nullptr;
    return plugins_.createSettingsPanel(activePluginId_, parentHwnd);
}

void AppController::destroyPluginPanel(const std::wstring& pluginId, void* panelHwnd) {
    if (panelHwnd == nullptr || pluginId.empty() || pluginId == plugin::kBuiltinValidatorId) return;
    plugins_.destroySettingsPanel(pluginId, panelHwnd);
}

void AppController::stopOverlayInternal(bool logStopped) {
    logging::Logger& logger = logging::Logger::instance();
    const bool wasVisible = overlayVisible_;
    // 证据埋点 f：覆盖层隐藏/停止时记录目标窗口句柄与目标矩形。
    logger.log(logging::Level::Info, L"OVL",
               L"覆盖层停止: wasVisible=" + std::wstring(wasVisible ? L"1" : L"0") + L" targetHwnd=" +
                   util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targetHwnd_))) + L" targetRect=(" +
                   std::to_wstring(lastRenderedRect_.x) + L"," + std::to_wstring(lastRenderedRect_.y) + L"," +
                   std::to_wstring(lastRenderedRect_.width) + L"," + std::to_wstring(lastRenderedRect_.height) +
                   L") logStopped=" + std::wstring(logStopped ? L"1" : L"0"));
    overlayVisible_ = false;
    if (overlay_.hwnd() != nullptr) overlay_.hideWindow();
    std::wstring hookErr;
    hotkeys_.setListening(false, hookErr);
    if (!hookErr.empty()) log(L"热键: " + hookErr);

    targetHwnd_ = nullptr;
    lastRenderedLines_.clear();
    lastRenderedRect_ = {};
    layerHasContent_ = false;
    forceRender_ = true;
    lastPublishedError_.clear();
    runtimeText_ = L"未显示覆盖层";
    if (wasVisible) {
        if (logStopped) log(L"覆盖层已停止");
        notifyState();
    }
}

void AppController::hideOverlay() {
    if (overlayVisible_) stopOverlayInternal(true);
}

void AppController::detach() {
    if (!memory_.isAttached()) {
        if (overlayVisible_) stopOverlayInternal(true);
        return;
    }
    if (overlayVisible_) stopOverlayInternal(false);
    memory_.detach(L"AppController::detach");
    clearSelectedModule();
    targetHwnd_ = nullptr;
    candidates_.setLocked(false);
    candidates_.resetResolution(L"未附加（待解析）");
    lastRenderedLines_.clear();
    lastRenderedRect_ = {};
    layerHasContent_ = false;
    forceRender_ = true;
    lastPublishedError_.clear();
    runtimeText_ = L"未显示覆盖层";
    log(L"已断开与目标进程的连接");
    notifyCandidates();
    notifyState();
}

bool AppController::ensureOverlayWindow(std::wstring& error) {
    return overlay_.create(GetModuleHandleW(nullptr), error);
}

bool AppController::showOverlay(std::wstring& error) {
    logging::Logger& logger = logging::Logger::instance();
    if (!memory_.isAttached()) {
        error = L"请先附加目标进程";
        log(L"显示覆盖层失败: " + error);
        logger.log(logging::Level::Warn, L"OVL", L"覆盖层显示失败: " + error + L" stage=precondition(not attached)");
        return false;
    }
    if (!memory_.isProcessAlive()) {
        // 判死瞬间：在 detach 关闭句柄前完成证据归因与错误快照（证据来自刚记录的 isProcessAlive）。
        error = L"目标进程已退出";
        log(L"显示覆盖层失败: " + error);
        logger.log(logging::Level::Error, L"OVL",
                   L"覆盖层显示失败: " + error + L" stage=isProcessAlive | " +
                       logging::DescribeAliveEvidence(memory_.lastAliveEvidence()));
        reportErrorAndAnalyze(error, L"目标进程已退出", L"AppController::showOverlay",
                              L"errorFull: 显示覆盖层失败: 目标进程已退出", true);
        detach();
        return false;
    }
    std::wstring localError;
    if (!ensureOverlayWindow(localError)) {
        error = localError;
        log(L"显示覆盖层失败: " + localError);
        logger.log(logging::Level::Error, L"OVL", L"覆盖层显示失败: " + localError + L" stage=ensureOverlayWindow");
        reportErrorAndAnalyze(L"显示覆盖层失败: " + localError, L"显示覆盖层失败", L"AppController::showOverlay",
                              L"stage: ensureOverlayWindow", true);
        return false;
    }
    const HWND target = windowutil::FindMainWindowForProcess(memory_.pid());
    if (target == nullptr) {
        error = L"未找到目标进程的可见主窗口（游戏可能尚未创建主窗口，或只存在于托盘）";
        log(L"显示覆盖层失败: " + error);
        logger.log(logging::Level::Error, L"OVL", L"覆盖层显示失败: " + error + L" stage=FindMainWindowForProcess pid=" +
                                                  std::to_wstring(memory_.pid()));
        reportErrorAndAnalyze(L"显示覆盖层失败: " + error, L"显示覆盖层失败", L"AppController::showOverlay",
                              L"stage: FindMainWindowForProcess", true);
        return false;
    }

    // 证据埋点 f：覆盖层显示时记录目标窗口句柄与目标矩形（客户区屏幕物理像素）。
    windowutil::ClientRectScreen targetRect{};
    const bool hasRect = windowutil::GetClientRectScreen(target, targetRect);
    logger.log(logging::Level::Info, L"OVL",
               L"覆盖层显示: targetHwnd=" + util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(target))) +
                   L" pid=" + std::to_wstring(memory_.pid()) +
                   (hasRect ? (L" targetRect=(" + std::to_wstring(targetRect.x) + L"," +
                               std::to_wstring(targetRect.y) + L"," + std::to_wstring(targetRect.width) + L"," +
                               std::to_wstring(targetRect.height) + L")")
                            : std::wstring(L" targetRect=(获取客户区失败)")));

    targetHwnd_ = target;
    overlayVisible_ = true;
    lastRenderedLines_.clear();
    lastRenderedRect_ = {};
    layerHasContent_ = false;
    forceRender_ = true;
    lastPublishedError_.clear();
    runtimeText_ = L"覆盖层已启动，等待首次读取…";

    std::wstring hookError;
    if (!hotkeys_.setListening(true, hookError)) {
        log(L"热键钩子不可用（覆盖层仍可显示，可用列表双击切换）: " + hookError);
    }

    log(L"覆盖层已显示：目标窗口 " + util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(target))) +
        L"；热键" + std::wstring(hotkeyBindings_.enabled ? L"已启用" : L"已禁用"));
    notifyState();
    tick();
    return true;
}

void AppController::publishRuntime(const std::wstring& text, const std::wstring& error) {
    const bool textChanged = (text != runtimeText_);
    const bool errorChanged = (error != lastPublishedError_);
    runtimeText_ = text;
    if (errorChanged) {
        if (!error.empty()) {
            log(L"运行状态: " + error);
            // 新错误（与上次错误文本不同）：规则归因 + 错误快照（同文本持续存在时不会走到这里，天然去重）。
            reportErrorAndAnalyze(error, error, L"AppController::publishRuntime", L"runtimeText: " + text, true);
        } else if (!lastPublishedError_.empty()) {
            log(L"运行状态: 已恢复正常");
            // 错误恢复：清除当前错误去重标记，允许同一错误以后再次抓快照。
            logging::Logger::instance().markErrorRecovered();
        }
        lastPublishedError_ = error;
    }
    if (textChanged || errorChanged) notifyState();
}

AppController::EntityReadResult AppController::readEntities() {
    EntityReadResult out;
    const mtcfg::EntityConfig& ec = config_.entity;
    out.totalSources = ec.sources.size();

    const uint32_t minOff = std::min({ec.offsetX, ec.offsetY, ec.offsetZ});
    const uint32_t maxOff = std::max({ec.offsetX, ec.offsetY, ec.offsetZ});
    const uint32_t span = maxOff + 4u - minOff; // offsets 已校验 <= 0xFFFF，不会溢出

    auto noteError = [&](const std::wstring& msg) {
        if (out.error.empty()) out.error = msg;
    };

    for (size_t si = 0; si < ec.sources.size(); ++si) {
        const mtcfg::EntitySourceConfig& src = ec.sources[si];
        const std::wstring label = L"坐标源 #" + std::to_wstring(si + 1) + L" (" + src.address + L")";
        size_t validFromSource = 0;

        const memory::ParsedAddress parsed = memory::ParseAddressSpec(src.address);
        if (parsed.kind == memory::AddressKind::Invalid) {
            ++out.failedSources;
            noteError(label + L": " + parsed.error);
            continue;
        }
        uint64_t base = 0;
        std::wstring err;
        if (!memory::ResolveParsedAddress(parsed, memory_, selectedModulePtr(), base, err)) {
            ++out.failedSources;
            noteError(label + L": " + err);
            continue;
        }
        if (base > std::numeric_limits<uint64_t>::max() - minOff) {
            ++out.failedSources;
            noteError(label + L": 地址 + 偏移 发生 64 位溢出");
            continue;
        }

        auto pushEntity = [&](uint64_t entityBase, const uint8_t* xPtr, const uint8_t* yPtr, const uint8_t* zPtr) {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            std::memcpy(&x, xPtr, sizeof(x));
            std::memcpy(&y, yPtr, sizeof(y));
            std::memcpy(&z, zPtr, sizeof(z));
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
            MtEntity e{};
            e.structSize = static_cast<uint32_t>(sizeof(MtEntity));
            e.flags = 0;
            e.worldX = static_cast<double>(x);
            e.worldY = static_cast<double>(y);
            e.worldZ = static_cast<double>(z);
            e.sourceAddress = entityBase + ec.offsetX;
            e.entityIndex = static_cast<uint32_t>(out.entities.size()); // 宿主分配的顺序索引
            e.reserved = 0;
            out.entities.push_back(e);
            return true;
        };

        if (!src.isArray) {
            // 单个实体：读取 [minOff, maxOff+4) 一段，再按配置偏移解析 X/Y/Z。
            std::vector<uint8_t> block(span);
            if (!memory_.readBytes(base + minOff, block.data(), block.size(), err)) {
                ++out.failedSources;
                noteError(label + L": " + err);
                continue;
            }
            const uint8_t* b = block.data();
            if (pushEntity(base, b + (ec.offsetX - minOff), b + (ec.offsetY - minOff), b + (ec.offsetZ - minOff))) {
                ++validFromSource;
            } else {
                ++out.failedSources;
                noteError(label + L": 坐标为 NaN/Inf");
            }
        } else {
            // 实体数组：起始地址 + i*stride；整块读取以提高每帧效率（读取上限见 Config 校验）。
            if (src.count < 1 || src.count > mtcfg::kMaxEntityCountPerSource || ec.stride == 0 ||
                static_cast<uint64_t>(maxOff) + 4u > ec.stride) {
                ++out.failedSources;
                noteError(label + L": 数组参数无效（数量/stride 超出范围）");
                continue;
            }
            const uint64_t totalSpan = static_cast<uint64_t>(src.count - 1) * ec.stride + span;
            if (totalSpan > mtcfg::kMaxEntitySpanBytes) {
                ++out.failedSources;
                noteError(label + L": 数组读取范围超过 16MB 上限");
                continue;
            }
            std::vector<uint8_t> block(static_cast<size_t>(totalSpan));
            if (!memory_.readBytes(base + minOff, block.data(), block.size(), err)) {
                ++out.failedSources;
                noteError(label + L": " + err);
                continue;
            }
            size_t skippedNonFinite = 0;
            for (int i = 0; i < src.count; ++i) {
                const uint64_t entityBase = base + static_cast<uint64_t>(i) * ec.stride;
                const size_t rowOffset = static_cast<size_t>(i) * ec.stride;
                const uint8_t* row = block.data() + rowOffset;
                if (pushEntity(entityBase, row + (ec.offsetX - minOff), row + (ec.offsetY - minOff),
                               row + (ec.offsetZ - minOff))) {
                    ++validFromSource;
                } else {
                    ++skippedNonFinite;
                }
            }
            if (skippedNonFinite > 0) {
                noteError(label + L": 跳过 " + std::to_wstring(skippedNonFinite) + L" 个坐标为 NaN/Inf 的实体");
            }
            if (validFromSource == 0) ++out.failedSources;
        }
    }
    return out;
}

void AppController::tick() {
    if (!overlayVisible_ || shutdownDone_) return;

    if (!memory_.isAttached()) {
        stopOverlayInternal(true);
        return;
    }
    if (!memory_.isProcessAlive()) {
        stopOverlayInternal(false);
        runtimeText_ = L"目标进程已退出，已自动断开连接";
        log(L"目标进程已退出，已自动断开连接");
        // 判死瞬间：在 detach 关闭句柄前完成归因与错误快照（去重键与 isProcessAlive 跳变快照一致）。
        reportErrorAndAnalyze(L"目标进程已退出", L"目标进程已退出", L"AppController::tick",
                              L"runtimeText: 目标进程已退出，已自动断开连接；检测入口: tick", true);
        memory_.detach(L"AppController::tick(目标进程已退出)");
        clearSelectedModule();
        targetHwnd_ = nullptr;
        candidates_.setLocked(false);
        candidates_.resetResolution(L"未附加（待解析）");
        lastPublishedError_.clear();
        notifyCandidates();
        notifyState();
        return;
    }
    if (targetHwnd_ == nullptr || !IsWindow(targetHwnd_)) {
        stopOverlayInternal(false);
        runtimeText_ = L"目标窗口已销毁，覆盖层已停止；目标重建窗口后请重新点击“显示覆盖层”";
        lastPublishedError_ = L"目标窗口已销毁";
        log(L"运行状态: 目标窗口已销毁，覆盖层已停止");
        reportErrorAndAnalyze(L"目标窗口已销毁，覆盖层已停止", L"目标窗口已销毁", L"AppController::tick",
                              L"targetHwnd=" + util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targetHwnd_))),
                              true);
        notifyState();
        return;
    }
    if (IsIconic(targetHwnd_)) {
        if (overlay_.isShown()) overlay_.hideWindow();
        publishRuntime(L"目标窗口已最小化，覆盖层暂时隐藏（恢复窗口后自动继续）", std::wstring());
        return;
    }

    windowutil::ClientRectScreen rect;
    if (!windowutil::GetClientRectScreen(targetHwnd_, rect)) {
        if (overlay_.isShown()) overlay_.hideWindow();
        publishRuntime(L"目标窗口客户区为空，覆盖层暂时隐藏", std::wstring());
        return;
    }

    std::wstring layerError;
    if (!overlay_.setTargetRect(rect, layerError)) {
        const std::wstring err = L"覆盖层定位失败: " + layerError;
        stopOverlayInternal(false);
        runtimeText_ = err;
        lastPublishedError_ = err;
        log(L"运行状态: " + err);
        reportErrorAndAnalyze(err, err, L"AppController::tick(setTargetRect)",
                              L"targetRect: x=" + std::to_wstring(rect.x) + L" y=" + std::to_wstring(rect.y) +
                                  L" w=" + std::to_wstring(rect.width) + L" h=" + std::to_wstring(rect.height),
                              true);
        notifyState();
        return;
    }

    // 出错路径统一处理：清掉旧图元（只清一次），更新状态并把错误文本作为去重键。
    auto fail = [&](const std::wstring& err) {
        std::wstring detail = err;
        std::wstring clearError;
        const bool needClear = layerHasContent_ || forceRender_ || rect != lastRenderedRect_;
        if (needClear) {
            if (overlay_.isShown()) overlay_.clear(clearError);
            lastRenderedLines_.clear();
            lastRenderedRect_ = rect;
            layerHasContent_ = false;
            forceRender_ = false;
            if (!clearError.empty()) detail += L"；清空覆盖层失败: " + clearError;
        }
        // 证据埋点 f：覆盖层失败时记录目标矩形与失败原因原文（进入 full 日志与错误快照切片）。
        logging::Logger::instance().log(logging::Level::Error, L"OVL",
                                        L"覆盖层运行失败: " + detail + L" targetHwnd=" +
                                            util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targetHwnd_))) +
                                            L" targetRect=(" + std::to_wstring(rect.x) + L"," +
                                            std::to_wstring(rect.y) + L"," + std::to_wstring(rect.width) + L"," +
                                            std::to_wstring(rect.height) + L")");
        publishRuntime(L"错误: " + detail, err);
    };

    if (!candidates_.hasCurrent()) {
        fail(L"没有候选矩阵（请导入 .ct/.txt/.csv，或手动添加地址）");
        return;
    }
    const size_t activeIndex = candidates_.activeIndex();
    CandidateManager::Candidate& cand = candidates_.itemsMutable()[activeIndex];
    if (!cand.resolvedOk) {
        fail(L"当前矩阵地址不可用 [" + cand.spec + L"]: " + cand.status);
        return;
    }

    // 1) 矩阵布局与规范 4×4 解码。
    std::wstring err;
    if (!matrixmath::ValidateLayout(config_.matrix, err)) {
        fail(L"矩阵配置无效: " + err);
        return;
    }
    const size_t rawSize = matrixmath::RawByteSize(config_.matrix);
    if (rawSize == 0 || rawSize > 128) {
        fail(L"矩阵配置无效: 原始字节数异常");
        return;
    }
    std::array<uint8_t, 128> raw{};
    if (!memory_.readBytes(cand.resolved, raw.data(), rawSize, err)) {
        fail(L"读取矩阵失败: " + err);
        return;
    }
    float canonical[16] = {};
    if (!matrixmath::DecodeCanonicalMatrix(raw.data(), rawSize, config_.matrix, canonical, err)) {
        fail(L"解析矩阵失败: " + err);
        return;
    }

    // 2) 读取 1..N 个实体的世界坐标。
    EntityReadResult entityResult = readEntities();
    if (entityResult.entities.empty() && !entityResult.error.empty()) {
        fail(L"读取实体坐标失败: " + entityResult.error);
        return;
    }

    // 3) 投影宽高：自动模式实时取目标客户区；手动模式用配置值。
    const float projW = config_.screen.autoSize ? static_cast<float>(rect.width) : static_cast<float>(config_.screen.width);
    const float projH = config_.screen.autoSize ? static_cast<float>(rect.height) : static_cast<float>(config_.screen.height);
    if (!(projW > 0.0f) || !(projH > 0.0f)) {
        fail(L"投影宽高无效");
        return;
    }

    // 4) 填充 SDK 输入并调用当前活动 Validator（内置 AntennaValidator 或 DLL 插件；只产出图元）。
    const mtcfg::ColorConfig& lc = config_.overlay.lineColor;
    builtinValidator_.setStyle(static_cast<float>(lc.r) / 255.0f, static_cast<float>(lc.g) / 255.0f,
                               static_cast<float>(lc.b) / 255.0f, static_cast<float>(lc.a) / 255.0f,
                               static_cast<float>(config_.overlay.thickness));

    MtValidatorContext ctx{};
    ctx.structSize = static_cast<uint32_t>(sizeof(MtValidatorContext));
    ctx.sdkVersion = MT_SDK_VERSION;
    ctx.entities = entityResult.entities.empty() ? nullptr : entityResult.entities.data();
    ctx.entityCount = static_cast<uint32_t>(entityResult.entities.size());
    ctx.flags = 0;

    const UINT targetDpi = GetDpiForWindow(targetHwnd_);
    ctx.viewport.structSize = static_cast<uint32_t>(sizeof(MtViewport));
    ctx.viewport.width = projW;
    ctx.viewport.height = projH;
    ctx.viewport.dpiScale = targetDpi > 0 ? static_cast<float>(targetDpi) / 96.0f : 1.0f;
    ctx.viewport.reserved = 0;

    ctx.projection.structSize = static_cast<uint32_t>(sizeof(MtProjection));
    ctx.projection.valid = 1;
    std::memcpy(ctx.projection.m, canonical, sizeof(canonical));
    ctx.projection.viewportWidth = projW;
    ctx.projection.viewportHeight = projH;
    ctx.projection.nearW = 0.0f;

    ctx.matrixAddress = cand.resolved;
    ctx.timestampMs = GetTickCount64();

    collector_.clear();
    MtPrimitiveSink sink = collector_.sink();
    // SEH 保护调用：插件 validate 访问冲突不会让宿主崩溃。
    const bool validateOk = plugins_.validateWithSeh(activeValidator_, &ctx, &sink);
    if (!validateOk) {
        const std::wstring crashedId = activePluginId_;
        const plugin::PluginEntry* crashedEntry = plugins_.findEntry(crashedId);
        const std::wstring crashedPath = crashedEntry != nullptr ? crashedEntry->path : std::wstring();
        std::wstring errText = L"插件校验崩溃（访问冲突），已禁用插件并回退内置 AntennaValidator: " + crashedId;
        logging::Logger::instance().log(logging::Level::Error, L"PLUGIN",
                                        L"validate 触发结构化异常: id=" + crashedId + L" path=" + crashedPath +
                                            L"；本次会话禁用该插件并回退内置");
        const bool wasPlugin = (activeValidator_ != &builtinValidator_);
        plugins_.markFaulted(crashedId);
        activeValidator_ = &builtinValidator_;
        activePluginId_ = plugin::kBuiltinValidatorId;
        // 本次会话内不再调用该插件；不改写 config.plugin.active（下次启动仍会尝试加载它）。
        collector_.clear();
        if (wasPlugin) {
            MtPrimitiveSink fallbackSink = collector_.sink();
            builtinValidator_.validate(&ctx, &fallbackSink); // 内置实现立即回退输出，避免本帧空白
        }
        errText += L"；plugin.active 保留原值（仅本次会话回退）";
        log(errText);
        reportErrorAndAnalyze(errText, L"插件校验崩溃", L"AppController::tick(validate)",
                              L"pluginId: " + crashedId + L"\npluginPath: " + crashedPath +
                                  L"\nfallback: builtin.antenna（本次会话禁用）",
                              false);
        notifyState(); // 刷新顶部状态/状态栏/插件下拉框与设置面板
    }

    // 5) 渲染。图元与矩形都没变时跳过 GDI+ / UpdateLayeredWindow（静止时几乎零开销）。
    const bool needRender = forceRender_ || rect != lastRenderedRect_ ||
                            !SameLinePrimitives(collector_.lines, lastRenderedLines_);
    if (needRender) {
        std::wstring renderError;
        if (!overlay_.render(collector_.lines, renderError)) {
            fail(L"覆盖层绘制失败: " + renderError);
            return;
        }
        lastRenderedLines_ = collector_.lines;
        lastRenderedRect_ = rect;
        layerHasContent_ = !collector_.lines.empty();
        forceRender_ = false;
    }

    // 6) 状态文本。只有文本或错误变化时才通知 UI；错误仅在“变化时”写日志，避免每帧刷屏。
    std::wstring text = L"实体 " + std::to_wstring(entityResult.entities.size()) + L" 个 | 图元 " +
                        std::to_wstring(collector_.lines.size()) + L" 条 | 候选 #" +
                        std::to_wstring(activeIndex + 1) + L"/" + std::to_wstring(candidates_.count()) +
                        L"（组 " + std::to_wstring(candidates_.activeGroup() + 1) + L"/" +
                        std::to_wstring(std::max<size_t>(1, candidates_.groupCount())) + L"） | 矩阵 " +
                        util::Hex(cand.resolved) + L" | 约定 " + MatrixConventionText(config_.matrix) +
                        L" | 投影 " + std::to_wstring(rect.width) + L"×" +
                        std::to_wstring(rect.height) +
                        (config_.screen.autoSize ? L"（自动）" : L"（手动宽高，覆盖层按客户区）");
    if (!config_.screen.autoSize) {
        text += L" | 手动投影 " + std::to_wstring(config_.screen.width) + L"×" +
                std::to_wstring(config_.screen.height);
    }
    if (collector_.unsupportedCount > 0) {
        text += L" | 忽略未支持/无效图元 " + std::to_wstring(collector_.unsupportedCount);
    }
    std::wstring errorForPublish;
    if (!entityResult.error.empty()) {
        text += L" | 坐标源失败 " + std::to_wstring(entityResult.failedSources) + L"/" +
                std::to_wstring(entityResult.totalSources) + L": " + entityResult.error;
        errorForPublish = entityResult.error;
    }
    publishRuntime(text, errorForPublish);
}

void AppController::handleHotkey(input::HotkeyAction action) {
    if (!overlayVisible_) return;

    if (action == input::HotkeyAction::ToggleLock) {
        if (!candidates_.hasCurrent()) {
            log(L"锁定/解锁: 当前没有候选矩阵");
            return;
        }
        const bool locked = candidates_.toggleLock();
        log(locked ? std::wstring(L"已锁定当前矩阵（方向键不再切换候选/分组）")
                   : std::wstring(L"已解锁当前矩阵"));
        notifyState();
        return;
    }

    if (!candidates_.hasCurrent()) return;
    if (candidates_.locked()) {
        log(L"当前矩阵已锁定，忽略切换键（按 " + config_.hotkeys.toggleLock + L" 解锁）");
        return;
    }

    bool changed = false;
    switch (action) {
        case input::HotkeyAction::Previous: changed = candidates_.moveWithinGroup(-1); break;
        case input::HotkeyAction::Next: changed = candidates_.moveWithinGroup(+1); break;
        case input::HotkeyAction::PrevGroup: changed = candidates_.moveGroup(-1); break;
        case input::HotkeyAction::NextGroup: changed = candidates_.moveGroup(+1); break;
        default: break;
    }
    if (!changed) return;

    syncConfigCandidates();
    configDirty_ = true;
    forceRender_ = true;
    notifyActive();
    tick();
    notifyState();
}

bool AppController::importCandidates(const std::wstring& path, bool append, std::wstring& summary, std::wstring& error) {
    importer::ImportOptions opt;
    opt.ctPreferRealAddress = config_.import.ctPreferRealAddress;
    opt.csvAddressColumn = config_.import.csvAddressColumn;
    const importer::ImportResult r = importer::ImportAddressFile(path, opt);
    const std::wstring fileName = util::FileNameOf(path);

    for (size_t i = 0; i < r.warnings.size() && i < 8; ++i) log(L"导入警告: " + r.warnings[i]);
    if (r.warnings.size() > 8) log(L"导入警告: 另有 " + std::to_wstring(r.warnings.size() - 8) + L" 条警告未显示");

    if (!r.ok) {
        error = fileName + L": " + r.error;
        log(L"导入失败: " + error);
        return false;
    }

    std::vector<std::pair<std::wstring, std::wstring>> merged;
    std::unordered_set<std::wstring> seen;
    if (append) {
        for (const auto& c : candidates_.items()) {
            merged.emplace_back(c.spec, c.source);
            seen.insert(CandidateDedupeKey(c.spec));
        }
    }
    const size_t oldCount = merged.size();
    bool gotNew = false;
    size_t firstNewIndex = 0;
    size_t added = 0;
    size_t duplicate = 0;
    size_t invalid = 0;

    for (const importer::ImportedItem& item : r.items) {
        const std::wstring clean = util::Trim(item.spec);
        const memory::ParsedAddress parsed = memory::ParseAddressSpec(clean);
        if (parsed.kind == memory::AddressKind::Invalid) {
            ++invalid;
            if (invalid <= 5) {
                log(L"导入警告: " + fileName + L" 第 " + std::to_wstring(item.line) + L" 行语法无效: " + parsed.error);
            }
            continue;
        }
        const std::wstring key = CandidateDedupeKey(clean);
        if (seen.find(key) != seen.end()) {
            ++duplicate;
            continue;
        }
        seen.insert(key);
        if (!gotNew) {
            firstNewIndex = merged.size();
            gotNew = true;
        }
        merged.emplace_back(clean, fileName);
        ++added;
    }

    if (added == 0) {
        error = fileName + L": 没有新增候选矩阵（有效 " + std::to_wstring(r.items.size() - invalid) +
                L" 个，重复 " + std::to_wstring(duplicate) + L"，语法无效 " + std::to_wstring(invalid) + L"）";
        log(L"导入未新增候选: " + error);
        return false;
    }

    const size_t active = gotNew ? firstNewIndex : oldCount;
    candidates_.reset(merged, active);
    config_.import.lastFilePath = path;
    resolveAllCandidates();
    forceRender_ = true;
    syncConfigCandidates();
    configDirty_ = true;
    saveConfig();

    summary = L"导入完成（" + fileName + L"）: 新增 " + std::to_wstring(added) + L" 个，重复跳过 " +
              std::to_wstring(duplicate) + L" 个，语法无效 " + std::to_wstring(invalid) + L" 个；当前共 " +
              std::to_wstring(candidates_.count()) + L" 个候选，" + std::to_wstring(candidates_.groupCount()) +
              L" 组；当前为第 " + std::to_wstring(candidates_.activeGroup() + 1) + L" 组第 " +
              std::to_wstring(candidates_.activeInGroup() + 1) + L" 个";
    log(summary + L"；文件: " + path);

    notifyCandidates();
    notifyActive();
    if (overlayVisible_) tick();
    notifyState();
    return true;
}

bool AppController::importCandidatesFromCtText(const std::wstring& text, std::wstring& summary, std::wstring& error) {
    const std::wstring cleanText = util::Trim(text);
    if (cleanText.empty()) {
        error = L"文本框为空：请先粘贴 CT 表（XML）内容";
        log(L"CT 粘贴导入失败: " + error);
        return false;
    }
    const importer::ImportResult r = importer::ImportCtText(cleanText, config_.import.ctPreferRealAddress);
    for (size_t i = 0; i < r.warnings.size() && i < 8; ++i) log(L"CT 粘贴警告: " + r.warnings[i]);
    if (r.warnings.size() > 8) log(L"CT 粘贴警告: 另有 " + std::to_wstring(r.warnings.size() - 8) + L" 条警告未显示");
    if (!r.ok) {
        error = L"CT 解析失败: " + r.error;
        log(L"CT 粘贴导入失败: " + error);
        return false;
    }

    // 默认行为：追加到现有候选列表（不替换），按规范地址去重；追加成功后选中第一个新增项。
    std::vector<std::pair<std::wstring, std::wstring>> merged;
    std::unordered_set<std::wstring> seen;
    for (const auto& c : candidates_.items()) {
        merged.emplace_back(c.spec, c.source);
        seen.insert(CandidateDedupeKey(c.spec));
    }
    const size_t oldCount = merged.size();
    bool gotNew = false;
    size_t firstNewIndex = 0;
    size_t added = 0;
    size_t duplicate = 0;
    size_t invalid = 0;
    for (const importer::ImportedItem& item : r.items) {
        const std::wstring clean = util::Trim(item.spec);
        const memory::ParsedAddress parsed = memory::ParseAddressSpec(clean);
        if (parsed.kind == memory::AddressKind::Invalid) {
            ++invalid;
            if (invalid <= 5) log(L"CT 粘贴警告: 第 " + std::to_wstring(item.line) + L" 行语法无效: " + parsed.error);
            continue;
        }
        const std::wstring key = CandidateDedupeKey(clean);
        if (seen.find(key) != seen.end()) {
            ++duplicate;
            continue;
        }
        seen.insert(key);
        if (!gotNew) {
            firstNewIndex = merged.size();
            gotNew = true;
        }
        merged.emplace_back(clean, L"CT 粘贴");
        ++added;
    }
    if (added == 0) {
        error = L"没有新增候选矩阵（有效地址 " + std::to_wstring(r.items.size() - invalid) + L" 个，重复 " +
                std::to_wstring(duplicate) + L" 个，语法无效 " + std::to_wstring(invalid) + L" 个）";
        log(L"CT 粘贴导入未新增候选: " + error);
        return false;
    }

    const size_t active = gotNew ? firstNewIndex : oldCount;
    candidates_.reset(merged, active); // 列表变更会解除锁定
    resolveAllCandidates();
    forceRender_ = true;
    syncConfigCandidates();
    configDirty_ = true;
    saveConfig();

    summary = L"CT 粘贴导入完成: 新增 " + std::to_wstring(added) + L" 个，重复跳过 " + std::to_wstring(duplicate) +
              L" 个，语法无效 " + std::to_wstring(invalid) + L" 个；当前共 " + std::to_wstring(candidates_.count()) +
              L" 个候选，" + std::to_wstring(candidates_.groupCount()) + L" 组；当前为第 " +
              std::to_wstring(candidates_.activeGroup() + 1) + L" 组第 " +
              std::to_wstring(candidates_.activeInGroup() + 1) + L" 个";
    log(summary);
    notifyCandidates();
    notifyActive();
    if (overlayVisible_) tick();
    notifyState();
    return true;
}

bool AppController::addCandidate(const std::wstring& spec, std::wstring& error) {
    const std::wstring clean = util::Trim(spec);
    const memory::ParsedAddress parsed = memory::ParseAddressSpec(clean);
    if (parsed.kind == memory::AddressKind::Invalid) {
        error = parsed.error;
        log(L"添加候选失败: " + error);
        return false;
    }
    const std::wstring key = CandidateDedupeKey(clean);
    for (const auto& c : candidates_.items()) {
        if (CandidateDedupeKey(c.spec) == key) {
            error = L"候选列表已存在相同地址: " + clean;
            log(L"添加候选失败: " + error);
            return false;
        }
    }

    std::vector<std::pair<std::wstring, std::wstring>> items;
    items.reserve(candidates_.count() + 1);
    for (const auto& c : candidates_.items()) items.emplace_back(c.spec, c.source);
    items.emplace_back(clean, L"手动添加");
    const size_t newIndex = items.size() - 1;
    candidates_.reset(items, newIndex); // 新增后直接选中新项（列表变更会解除锁定）
    resolveAllCandidates();
    forceRender_ = true;
    syncConfigCandidates();
    configDirty_ = true;
    saveConfig();

    std::wstring status = L"待解析";
    const auto& itemsNow = candidates_.items();
    if (newIndex < itemsNow.size() && itemsNow[newIndex].resolvedOk) {
        status = L"解析为 " + util::Hex(itemsNow[newIndex].resolved);
    }
    log(L"已添加候选 #" + std::to_wstring(newIndex + 1) + L": " + clean + L"（" + status + L"）");
    notifyCandidates();
    notifyActive();
    if (overlayVisible_) tick();
    notifyState();
    return true;
}

void AppController::clearCandidates() {
    if (candidates_.count() == 0) return;
    candidates_.clear();
    forceRender_ = true;
    syncConfigCandidates();
    configDirty_ = true;
    saveConfig();
    log(L"已清空候选矩阵");
    if (overlayVisible_) tick();
    notifyCandidates();
    notifyState();
}

bool AppController::jumpToCandidate(size_t index, std::wstring& error) {
    if (index >= candidates_.count()) {
        error = L"候选索引无效";
        return false;
    }
    if (candidates_.locked()) {
        error = L"当前矩阵已锁定，请先按 " + config_.hotkeys.toggleLock + L" 解锁";
        return false;
    }
    if (!candidates_.jumpTo(index)) return true; // 已经是当前项
    syncConfigCandidates();
    configDirty_ = true;
    forceRender_ = true;
    notifyActive();
    if (overlayVisible_) tick();
    notifyState();
    return true;
}

std::wstring AppController::connectionText() const {
    std::wstring s;
    if (!memory_.isAttached()) {
        s = L"连接: 未附加";
    } else {
        s = L"连接: 已附加 " + memory_.processName() + L"（PID " + std::to_wstring(memory_.pid()) + L"，目标 " +
            TargetBitnessLabel(memory_) + L"） | 目标窗口: " +
            ((targetHwnd_ != nullptr && IsWindow(targetHwnd_))
                 ? util::Hex(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targetHwnd_)))
                 : std::wstring(L"未定位"));
    }
    s += L" | 覆盖层: " + std::wstring(overlayVisible_ ? L"显示中" : L"未显示");
    s += L" | 当前矩阵: " + std::wstring(candidates_.locked() ? L"已锁定" : L"未锁定");
    return s;
}

std::wstring AppController::attachProcessText() const {
    if (!memory_.isAttached()) return L"未附加";
    return memory_.processName() + L" (PID " + std::to_wstring(memory_.pid()) + L", " + TargetBitnessShort(memory_) +
           L")";
}

std::wstring AppController::candidateSummary() const {
    if (!candidates_.hasCurrent()) {
        return L"当前候选: 无（点击“导入文件...”导入 .ct/.txt/.csv，或在右侧输入地址后点“添加”）";
    }
    const CandidateManager::Candidate& c = *candidates_.current();
    std::wstring s = L"当前 #" + std::to_wstring(candidates_.activeIndex() + 1) + L"/" +
                     std::to_wstring(candidates_.count()) + L" | 组 " +
                     std::to_wstring(candidates_.activeGroup() + 1) + L"/" +
                     std::to_wstring(std::max<size_t>(1, candidates_.groupCount())) + L" | 原始: " + c.spec +
                     L" | ";
    if (c.resolvedOk) s += L"解析: " + util::Hex(c.resolved);
    else s += c.status;
    s += candidates_.locked() ? L" | 已锁定（F8 解锁）" : L" | 未锁定";
    return s;
}

void AppController::onUiClosing() {
    overlayVisible_ = false;
    if (overlay_.hwnd() != nullptr) overlay_.hideWindow();
    std::wstring ignored;
    hotkeys_.setListening(false, ignored);
    hotkeys_.configure(hotkeyBindings_, nullptr, nullptr);
    ui_ = nullptr;
    hwnd_ = nullptr;
}

void AppController::shutdown() {
    if (shutdownDone_) return;
    onUiClosing();

    if (memory_.isAttached()) memory_.detach(L"AppController::shutdown");
    overlay_.destroy();
    plugins_.unloadAll(); // 卸载顺序: shutdown() → MtDestroyValidator → FreeLibrary

    // 启动时配置解析失败并回退默认值，且用户未做任何修改：不覆盖原文件，保留用户手工内容。
    if (startupUsedFallback_ && !configDirty_) {
        syncConfigCandidates();
        shutdownDone_ = true;
        return;
    }
    syncConfigCandidates();
    std::wstring err;
    if (!mtcfg::Save(configPath_, config_, err)) {
        pendingLogs_.push_back(util::FormatTimestamp() + L"保存配置失败: " + err);
    }
    shutdownDone_ = true;
}

void AppController::log(const std::wstring& message) {
    // 所有既有业务日志同时进入第 1 层 full 日志（内存环 + 异步落盘），UI 日志面板保持原样式。
    logging::Logger::instance().log(logging::Level::Info, L"APP", message);
    const std::wstring line = util::FormatTimestamp() + message;
    if (ui_ != nullptr) ui_->uiNotifyLog(line);
    else pendingLogs_.push_back(line);
}

void AppController::logConfigEvent(const wchar_t* action, const std::wstring& path, bool ok, DWORD lastErr,
                                   const std::wstring& note) {
    logging::Logger::instance().log(ok ? logging::Level::Info : logging::Level::Error, L"CFG",
                                    std::wstring(action) + L": path=" + path + L" ok=" +
                                        std::wstring(ok ? L"1" : L"0") + L" lastErr=" + std::to_wstring(lastErr) +
                                        (note.empty() ? L"" : L" note=" + note));
}

// 规则归因 + 错误快照 + 安全自动修复的统一入口。
//   * 归因/建议写入 UI 日志与 full 日志（人话结论 + 依据）；
//   * 自动修复只通过 ErrorAnalyzer 分发的三个安全回调执行（配置目录/配置修复/提权重启），
//     不触碰目标进程内存/注入/矩阵；
//   * 错误快照内含：错误原文 + 关联事件 ID + 归因/依据/建议 + 判定时刻证据 + [T-1000ms, T] 日志切片；
//   * 同一错误持续存在时 Logger 按 errorKey 去重，只抓一次快照；恢复后（markErrorRecovered）可再抓。
bool AppController::reportErrorAndAnalyze(const std::wstring& errorText, const std::wstring& errorKey,
                                          const std::wstring& trigger, const std::wstring& extraEvidence,
                                          bool allowAutoFix, const std::wstring& autoFixNoteOverride) {
    logging::Logger& logger = logging::Logger::instance();
    try {
        erroranalyzer::ErrorContext ctx;
        ctx.errorText = errorText;
        ctx.errorKey = errorKey.empty() ? errorText : errorKey;
        ctx.trigger = trigger;
        ctx.configPath = configPath_;
        ctx.hasAlive = memory_.hasAliveEvidence();
        ctx.alive = memory_.lastAliveEvidence();
        ctx.logDir = logger.logDir();
        ctx.extraEvidence = extraEvidence;

        const erroranalyzer::ErrorDiagnosis diag = erroranalyzer::analyze(ctx);

        std::wstring autoFixNote = autoFixNoteOverride;
        if (allowAutoFix && diag.autoFixable()) {
            erroranalyzer::AutoFixHooks hooks;
            hooks.ensureConfigFile = [this](std::wstring& e) { return autoFixEnsureConfigFile(e); };
            hooks.repairConfigBackup = [this](std::wstring& e) { return autoFixRepairConfigBackup(e); };
            hooks.relaunchAsAdmin = [this](std::wstring& e) { return autoFixRelaunchAsAdmin(e); };
            const erroranalyzer::AutoFixOutcome fix = erroranalyzer::dispatchAutoFix(diag.autoFix, hooks);
            if (fix.attempted) {
                autoFixNote = fix.message;
                logger.log(fix.success ? logging::Level::Info : logging::Level::Warn, L"FIX",
                           L"自动修复[" + diag.ruleId + L"]: " + fix.message);
                log(L"[自动修复] " + fix.message);
            }
        }

        // 归因结论 + 依据 + 建议（未知错误时这里就是“未知错误（暂无匹配规则）”+ 证据提示，不编造）。
        std::wstring analysisLine = L"[错误分析] 归因: " + diag.title;
        if (!diag.evidenceBasis.empty()) analysisLine += L"（依据: " + diag.evidenceBasis + L"）";
        analysisLine += L"；建议: " + diag.suggestion;
        log(analysisLine);

        // 判定时刻原始证据块
        std::wstring evidence;
        evidence += L"aliveEvidence: ";
        evidence += ctx.hasAlive ? logging::DescribeAliveEvidence(ctx.alive)
                                 : std::wstring(L"（无：该错误发生前尚无 isProcessAlive 记录）");
        evidence += L"\nconfigPath: " + configPath_;
        evidence += L"\nlogDir: " + logger.logDir();
        evidence += L"\ntrigger: " + (trigger.empty() ? std::wstring(L"(未提供)") : trigger);
        if (!extraEvidence.empty()) evidence += L"\n" + extraEvidence;

        logging::ErrorSnapshotRequest req;
        req.errorKey = ctx.errorKey;
        req.errorText = errorText;
        req.trigger = trigger;
        req.diagnosisTitle = diag.title;
        req.diagnosisEvidence = diag.evidenceBasis;
        req.suggestion = diag.suggestion;
        req.autoFixNote = autoFixNote;
        req.extraEvidence = evidence;

        std::wstring snapPath;
        const bool created = logger.recordErrorSnapshot(req, &snapPath);
        if (created) {
            logger.log(logging::Level::Warn, L"LOG", L"错误快照已生成: " + snapPath + L" | 错误: " + errorText);
        }
        return created;
    } catch (...) {
        return false;
    }
}

// ---- 安全自动修复动作（只针对工具自身配置/权限/目录） -----------------------------------------

bool AppController::autoFixEnsureConfigFile(std::wstring& error) {
    // 配置目录/文件不存在：递归创建目录并重试保存当前配置（不存在时即生成默认配置）。
    const std::wstring dir = util::DirectoryOf(configPath_);
    std::wstring dirErr;
    if (!dir.empty() && !util::EnsureDirectory(dir, dirErr)) {
        error = dirErr;
        logConfigEvent(L"自动修复(创建配置目录) 失败", configPath_, false, GetLastError(), dirErr);
        return false;
    }
    std::wstring saveErr;
    SetLastError(ERROR_SUCCESS);
    if (!mtcfg::Save(configPath_, config_, saveErr)) {
        const DWORD lastErr = GetLastError();
        error = saveErr;
        logConfigEvent(L"自动修复(重试保存配置) 失败", configPath_, false, lastErr, saveErr);
        return false;
    }
    configDirty_ = false;
    if (!lastConfigErrorKey_.empty()) {
        logging::Logger::instance().markErrorRecovered(lastConfigErrorKey_);
        lastConfigErrorKey_.clear();
    }
    error = L"已确保配置目录存在并重新写入配置: " + configPath_;
    logConfigEvent(L"自动修复(重写配置)", configPath_, true, 0, error);
    return true;
}

bool AppController::autoFixRepairConfigBackup(std::wstring& error) {
    // 配置格式错误：备份 config.bak + 逐字段容错写回修正版（候选列表以 CandidateManager 为准保留）。
    mtcfg::Config repaired;
    std::wstring backupPath;
    std::wstring repairErr;
    std::vector<std::wstring> warnings;
    bool hadBackup = false;
    if (!mtcfg::RepairConfigFile(configPath_, repaired, backupPath, warnings, repairErr, hadBackup)) {
        error = repairErr;
        logConfigEvent(L"自动修复(配置备份修复) 失败", configPath_, false, GetLastError(), repairErr);
        return false;
    }
    repaired.candidates.addresses = candidates_.specs();
    repaired.candidates.activeIndex = candidates_.hasCurrent() ? static_cast<int>(candidates_.activeIndex()) : 0;
    config_ = std::move(repaired);
    configDirty_ = false;
    if (memory_.isAttached()) resolveAllCandidates();
    notifyConfig();
    notifyCandidates();
    notifyState();
    error = L"已备份原配置为 " + backupPath + L" 并写回修正版";
    if (!warnings.empty()) {
        error += L"（" + warnings.front() + (warnings.size() > 1 ? L" 等" : L"") + L"）";
    }
    logConfigEvent(L"自动修复(配置备份修复)", configPath_, true, 0, error);
    return true;
}

bool AppController::autoFixRelaunchAsAdmin(std::wstring& error) {
    // 权限不足：弹框询问后 runas 重启（复用 Privilege::RelaunchElevated，带 --config 保持同一配置）。
    if (privileges::IsProcessElevated()) {
        error = L"当前已是管理员权限，无需提权重启";
        return false;
    }
    if (relaunchPrompted_) {
        error = L"本次会话已询问过提权重启，不再重复弹框";
        return false;
    }
    relaunchPrompted_ = true;
    if (hwnd_ == nullptr) {
        error = L"缺少主窗口句柄，无法询问是否提权重启";
        return false;
    }
    const std::wstring prompt =
        L"检测到权限不足（目标进程拒绝访问或查询失败）。\n\n是否以管理员身份重新启动 MatrixTool-byZXY？\n\n"
        L"选择“是”：以管理员身份启动新实例（沿用当前配置文件），当前实例随后退出。\n"
        L"选择“否”：继续以当前权限运行。";
    if (MessageBoxW(hwnd_, prompt.c_str(), L"权限不足 - 自动修复", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON1) != IDYES) {
        error = L"用户取消了提权重启";
        return false;
    }
    std::wstring relaunchErr;
    if (!privileges::RelaunchElevated(configPath_, relaunchErr)) {
        error = L"提权重启失败: " + relaunchErr;
        return false;
    }
    relaunchScheduled_ = true;
    error = L"已以管理员身份重新启动（新实例接管），当前实例即将退出";
    logging::Logger::instance().log(logging::Level::Info, L"FIX", L"自动修复[提权重启]: " + error);
    if (hwnd_ != nullptr) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    return true;
}

void AppController::notifyState() {
    if (ui_ != nullptr) ui_->uiNotifyState();
}

void AppController::notifyCandidates() {
    if (ui_ != nullptr) ui_->uiNotifyCandidatesChanged();
}

void AppController::notifyActive() {
    if (ui_ != nullptr) ui_->uiNotifyActiveCandidate();
}

void AppController::notifyConfig() {
    if (ui_ != nullptr) ui_->uiNotifyConfigLoaded();
}
