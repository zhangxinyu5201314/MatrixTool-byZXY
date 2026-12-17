// 规则归因引擎（不是 AI 推理）：按“错误文本 + 上下文证据”匹配数据表化的规则，
// 输出可验证的归因结论与建议；未命中任何规则时老实输出“未知错误（暂无匹配规则）”并附完整证据，
// 绝不编造原因。
//
// 自动修复的安全边界（IMPORTANT）：
//   * 只允许针对“工具自身”的配置/权限/目录做自动修复：
//       EnsureConfigFile   ：配置目录/文件不存在 → 创建目录并生成默认配置/重试保存
//       RepairConfigBackup ：配置格式错误 → 原文件备份为 config.bak，逐字段容错后写回修正版
//       RelaunchAsAdmin    ：权限不足（拒绝访问）→ 弹框询问后 runas 重启（带 --config）
//   * 绝不做：写目标进程内存、注入、改矩阵/地址、任何影响扫描/游戏结果的行为。本模块只做“分发”，
//     具体动作由 AppController 注入的回调（复用现有 LoadOrCreate / Save / RelaunchElevated）执行。
#pragma once

#include "common/Logger.h"

#include <functional>
#include <string>
#include <vector>

namespace erroranalyzer {

enum class AutoFixKind {
    None = 0,
    EnsureConfigFile,    // 配置目录/文件不存在：创建目录 + 生成默认配置/重试保存
    RepairConfigBackup,  // 配置 JSON/字段错误：备份 config.bak + 写回修正版
    RelaunchAsAdmin,     // 权限不足：询问后以管理员重启
};

// 规则表的存活证据条件（互斥，按证据判定；"任何" 表示不要求存活证据）。
struct RuleDef {
    enum class AliveCond {
        Any = 0,
        HandleInvalid,          // handle 为空/无效 → ② 句柄被提前关闭
        ApiFailedAccessDenied,  // handle 有效但 ok=0 且 lastErr=5 → ① 权限不足被误判
        ApiFailedOther,         // handle 有效但 ok=0 且 lastErr!=5 → ① 其它 API 失败被误判
        AliveStillActive,       // handle 有效、ok=1、ec=259 却仍判死 → ③ 上层覆盖正确结果
        ConfirmedExited,        // handle 有效、ok=1、ec!=259 → 真退出
        NoEvidence,             // 错误发生在“目标进程已退出”，但没有 isProcessAlive 证据
    };
    std::wstring id;
    std::wstring name;
    std::vector<std::wstring> keywordsAny; // 错误原文需包含任一关键词（空=不限）
    std::vector<std::wstring> alsoAny;     // 还需包含任一关键词（空=不限）
    AliveCond aliveCond = AliveCond::Any;
    AutoFixKind autoFix = AutoFixKind::None;
    std::wstring cause;      // 归因（人话结论）
    std::wstring suggestion; // 解决建议
};

struct ErrorContext {
    std::wstring errorText;      // 错误原文
    std::wstring errorKey;       // 去重键（可空）
    std::wstring trigger;        // 触发位置（函数/分支）
    std::wstring configPath;     // 配置路径（证据用）
    bool hasAlive = false;       // 是否有 isProcessAlive 原始证据
    logging::AliveEvidence alive;
    std::wstring extraEvidence;  // 额外 key=value 证据
    std::wstring logDir;         // 日志目录（未知错误提示用）
};

struct ErrorDiagnosis {
    bool known = false;          // 是否命中规则
    std::wstring ruleId;
    std::wstring ruleName;
    std::wstring title;          // 归因结论
    std::wstring evidenceBasis;  // 结论所依据的证据（必须非空）
    std::wstring suggestion;     // 解决建议
    AutoFixKind autoFix = AutoFixKind::None;
    bool autoFixable() const { return autoFix != AutoFixKind::None; }
};

// 规则表（数据结构；新增规则只需往 rules() 里加一条，不要散落 if-else）。
const std::vector<RuleDef>& rules();

// 归因：按顺序匹配第一条命中的规则；未命中返回 known=false 的“未知错误（暂无匹配规则）”结论，
// 并附带完整上下文提示（绝不编造原因）。
ErrorDiagnosis analyze(const ErrorContext& ctx);

// ---- 自动修复分发（具体动作由 AppController 注入的回调完成） ----
struct AutoFixHooks {
    // 创建配置目录；若配置文件不存在则用当前/默认配置生成；可同时重试保存。成功返回 true。
    std::function<bool(std::wstring& error)> ensureConfigFile;
    // 备份原配置为 config.bak 并写回修正版。成功返回 true（error 里可写修复说明）。
    std::function<bool(std::wstring& error)> repairConfigBackup;
    // 弹框询问并以管理员重启；成功返回 true（调用方安排当前实例退出）。
    std::function<bool(std::wstring& error)> relaunchAsAdmin;
};

struct AutoFixOutcome {
    bool attempted = false;
    bool success = false;
    std::wstring message;
};

// 分发自动修复：kind==None 时直接返回未尝试；回调内部异常会被捕获成失败，不向上抛。
AutoFixOutcome dispatchAutoFix(AutoFixKind kind, const AutoFixHooks& hooks);

} // namespace erroranalyzer
