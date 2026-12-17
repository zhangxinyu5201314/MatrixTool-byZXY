#include "mem/AddressResolver.h"
#include "common/StringUtil.h"

#include <limits>

namespace memory {

static bool IsQuote(wchar_t c) {
    return c == L'"' || c == L'\'';
}

ParsedAddress ParseAddressSpec(const std::wstring& input) {
    ParsedAddress result;
    const std::wstring s = util::Trim(input);
    if (s.empty()) {
        result.error = L"地址为空";
        return result;
    }
    // 指针解引用/多级偏移不在需求范围内，遇到方括号直接报错，避免把 [x] 当成普通地址。
    if (s.find_first_of(L"[]") != std::wstring::npos) {
        result.error = L"不支持指针解引用语法（[...]）：" + s;
        return result;
    }
    if (s[0] == L'-') {
        result.error = L"地址不能为负数：" + s;
        return result;
    }

    const size_t plus = s.find(L'+');
    if (plus != std::wstring::npos) {
        if (s.find(L'+', plus + 1) != std::wstring::npos) {
            result.error = L"仅支持一次“模块名+偏移”形式：" + s;
            return result;
        }
        std::wstring moduleName = util::Trim(s.substr(0, plus));
        const std::wstring offsetText = util::Trim(s.substr(plus + 1));
        if (moduleName.size() >= 2 && IsQuote(moduleName.front()) && moduleName.back() == moduleName.front()) {
            moduleName = util::Trim(moduleName.substr(1, moduleName.size() - 2));
        }
        if (moduleName.empty()) {
            result.error = L"“模块名+偏移”缺少模块名：" + s;
            return result;
        }
        if (offsetText.empty()) {
            result.error = L"“模块名+偏移”缺少偏移：" + s;
            return result;
        }
        uint64_t offset = 0;
        if (!util::ParseUInt64Hex(offsetText, offset)) {
            result.error = L"模块偏移不是有效的十六进制数：" + offsetText;
            return result;
        }
        result.kind = AddressKind::ModuleOffset;
        result.moduleName = moduleName;
        result.moduleOffset = offset;
        return result;
    }

    uint64_t absolute = 0;
    if (!util::ParseUInt64Hex(s, absolute)) {
        result.error = L"不是有效的十六进制地址或“模块名+偏移”：" + s;
        return result;
    }
    result.kind = AddressKind::Absolute;
    result.absolute = absolute;
    return result;
}

bool ResolveParsedAddress(const ParsedAddress& parsed, const MemoryReader& memory,
                          const ModuleInfo* selectedModule, uint64_t& out, std::wstring& error) {
    out = 0;
    if (parsed.kind == AddressKind::Absolute) {
        out = parsed.absolute;
        return true;
    }
    if (parsed.kind != AddressKind::ModuleOffset) {
        error = parsed.error.empty() ? L"地址格式无效" : parsed.error;
        return false;
    }
    if (!memory.isAttached()) {
        error = L"尚未附加目标进程，无法解析模块地址";
        return false;
    }

    // 基址选择：优先使用主窗口当前所选模块（进程选择器 / 模块下拉框），
    // 地址文本中的模块名只作标签（见头文件 NOTE）。
    ModuleInfo module;
    if (selectedModule != nullptr && selectedModule->base != 0) {
        module = *selectedModule;
    } else if (!memory.findModule(parsed.moduleName, module, error)) {
        return false;
    }

    if (parsed.moduleOffset > std::numeric_limits<uint64_t>::max() - module.base) {
        error = L"模块基址 + 偏移发生 64 位溢出（模块 " + module.name + L"）";
        return false;
    }
    out = module.base + parsed.moduleOffset;
    return true;
}

bool ResolveAddressSpec(const std::wstring& spec, const MemoryReader& memory,
                        const ModuleInfo* selectedModule, uint64_t& out, std::wstring& error) {
    const ParsedAddress parsed = ParseAddressSpec(spec);
    if (parsed.kind == AddressKind::Invalid) {
        error = parsed.error;
        return false;
    }
    return ResolveParsedAddress(parsed, memory, selectedModule, out, error);
}

} // namespace memory
