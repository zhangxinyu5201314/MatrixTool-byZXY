#include "mem/ModuleScanner.h"

namespace memory {

bool PlaceholderModuleScanner::scanModule(const MemoryReader& memory, const std::wstring& moduleName,
                                          std::vector<uint64_t>& outAddresses, std::wstring& error) {
    (void)memory;
    outAddresses.clear();
    error = L"scan_module 为预留接口，本轮未实现（模块: " + moduleName + L"）";
    return false;
}

} // namespace memory
