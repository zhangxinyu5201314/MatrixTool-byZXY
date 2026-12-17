// 地址字符串解析与解析：
//   * 纯十六进制绝对地址：1D100119400、0x7FF6A1B2C3D4
//   * 模块名 + 偏移：game.exe+1A2B3C、game.exe + 0x1A2B3C、"game.exe"+1A2B3C
// 不支持多级指针（[addr]+off 等），解析时会给出明确错误而不是猜测。
//
// 模块基址来源（IMPORTANT，进程选择器引入后的约定）：
//   * 解析 ModuleOffset 时，若传入 selectedModule（主窗口“模块”下拉框当前所选模块），
//     则一律以 selectedModule->base 为基准，地址文本里的模块名只作为标签保留、不参与寻址。
//     这样“矩阵在某个 DLL 里”时，只需在下拉框切到该 DLL，不必改导入文件。
//   * selectedModule 为空（未附加/未选模块）时退回旧行为：按地址文本里的模块名在已附加
//     模块表中查找。
//   * NOTE：同一会话中若有“模块+偏移”地址分别属于不同模块（例如实体在 EXE、矩阵在 DLL），
//     它们会共用所选模块基址；此时请把其中一个改用绝对地址，或切换模块后分批验证。
//     TODO：未来可加开关“忽略地址中的模块名 / 严格按地址中的模块名解析”。
#pragma once

#include "mem/MemoryReader.h"

#include <cstdint>
#include <string>
#include <vector>

namespace memory {

enum class AddressKind { Absolute, ModuleOffset, Invalid };

struct ParsedAddress {
    AddressKind kind = AddressKind::Invalid;
    uint64_t absolute = 0;
    std::wstring moduleName;
    uint64_t moduleOffset = 0;
    std::wstring error;
};

// 纯语法解析，不访问目标进程。
ParsedAddress ParseAddressSpec(const std::wstring& input);

// 用已附加的 MemoryReader 解析地址；不自行打开进程或枚举模块。
// selectedModule != nullptr：ModuleOffset 一律用它的基址（忽略表达式中的模块名）。
// selectedModule == nullptr：ModuleOffset 按表达式里的模块名查找。
bool ResolveParsedAddress(const ParsedAddress& parsed, const MemoryReader& memory,
                          const ModuleInfo* selectedModule, uint64_t& out, std::wstring& error);
bool ResolveAddressSpec(const std::wstring& spec, const MemoryReader& memory,
                        const ModuleInfo* selectedModule, uint64_t& out, std::wstring& error);

} // namespace memory
