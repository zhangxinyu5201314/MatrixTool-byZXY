// 字符串 / 数字解析 / 路径与错误格式化工具。
#pragma once

#include "common/WinCommon.h"   // FormatWin32Error 需要 DWORD

#include <cstdint>
#include <string>
#include <vector>

namespace util {

std::wstring Trim(const std::wstring& s);
std::wstring ToLowerAscii(std::wstring s);
bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b);

// 严格 UTF-8 转换。Utf8ToWide 失败时返回空串并把 ok 置 false。
std::wstring Utf8ToWide(const std::string& s, bool* ok = nullptr);
std::string WideToUtf8(const std::wstring& s);

// 十六进制：允许可选 0x/0X 前缀，其余必须全是十六进制数字；检测溢出。
bool ParseUInt64Hex(const std::wstring& text, uint64_t& out);
// 配置项数值：0x/0X 前缀按十六进制，否则按十进制；负数/空串/溢出均失败。
bool ParseUInt64Number(const std::wstring& text, uint64_t& out);
bool ParseIntDec(const std::wstring& text, int& out);
bool ParseDoubleDec(const std::wstring& text, double& out);
// 严格十进制无符号（GUI 里的数量/宽度等），允许首尾空白，不接受负号。
bool ParseUIntDec(const std::wstring& text, uint64_t& out);

std::wstring Hex(uint64_t value, bool withPrefix = true);
std::wstring IntToString(int value);
std::wstring FormatWin32Error(DWORD code);
std::wstring FormatTimestamp();   // [HH:MM:SS]

std::wstring GetExtensionLower(const std::wstring& path);  // 含点，如 L".ct"
std::wstring FileNameOf(const std::wstring& path);
std::wstring DirectoryOf(const std::wstring& path);

} // namespace util
