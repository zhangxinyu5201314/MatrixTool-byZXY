// 候选矩阵地址批量导入：.ct（Cheat Engine XML）、.txt（每行一个地址）、.csv（地址列）。
// 仅做文件解析与语法校验；模块地址的实际解析由 AppController 在附加进程后完成。
#pragma once

#include <string>
#include <vector>

namespace importer {

struct ImportOptions {
    bool ctPreferRealAddress = true; // true: 优先 LastState.RealAddress；false: 优先 <Address>
    int csvAddressColumn = 0;        // 0-based；表头含 address/地址 等列名时自动覆盖
};

struct ImportedItem {
    std::wstring spec;
    int line = 0; // 1-based 行号（CT 为 CheatEntry 起始行）
};

struct ImportResult {
    bool ok = false;
    std::wstring error;
    std::vector<ImportedItem> items;
    std::vector<std::wstring> warnings;
};

// 按扩展名分派。UTF-16 LE/BE（带 BOM）、UTF-8（带/不带 BOM）、ANSI 均可读取。
ImportResult ImportAddressFile(const std::wstring& path, const ImportOptions& options);

// 直接从“CT 表文本（XML）”解析地址（供“候选矩阵 → 粘贴”使用；不做文本/CSV 识别，
// 不是有效 CT XML 时明确报错）。preferRealAddress 语义同 ImportOptions::ctPreferRealAddress。
ImportResult ImportCtText(const std::wstring& text, bool preferRealAddress);

} // namespace importer
