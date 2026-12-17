// 预留：按模块内存特征扫描候选矩阵地址（scan_module）。
// 需求明确本轮不做内置内存扫描，因此这里只定义接口与一个始终失败的占位实现；
// 主程序不调用它，也不包含任何特征码/扫描逻辑。
#pragma once

#include "mem/MemoryReader.h"

#include <cstdint>
#include <string>
#include <vector>

namespace memory {

class IModuleScanner {
public:
    virtual ~IModuleScanner() = default;
    // 在 moduleName 的模块内存中扫描矩阵候选地址，结果写入 outAddresses。
    // 成功返回 true；未实现或失败返回 false 并写 error。
    virtual bool scanModule(const MemoryReader& memory, const std::wstring& moduleName,
                            std::vector<uint64_t>& outAddresses, std::wstring& error) = 0;
};

// 本轮占位实现：必定返回 false，error = "尚未实现"。
class PlaceholderModuleScanner final : public IModuleScanner {
public:
    bool scanModule(const MemoryReader& memory, const std::wstring& moduleName,
                    std::vector<uint64_t>& outAddresses, std::wstring& error) override;
};

} // namespace memory
