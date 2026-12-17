// 二进制文件读写（带 BOM 的文本由 CandidateImporter 自行解码，这里只管字节）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace util {

bool ReadAllBytes(const std::wstring& path, std::vector<uint8_t>& data, std::wstring& error);
bool WriteAllBytes(const std::wstring& path, const void* data, size_t size, std::wstring& error);
bool EnsureDirectory(const std::wstring& dir, std::wstring& error);
bool FileExists(const std::wstring& path);
// 写临时文件再原子替换（同目录 .tmp）。用于配置文件，避免断电/崩溃写坏原文件。
bool AtomicWriteFile(const std::wstring& path, const std::string& data, std::wstring& error);

} // namespace util
