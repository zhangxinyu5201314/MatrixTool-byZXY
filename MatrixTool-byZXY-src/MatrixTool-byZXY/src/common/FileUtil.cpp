#include "common/FileUtil.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"

#include <algorithm>
#include <filesystem>

namespace util {

bool FileExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool EnsureDirectory(const std::wstring& dir, std::wstring& error) {
    if (dir.empty()) return true;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(dir), ec);
    if (ec && !std::filesystem::is_directory(std::filesystem::path(dir))) {
        error = L"无法创建目录 " + dir + L": " + Utf8ToWide(ec.message());
        return false;
    }
    return true;
}

bool ReadAllBytes(const std::wstring& path, std::vector<uint8_t>& data, std::wstring& error) {
    data.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"无法打开文件 " + path + L": " + FormatWin32Error(GetLastError());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        error = L"无法获取文件大小 " + path + L": " + FormatWin32Error(GetLastError());
        CloseHandle(file);
        return false;
    }
    constexpr LONGLONG kMaxRead = 256LL * 1024 * 1024; // 导入/配置文本文件上限 256MB
    if (size.QuadPart < 0 || size.QuadPart > kMaxRead) {
        error = L"文件过大（上限 256MB）: " + path;
        CloseHandle(file);
        return false;
    }
    data.resize(static_cast<size_t>(size.QuadPart));
    size_t offset = 0;
    while (offset < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - offset, 1024 * 1024));
        DWORD got = 0;
        if (!ReadFile(file, data.data() + offset, chunk, &got, nullptr)) {
            error = L"读取文件失败 " + path + L": " + FormatWin32Error(GetLastError());
            CloseHandle(file);
            data.clear();
            return false;
        }
        if (got == 0) break;
        offset += got;
    }
    data.resize(offset);
    CloseHandle(file);
    return true;
}

bool WriteAllBytes(const std::wstring& path, const void* data, size_t size, std::wstring& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"无法写入文件 " + path + L": " + FormatWin32Error(GetLastError());
        return false;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, p + offset, chunk, &written, nullptr) || written != chunk) {
            error = L"写入文件失败 " + path + L": " + FormatWin32Error(GetLastError());
            CloseHandle(file);
            return false;
        }
        offset += written;
    }
    FlushFileBuffers(file);
    CloseHandle(file);
    return true;
}

bool AtomicWriteFile(const std::wstring& path, const std::string& data, std::wstring& error) {
    const std::wstring dir = DirectoryOf(path);
    if (!dir.empty() && !EnsureDirectory(dir, error)) return false;
    const std::wstring tmp = path + L".tmp";
    if (!WriteAllBytes(tmp, data.data(), data.size(), error)) return false;
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(tmp.c_str());
        error = L"无法替换文件 " + path + L": " + FormatWin32Error(code);
        return false;
    }
    return true;
}

} // namespace util
