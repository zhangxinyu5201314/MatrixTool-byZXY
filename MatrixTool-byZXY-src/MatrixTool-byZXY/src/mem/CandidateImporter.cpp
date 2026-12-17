#include "mem/CandidateImporter.h"
#include "common/FileUtil.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"

#include <algorithm>
#include <cwctype>

namespace importer {

namespace {

constexpr size_t kMaxWarnings = 100;

void AddWarning(ImportResult& r, const std::wstring& w) {
    if (r.warnings.size() < kMaxWarnings) r.warnings.push_back(w);
}

// -----------------------------------------------------------------------------
//  文本解码：UTF-16 BOM / UTF-8 BOM / 严格 UTF-8 / 系统 ANSI 回退
//  NOTE：不做 XML encoding="..." 声明解析，也不猜无 BOM 的 UTF-16（按 UTF-8/ANSI 处理）。
// -----------------------------------------------------------------------------
bool DecodeText(const std::vector<uint8_t>& data, std::wstring& out, std::wstring& error) {
    out.clear();
    if (data.size() >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        if ((data.size() - 2) % 2 != 0) {
            error = L"UTF-16 LE 文件字节数为奇数，文件可能已损坏";
            return false;
        }
        out.reserve((data.size() - 2) / 2);
        for (size_t i = 2; i + 1 < data.size(); i += 2) {
            wchar_t c = static_cast<wchar_t>(data[i] | (static_cast<uint16_t>(data[i + 1]) << 8));
            out.push_back(c == L'\0' ? L' ' : c);
        }
        return true;
    }
    if (data.size() >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
        if ((data.size() - 2) % 2 != 0) {
            error = L"UTF-16 BE 文件字节数为奇数，文件可能已损坏";
            return false;
        }
        out.reserve((data.size() - 2) / 2);
        for (size_t i = 2; i + 1 < data.size(); i += 2) {
            wchar_t c = static_cast<wchar_t>((static_cast<uint16_t>(data[i]) << 8) | data[i + 1]);
            out.push_back(c == L'\0' ? L' ' : c);
        }
        return true;
    }

    size_t offset = 0;
    if (data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) offset = 3;
    const size_t len = data.size() - offset;
    if (len == 0) return true;

    std::string bytes(reinterpret_cast<const char*>(data.data() + offset), len);
    bool utf8Ok = false;
    std::wstring wide = util::Utf8ToWide(bytes, &utf8Ok);
    if (utf8Ok) {
        out = std::move(wide);
        return true;
    }
    if (offset == 3) {
        error = L"文件带 UTF-8 BOM，但内容不是有效的 UTF-8";
        return false;
    }
    // 回退：按系统 ANSI 代码页解码（例如老工具导出的 GBK 文本）。
    const int need = MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (need <= 0) {
        error = L"无法解码文本文件（既不是 UTF-8，也不是有效的系统 ANSI 文本）";
        return false;
    }
    out.resize(static_cast<size_t>(need));
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], need);
    for (wchar_t& c : out) {
        if (c == L'\0') c = L' ';
    }
    return true;
}

std::wstring XmlUnescape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'&') {
            out.push_back(s[i]);
            continue;
        }
        const size_t semi = s.find(L';', i + 1);
        if (semi == std::wstring::npos || semi - i > 12) {
            out.push_back(L'&');
            continue;
        }
        const std::wstring ent = s.substr(i + 1, semi - i - 1);
        if (ent == L"amp") { out.push_back(L'&'); i = semi; }
        else if (ent == L"lt") { out.push_back(L'<'); i = semi; }
        else if (ent == L"gt") { out.push_back(L'>'); i = semi; }
        else if (ent == L"quot") { out.push_back(L'"'); i = semi; }
        else if (ent == L"apos") { out.push_back(L'\''); i = semi; }
        else if (ent.size() >= 2 && ent[0] == L'#') {
            bool hex = (ent[1] == L'x' || ent[1] == L'X');
            uint64_t cp = 0;
            bool ok = true;
            const std::wstring digits = ent.substr(hex ? 2 : 1);
            if (digits.empty()) ok = false;
            for (wchar_t c : digits) {
                int d = -1;
                if (c >= L'0' && c <= L'9') d = c - L'0';
                else if (hex && c >= L'a' && c <= L'f') d = c - L'a' + 10;
                else if (hex && c >= L'A' && c <= L'F') d = c - L'A' + 10;
                if (d < 0) { ok = false; break; }
                cp = cp * (hex ? 16 : 10) + static_cast<uint64_t>(d);
                if (cp > 0x10FFFF) { ok = false; break; }
            }
            if (ok && cp <= 0x10FFFF) {
                if (cp <= 0xFFFF) {
                    out.push_back(static_cast<wchar_t>(cp));
                } else {
                    cp -= 0x10000;
                    out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                    out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
                }
                i = semi;
            } else {
                out.push_back(L'&');
            }
        } else {
            out.push_back(L'&');
        }
    }
    return out;
}

// 在 s[from..] 查找开始标签 <name，要求 name 后是空白、'>' 或 '/'，避免把 <CheatEntries 当成 <CheatEntry。
size_t FindOpenTag(const std::wstring& s, const std::wstring& name, size_t from) {
    const std::wstring pattern = L"<" + name;
    for (;;) {
        const size_t pos = s.find(pattern, from);
        if (pos == std::wstring::npos) return pos;
        const size_t after = pos + pattern.size();
        if (after < s.size()) {
            const wchar_t c = s[after];
            if (c == L'>' || c == L'/' || c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') return pos;
        }
        from = after;
    }
}

// 提取 <tag ...>text</tag> 的 text（仅用于无属性的简单标签，如 <Address>）。
std::wstring ExtractSimpleTagText(const std::wstring& block, const std::wstring& tag) {
    const size_t open = FindOpenTag(block, tag, 0);
    if (open == std::wstring::npos) return std::wstring();
    const size_t gt = block.find(L'>', open + tag.size() + 1);
    if (gt == std::wstring::npos) return std::wstring();
    if (gt > 0 && block[gt - 1] == L'/') return std::wstring();
    const std::wstring closeTag = L"</" + tag + L">";
    const size_t close = block.find(closeTag, gt + 1);
    if (close == std::wstring::npos) return std::wstring();
    return XmlUnescape(util::Trim(block.substr(gt + 1, close - gt - 1)));
}

// 在开始标签文本（如 <LastState Value="1" RealAddress="ABC"/>）里查找属性值。
std::wstring FindAttribute(const std::wstring& tagText, const std::wstring& attr) {
    size_t from = 0;
    while (true) {
        const size_t pos = tagText.find(attr, from);
        if (pos == std::wstring::npos) return std::wstring();
        from = pos + attr.size();
        if (pos == 0) continue;
        const wchar_t prev = tagText[pos - 1];
        if (!(prev == L' ' || prev == L'\t' || prev == L'\r' || prev == L'\n')) continue;
        size_t p = from;
        while (p < tagText.size() && (tagText[p] == L' ' || tagText[p] == L'\t')) ++p;
        if (p >= tagText.size() || tagText[p] != L'=') continue;
        ++p;
        while (p < tagText.size() && (tagText[p] == L' ' || tagText[p] == L'\t')) ++p;
        if (p >= tagText.size() || (tagText[p] != L'"' && tagText[p] != L'\'')) continue;
        const wchar_t quote = tagText[p++];
        const size_t end = tagText.find(quote, p);
        if (end == std::wstring::npos) return std::wstring();
        return XmlUnescape(tagText.substr(p, end - p));
    }
}

std::wstring ExtractRealAddress(const std::wstring& block) {
    size_t from = 0;
    while (true) {
        const size_t open = FindOpenTag(block, L"LastState", from);
        if (open == std::wstring::npos) return std::wstring();
        const size_t gt = block.find(L'>', open + 10);
        if (gt == std::wstring::npos) return std::wstring();
        const std::wstring tag = block.substr(open, gt - open + 1);
        const std::wstring real = util::Trim(FindAttribute(tag, L"RealAddress"));
        if (!real.empty()) return real;
        from = gt + 1;
    }
}

struct LineIndex {
    std::vector<size_t> starts;
    explicit LineIndex(const std::wstring& text) {
        starts.push_back(0);
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == L'\n') starts.push_back(i + 1);
        }
    }
    int LineOf(size_t offset) const {
        const auto it = std::upper_bound(starts.begin(), starts.end(), offset);
        return static_cast<int>(it - starts.begin());
    }
};

ImportResult ImportCt(const std::wstring& text, bool preferReal, ImportResult result) {
    const LineIndex lineIndex(text);
    size_t pos = 0;
    size_t skippedNoAddress = 0;
    size_t entryCount = 0;
    int entriesWithoutClose = 0;

    while (true) {
        const size_t open = FindOpenTag(text, L"CheatEntry", pos);
        if (open == std::wstring::npos) break;
        const size_t gt = text.find(L'>', open + 10);
        if (gt == std::wstring::npos) {
            entriesWithoutClose = 1;
            break;
        }
        if (gt > open && text[gt - 1] == L'/') { // 自闭合空节点
            pos = gt + 1;
            continue;
        }
        // 注意：CT 允许分组 CheatEntry 嵌套。这里以“最近一个 </CheatEntry>”为块结束，
        // 外层分组节点通常没有地址；其子节点会在后续循环中作为独立 CheatEntry 被再次扫描到，
        // 不会因外层块截断而丢失。块的顺序与文件顺序一致。
        const size_t close = text.find(L"</CheatEntry>", gt + 1);
        if (close == std::wstring::npos) {
            entriesWithoutClose = 1;
            break;
        }
        ++entryCount;
        const std::wstring block = text.substr(gt + 1, close - gt - 1);
        const std::wstring addressText = ExtractSimpleTagText(block, L"Address");
        const std::wstring realText = ExtractRealAddress(block);

        std::wstring chosen;
        if (preferReal && !realText.empty()) chosen = realText;
        else if (!addressText.empty()) chosen = addressText;
        else if (!realText.empty()) chosen = realText; // 首选项为空时回退到另一来源

        chosen = util::Trim(chosen);
        if (chosen.empty()) {
            ++skippedNoAddress;
        } else {
            ImportedItem item;
            item.spec = chosen;
            item.line = lineIndex.LineOf(open);
            result.items.push_back(std::move(item));
        }
        pos = close + 13; // strlen("</CheatEntry>")
    }

    if (entryCount == 0) {
        result.ok = false;
        result.error = L"未找到 <CheatEntry> 节点（不是有效的 Cheat Engine .CT 文件？）";
        result.items.clear();
        return result;
    }
    if (entriesWithoutClose != 0) {
        AddWarning(result, L"发现未闭合的 <CheatEntry>，其后的内容已忽略");
    }
    if (skippedNoAddress > 0) {
        AddWarning(result, L"跳过 " + std::to_wstring(skippedNoAddress) +
                               L" 个不含 Address/RealAddress 的 CheatEntry（通常为分组节点）");
    }
    if (result.items.empty()) {
        result.ok = false;
        result.error = L"CT 文件中没有可用的地址（CheatEntry 均缺少 Address / LastState.RealAddress）";
            return result;
    }
    result.ok = true;
    return result;
}

ImportResult ImportPlainText(const std::wstring& text, ImportResult result) {
    size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size()) {
        ++lineNo;
        const size_t nl = text.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        line = util::Trim(line);
        // 纯文本格式允许以 # 或 // 开头的注释行和空行。
        const bool comment = line.rfind(L"#", 0) == 0 || line.rfind(L"//", 0) == 0;
        if (!line.empty() && !comment) {
            ImportedItem item;
            item.spec = line;
            item.line = lineNo;
            result.items.push_back(std::move(item));
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    if (result.items.empty()) {
        result.ok = false;
        result.error = L"文本文件中没有地址行（空行与 # / // 注释行已忽略）";
        return result;
    }
    result.ok = true;
    return result;
}

struct CsvRow {
    int line = 1;
    std::vector<std::wstring> fields;
};

std::vector<CsvRow> ParseCsvRows(const std::wstring& text, std::wstring& unclosedWarning) {
    std::vector<CsvRow> rows;
    size_t i = 0;
    int line = 1;
    bool unclosed = false;
    while (i < text.size()) {
        CsvRow row;
        row.line = line;
        std::wstring field;
        bool inQuotes = false;
        bool finished = false;
        while (!finished) {
            if (i >= text.size()) {
                if (inQuotes) unclosed = true;
                row.fields.push_back(field);
                rows.push_back(std::move(row));
                break;
            }
            const wchar_t c = text[i];
            if (inQuotes) {
                if (c == L'"') {
                    if (i + 1 < text.size() && text[i + 1] == L'"') {
                        field.push_back(L'"');
                        i += 2;
                    } else {
                        inQuotes = false;
                        ++i;
                    }
                } else {
                    if (c == L'\n') ++line;
                    field.push_back(c);
                    ++i;
                }
            } else {
                if (c == L'"' && field.empty()) {
                    inQuotes = true;
                    ++i;
                } else if (c == L',') {
                    row.fields.push_back(field);
                    field.clear();
                    ++i;
                } else if (c == L'\r' || c == L'\n') {
                    if (c == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
                    ++i;
                    ++line;
                    row.fields.push_back(field);
                    rows.push_back(std::move(row));
                    finished = true;
                } else {
                    field.push_back(c);
                    ++i;
                }
            }
        }
    }
    if (unclosed) unclosedWarning = L"CSV 存在未闭合的引号，已按文件结尾截断该字段";
    return rows;
}

bool RowIsEmpty(const CsvRow& row) {
    for (const auto& f : row.fields) {
        if (!util::Trim(f).empty()) return false;
    }
    return true;
}

int FindAddressHeaderColumn(const CsvRow& row) {
    static const wchar_t* kNames[] = {L"address", L"addr", L"地址", L"矩阵地址", L"matrixaddress",
                                      L"matrix_address", L"matrix"};
    for (size_t c = 0; c < row.fields.size(); ++c) {
        const std::wstring name = util::ToLowerAscii(util::Trim(row.fields[c]));
        for (const wchar_t* candidate : kNames) {
            if (name == candidate) return static_cast<int>(c);
        }
    }
    return -1;
}

ImportResult ImportCsv(const std::wstring& text, int configuredColumn, ImportResult result) {
    std::wstring csvWarning;
    std::vector<CsvRow> rows = ParseCsvRows(text, csvWarning);
    if (!csvWarning.empty()) AddWarning(result, csvWarning);

    size_t first = 0;
    while (first < rows.size() && RowIsEmpty(rows[first])) ++first;
    if (first >= rows.size()) {
        result.ok = false;
        result.error = L"CSV 文件为空";
        return result;
    }
    int column = configuredColumn;
    size_t dataStart = first;
    const int headerCol = FindAddressHeaderColumn(rows[first]);
    if (headerCol >= 0) {
        column = headerCol;      // 表头含 address/地址 等列名时，自动用表头列
        dataStart = first + 1;   // 跳过表头
    }
    if (column < 0) {
        result.ok = false;
        result.error = L"CSV 地址列号无效（应为 >= 0 的 0-based 列号）";
        return result;
    }

    for (size_t r = dataStart; r < rows.size(); ++r) {
        const CsvRow& row = rows[r];
        if (RowIsEmpty(row)) continue;
        if (static_cast<size_t>(column) >= row.fields.size()) {
            AddWarning(result, L"CSV 第 " + std::to_wstring(row.line) + L" 行：缺少第 " +
                                   std::to_wstring(column + 1) + L" 列，已跳过");
            continue;
        }
        const std::wstring value = util::Trim(row.fields[static_cast<size_t>(column)]);
        if (value.empty()) continue;
        ImportedItem item;
        item.spec = value;
        item.line = row.line;
        result.items.push_back(std::move(item));
    }
    if (result.items.empty()) {
        result.ok = false;
        result.error = L"CSV 第 " + std::to_wstring(column + 1) + L" 列没有可用地址（可用导入选项修改地址列）";
        return result;
    }
    result.ok = true;
    return result;
}

} // namespace

ImportResult ImportAddressFile(const std::wstring& path, const ImportOptions& options) {
    ImportResult result;
    const std::wstring ext = util::GetExtensionLower(path);
    if (ext != L".ct" && ext != L".txt" && ext != L".csv") {
        result.error = L"不支持的导入文件扩展名 \"" + ext +
                       L"\"（支持 .ct / .txt / .csv）";
        return result;
    }
    std::vector<uint8_t> bytes;
    std::wstring ioError;
    if (!util::ReadAllBytes(path, bytes, ioError)) {
        result.error = ioError;
        return result;
    }
    std::wstring text;
    std::wstring decodeError;
    if (!DecodeText(bytes, text, decodeError)) {
        result.error = L"读取文本失败：" + decodeError;
        return result;
    }
    if (ext == L".ct") return ImportCt(text, options.ctPreferRealAddress, std::move(result));
    if (ext == L".csv") return ImportCsv(text, options.csvAddressColumn, std::move(result));
    return ImportPlainText(text, std::move(result));
}

ImportResult ImportCtText(const std::wstring& text, bool preferRealAddress) {
    ImportResult result;
    if (util::Trim(text).empty()) {
        result.error = L"CT 文本为空";
        return result;
    }
    return ImportCt(text, preferRealAddress, std::move(result));
}

} // namespace importer
