#include "common/ErrorAnalyzer.h"

#include "common/StringUtil.h"

#include <exception>
#include <utility>

namespace erroranalyzer {

namespace {

bool ContainsAny(const std::wstring& text, const std::vector<std::wstring>& keys) {
    if (keys.empty()) return true;
    for (const std::wstring& k : keys) {
        if (!k.empty() && text.find(k) != std::wstring::npos) return true;
    }
    return false;
}

std::wstring FirstMatchedKeyword(const std::wstring& text, const std::vector<std::wstring>& keys) {
    for (const std::wstring& k : keys) {
        if (!k.empty() && text.find(k) != std::wstring::npos) return k;
    }
    return std::wstring();
}

// 判定规则要求的存活证据条件是否成立，并把“依据”写进 basis（让用户能验证结论，而不是只看到结论）。
bool MatchAliveCondition(RuleDef::AliveCond cond, const ErrorContext& ctx, std::wstring& basis) {
    const logging::AliveEvidence& ev = ctx.alive;
    switch (cond) {
        case RuleDef::AliveCond::Any:
            return true;
        case RuleDef::AliveCond::NoEvidence:
            if (ctx.hasAlive) return false;
            basis = L"未采集到 isProcessAlive 证据（判死路径未经过 isProcessAlive 埋点，或证据已被清理）";
            return true;
        case RuleDef::AliveCond::HandleInvalid: {
            if (!ctx.hasAlive) return false;
            if (ev.handleValid && ev.handleValue != 0) return false;
            basis = L"handle=" + util::Hex(ev.handleValue) + L"（空/无效）、handleValid=" +
                    std::wstring(ev.handleValid ? L"1" : L"0") + L"、pid=" + std::to_wstring(ev.pid) +
                    L"；isProcessAlive 未调用 GetExitCodeProcess 即因句柄为空判死";
            return true;
        }
        case RuleDef::AliveCond::ApiFailedAccessDenied: {
            if (!ctx.hasAlive) return false;
            if (!(ev.handleValid && ev.apiCalled && !ev.ok && ev.lastError == ERROR_ACCESS_DENIED)) return false;
            basis = L"handle=" + util::Hex(ev.handleValue) + L" 非空且有效，但 GetExitCodeProcess 返回 ok=0、lastErr=" +
                    std::to_wstring(ev.lastError) + L"（ERROR_ACCESS_DENIED 拒绝访问）；判定结果 verdict=dead";
            return true;
        }
        case RuleDef::AliveCond::ApiFailedOther: {
            if (!ctx.hasAlive) return false;
            if (!(ev.handleValid && ev.apiCalled && !ev.ok && ev.lastError != ERROR_ACCESS_DENIED)) return false;
            basis = L"handle=" + util::Hex(ev.handleValue) + L" 非空且有效，但 GetExitCodeProcess 返回 ok=0、lastErr=" +
                    std::to_wstring(ev.lastError) + L"（" + util::FormatWin32Error(ev.lastError) +
                    L"）；API 调用失败被当成了“已退出”";
            return true;
        }
        case RuleDef::AliveCond::AliveStillActive: {
            if (!ctx.hasAlive) return false;
            if (!(ev.handleValid && ev.ok && ev.exitCode == STILL_ACTIVE)) return false;
            basis = L"handle=" + util::Hex(ev.handleValue) + L" 有效、ok=1、ec=" + std::to_wstring(ev.exitCode) +
                    L"（STILL_ACTIVE=259），API 仍报告进程存活";
            if (ev.alive) basis += L"；isProcessAlive 判定为 alive，判死结论来自上层逻辑（覆盖了正确结果）";
            else basis += L"；但本次 verdict=dead（判定与 API 结果矛盾）";
            return true;
        }
        case RuleDef::AliveCond::ConfirmedExited: {
            if (!ctx.hasAlive) return false;
            if (!(ev.handleValid && ev.ok && ev.exitCode != STILL_ACTIVE)) return false;
            basis = L"handle=" + util::Hex(ev.handleValue) + L" 有效、ok=1、ec=" + std::to_wstring(ev.exitCode) +
                    L"（非 259 STILL_ACTIVE），GetExitCodeProcess 确认进程已退出";
            return true;
        }
    }
    return false;
}

std::vector<RuleDef> BuildRules() {
    std::vector<RuleDef> r;
    auto add = [&r](const wchar_t* id, const wchar_t* name, std::vector<std::wstring> keywordsAny,
                    std::vector<std::wstring> alsoAny, RuleDef::AliveCond cond, AutoFixKind fix, const wchar_t* cause,
                    const wchar_t* suggestion) {
        RuleDef d;
        d.id = id;
        d.name = name;
        d.keywordsAny = std::move(keywordsAny);
        d.alsoAny = std::move(alsoAny);
        d.aliveCond = cond;
        d.autoFix = fix;
        d.cause = cause;
        d.suggestion = suggestion;
        r.push_back(std::move(d));
    };

    // ---- 1) “目标进程已退出”误报：按存活证据区分 ①/②/③ ----
    add(L"target_exit_handle_closed", L"句柄被提前关闭（生命周期 bug）", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::HandleInvalid, AutoFixKind::None,
        L"进程句柄被提前关闭或置空（生命周期 bug）：handle=0，isProcessAlive 直接判死",
        L"检查模块枚举/refreshModules 是否误关进程句柄、是否存在第二处 CloseHandle；对照证据里的 attach/detach/CloseHandle 日志。");

    add(L"target_exit_access_denied", L"查询权限不足被误判为退出", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::ApiFailedAccessDenied, AutoFixKind::RelaunchAsAdmin,
        L"句柄查询权限不足被误判为退出（GetExitCodeProcess 失败，lastErr=5 拒绝访问）",
        L"以管理员身份重启工具后重试；检查 attach 是否降级到 QUERY_LIMITED_INFORMATION；isProcessAlive 应区分“API 失败”与“真退出”。");

    add(L"target_exit_api_failed_other", L"GetExitCodeProcess 失败被当退出", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::ApiFailedOther, AutoFixKind::None,
        L"GetExitCodeProcess 调用失败被当成已退出（API 失败 != 确认退出）",
        L"查看证据中的 lastErr：若为 6（ERROR_INVALID_HANDLE）检查句柄是否被提前关闭；isProcessAlive 应区分“API 失败”与“真退出”。");

    add(L"target_exit_upper_logic", L"上层逻辑覆盖了正确结果", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::AliveStillActive, AutoFixKind::None,
        L"上层逻辑覆盖了正确结果（存活 API 仍返回 STILL_ACTIVE=259，却仍判死）",
        L"检查 tick / 显示覆盖层 的存活判定分支与错误传播，不要把其它标志或过期状态当成 isProcessAlive 结果。");

    add(L"target_exit_confirmed", L"目标进程确实已退出", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::ConfirmedExited, AutoFixKind::None,
        L"目标进程确实已退出（GetExitCodeProcess 成功且退出码不是 STILL_ACTIVE）",
        L"重新选择并附加正在运行的目标进程；这不是误报。");

    add(L"target_exit_no_evidence", L"判死但无存活证据", {L"目标进程已退出"}, {},
        RuleDef::AliveCond::NoEvidence, AutoFixKind::None,
        L"收到“目标进程已退出”错误，但当时没有 isProcessAlive 原始证据",
        L"检查报错分支是否绕过了 isProcessAlive 埋点；查看完整日志中最近的 attach/detach/CloseHandle 记录。");

    // ---- 2) 权限不足（附加/查询被拒）：复用权限规则，弹框询问后 runas 重启 ----
    add(L"attach_access_denied", L"打开目标进程被拒绝（权限不足）", {L"附加失败", L"打开进程", L"拒绝访问", L"错误 5"},
        {L"拒绝访问", L"错误 5"}, RuleDef::AliveCond::Any, AutoFixKind::RelaunchAsAdmin,
        L"打开/查询目标进程被拒绝（权限不足，Win32 错误 5 拒绝访问）",
        L"以管理员身份重启工具后重试；目标进程可能以更高权限或受保护方式运行，可一并检查附加是否降级到 QUERY_LIMITED_INFORMATION。");

    // ---- 3) 配置：目录不存在 / 格式错误 / 其它写入失败 ----
    add(L"config_dir_missing", L"配置目录不存在", {L"保存配置失败", L"config 保存失败", L"无法写入文件", L"无法创建目录", L"无法替换文件"},
        {L"错误 3", L"找不到路径", L"找不到指定的路径", L"无法创建目录"}, RuleDef::AliveCond::Any, AutoFixKind::EnsureConfigFile,
        L"配置目录不存在或不可创建（Win32 错误 3：系统找不到指定的路径）",
        L"保存前递归创建配置目录；自动修复会创建目录并重试保存/生成默认配置。");

    add(L"config_invalid", L"配置文件格式不正确", {L"配置文件解析失败", L"配置文件内容无效", L"JSON 解析失败", L"配置文件格式不正确"},
        {}, RuleDef::AliveCond::Any, AutoFixKind::RepairConfigBackup,
        L"配置文件格式不正确（JSON 解析失败或字段非法）",
        L"备份原文件为 config.bak，逐字段容错：坏字段回退默认值、其余字段保留，并写回修正版。");

    add(L"config_save_failed_other", L"配置写入失败", {L"保存配置失败", L"config 保存失败", L"无法写入文件", L"无法替换文件"},
        {}, RuleDef::AliveCond::Any, AutoFixKind::None,
        L"配置写入失败（不是目录缺失类）",
        L"查看错误原文中的 Win32 错误码（磁盘空间不足/只读/权限），检查配置路径与磁盘状态。");

    add(L"config_read_failed", L"配置读取失败", {L"读取配置文件失败", L"无法打开文件"}, {}, RuleDef::AliveCond::Any,
        AutoFixKind::None,
        L"配置文件读取失败（权限不足 / 文件被占用 / IO 错误）",
        L"检查配置文件路径与权限；若配置文件被其它程序独占，关闭占用后重启工具。");

    // ---- 4) 矩阵读取 / NaN/Inf ----
    add(L"matrix_read_or_nan", L"地址无效或矩阵布局不符", {L"读取矩阵失败", L"解析矩阵失败", L"非有限值", L"NaN", L"Inf", L"矩阵包含"},
        {}, RuleDef::AliveCond::Any, AutoFixKind::None,
        L"地址无效或矩阵布局约定不符（读取失败，或矩阵含 NaN/Inf 等非有限值）",
        L"核对矩阵存储主序 order × 乘法约定 mulSide、地址是否正确；确认候选矩阵地址有效且元素为有限浮点数。");

    // ---- 5) 仅支持 4×4 ----
    add(L"matrix_size_4x4", L"矩阵尺寸超出支持范围", {L"仅支持 4×4", L"仅支持4×4", L"仅支持 4x4", L"仅支持4x4"},
        {}, RuleDef::AliveCond::Any, AutoFixKind::None,
        L"矩阵尺寸配置超出支持范围（当前仅支持 4×4 矩阵）",
        L"确认 matrix.rows 与 matrix.cols 均为 4。");

    // ---- 6) 插件 validate 崩溃（宿主 SEH 捕获后禁用该插件并回退内置） ----
    add(L"plugin_validate_crash", L"插件 validate 发生访问冲突（已回退内置）", {L"插件校验崩溃"}, {},
        RuleDef::AliveCond::Any, AutoFixKind::None,
        L"插件 validate 回调触发结构化异常（访问冲突等），宿主 SEH 已捕获并禁用该插件、回退内置 AntennaValidator",
        L"查看 full.log 中 PLUGIN 来源的崩溃记录与错误快照里的 pluginId/pluginPath；该插件本次会话已禁用，重启后仍会再次尝试加载；请联系插件作者或改用内置/其它插件。");

    return r;
}

} // namespace

const std::vector<RuleDef>& rules() {
    static const std::vector<RuleDef> kRules = BuildRules();
    return kRules;
}

ErrorDiagnosis analyze(const ErrorContext& ctx) {
    ErrorDiagnosis d;
    for (const RuleDef& rule : rules()) {
        if (!ContainsAny(ctx.errorText, rule.keywordsAny)) continue;
        if (!ContainsAny(ctx.errorText, rule.alsoAny)) continue;

        std::wstring basis;
        if (!MatchAliveCondition(rule.aliveCond, ctx, basis)) continue;

        d.known = true;
        d.ruleId = rule.id;
        d.ruleName = rule.name;
        d.title = rule.cause;
        d.suggestion = rule.suggestion;
        d.autoFix = rule.autoFix;

        // 归因必须附上它依据的证据：存活类规则用 MatchAliveCondition 生成的证据文本；
        // 其余规则用命中的错误关键词 + 配置路径（若有）。
        if (!basis.empty()) {
            d.evidenceBasis = basis;
        } else {
            const std::wstring kw = FirstMatchedKeyword(ctx.errorText, rule.keywordsAny);
            d.evidenceBasis = kw.empty() ? std::wstring(L"错误原文匹配规则关键词") : (L"错误原文包含“" + kw + L"”");
            if (!ctx.configPath.empty()) d.evidenceBasis += L"；配置路径: " + ctx.configPath;
        }
        return d;
    }

    // 未知错误：老实输出“未知错误（暂无匹配规则）+ 完整证据提示”，绝不编造原因。
    d.known = false;
    d.ruleId = L"unknown";
    d.ruleName = L"未知错误";
    d.title = L"未知错误（暂无匹配规则）";
    d.evidenceBasis = L"错误原文、判定时刻证据、最近日志切片与关联事件 ID 已随错误快照完整保存";
    d.suggestion = L"详情见本地日志目录 " +
                    (ctx.logDir.empty() ? std::wstring(L"<exe目录>/logs") : ctx.logDir) +
                    L"，可将 errors 快照反馈排查";
    d.autoFix = AutoFixKind::None;
    return d;
}

AutoFixOutcome dispatchAutoFix(AutoFixKind kind, const AutoFixHooks& hooks) {
    AutoFixOutcome out;
    if (kind == AutoFixKind::None) return out;
    out.attempted = true;
    std::wstring err;
    bool ok = false;
    try {
        switch (kind) {
            case AutoFixKind::EnsureConfigFile:
                if (hooks.ensureConfigFile) ok = hooks.ensureConfigFile(err);
                else err = L"未提供 ensureConfigFile 回调";
                break;
            case AutoFixKind::RepairConfigBackup:
                if (hooks.repairConfigBackup) ok = hooks.repairConfigBackup(err);
                else err = L"未提供 repairConfigBackup 回调";
                break;
            case AutoFixKind::RelaunchAsAdmin:
                if (hooks.relaunchAsAdmin) ok = hooks.relaunchAsAdmin(err);
                else err = L"未提供 relaunchAsAdmin 回调";
                break;
            default:
                err = L"未知的自动修复动作";
                break;
        }
    } catch (const std::exception& e) {
        ok = false;
        err = L"自动修复抛出异常: " + util::Utf8ToWide(e.what());
    } catch (...) {
        ok = false;
        err = L"自动修复抛出未知异常";
    }
    out.success = ok;
    out.message = ok ? (err.empty() ? std::wstring(L"已执行自动修复") : err)
                     : (err.empty() ? std::wstring(L"自动修复失败") : (L"自动修复失败: " + err));
    return out;
}

} // namespace erroranalyzer
