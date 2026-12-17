#include "common/StringUtil.h"
#include "common/WinCommon.h"

#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <limits>

namespace util {

std::wstring Trim(const std::wstring& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::wstring ToLowerAscii(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca - L'A' + L'a');
        if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb - L'A' + L'a');
        if (ca != cb) return false;
    }
    return true;
}

std::wstring Utf8ToWide(const std::string& s, bool* ok) {
    if (ok) *ok = true;
    if (s.empty()) return std::wstring();
    if (s.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        if (ok) *ok = false;
        return std::wstring();
    }
    const int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                         static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) {
        if (ok) *ok = false;
        return std::wstring();
    }
    std::wstring out(static_cast<size_t>(need), L'\0');
    const int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                        static_cast<int>(s.size()), &out[0], need);
    if (got <= 0) {
        if (ok) *ok = false;
        return std::wstring();
    }
    out.resize(static_cast<size_t>(got));
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    if (s.size() > static_cast<size_t>(std::numeric_limits<int>::max())) return std::string();
    const int need = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (need <= 0) return std::string();
    std::string out(static_cast<size_t>(need), '\0');
    const int got = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                        &out[0], need, nullptr, nullptr);
    if (got <= 0) return std::string();
    out.resize(static_cast<size_t>(got));
    return out;
}

static int HexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0');
    if (c >= L'a' && c <= L'f') return static_cast<int>(c - L'a' + 10);
    if (c >= L'A' && c <= L'F') return static_cast<int>(c - L'A' + 10);
    return -1;
}

bool ParseUInt64Hex(const std::wstring& text, uint64_t& out) {
    std::wstring s = Trim(text);
    if (s.size() >= 2 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) s.erase(0, 2);
    if (s.empty()) return false;
    uint64_t value = 0;
    for (wchar_t c : s) {
        const int d = HexDigit(c);
        if (d < 0) return false;
        if (value > (std::numeric_limits<uint64_t>::max() - static_cast<uint64_t>(d)) / 16ULL) {
            return false;
        }
        value = value * 16ULL + static_cast<uint64_t>(d);
    }
    out = value;
    return true;
}

bool ParseUIntDec(const std::wstring& text, uint64_t& out) {
    std::wstring s = Trim(text);
    if (s.empty()) return false;
    uint64_t value = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return false;
        const uint64_t d = static_cast<uint64_t>(c - L'0');
        if (value > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) return false;
        value = value * 10ULL + d;
    }
    out = value;
    return true;
}

bool ParseUInt64Number(const std::wstring& text, uint64_t& out) {
    std::wstring s = Trim(text);
    if (s.size() >= 2 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
        return ParseUInt64Hex(s, out);
    }
    return ParseUIntDec(s, out);
}

bool ParseIntDec(const std::wstring& text, int& out) {
    const std::wstring s = Trim(text);
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    errno = 0;
    const long long v = std::wcstoll(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != L'\0') return false;
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return false;
    out = static_cast<int>(v);
    return true;
}

bool ParseDoubleDec(const std::wstring& text, double& out) {
    const std::wstring s = Trim(text);
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    errno = 0;
    const double v = std::wcstod(s.c_str(), &end);
    if (end == s.c_str() || *end != L'\0') return false;
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}

std::wstring Hex(uint64_t value, bool withPrefix) {
    static const wchar_t* kDigits = L"0123456789ABCDEF";
    wchar_t buf[32];
    int pos = 32;
    if (value == 0) {
        buf[--pos] = L'0';
    } else {
        while (value != 0 && pos > 0) {
            buf[--pos] = kDigits[value & 0xFULL];
            value >>= 4;
        }
    }
    std::wstring out;
    if (withPrefix) out = L"0x";
    out.append(buf + pos, static_cast<size_t>(32 - pos));
    return out;
}

std::wstring IntToString(int value) {
    return std::to_wstring(value);
}

std::wstring FormatWin32Error(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD n = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring msg;
    if (n != 0 && buffer != nullptr) {
        msg.assign(buffer, n);
        LocalFree(buffer);
    }
    while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ' || msg.back() == L'.')) {
        msg.pop_back();
    }
    if (msg.empty()) msg = L"未知错误";
    return L"错误 " + std::to_wstring(code) + L": " + msg;
}

std::wstring FormatTimestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16];
    swprintf_s(buf, L"[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::wstring GetExtensionLower(const std::wstring& path) {
    const std::wstring name = FileNameOf(path);
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos) return std::wstring();
    return ToLowerAscii(name.substr(dot));
}

std::wstring FileNameOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring DirectoryOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    // NOTE: 注释结尾不能是反斜杠，否则会触发 C++ 行拼接把下一行 return 吞掉（曾导致启动崩溃）。
    if (pos == 2 && path.size() >= 3 && path[1] == L':') return path.substr(0, 3); // 盘符根目录（C 盘根）
    return path.substr(0, pos);
}

} // namespace util
