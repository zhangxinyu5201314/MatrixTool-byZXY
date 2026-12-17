// =============================================================================
//  MTSign.cpp  --  MatrixTool-byZXY 官方插件内嵌签名工具（RSA-2048 / SHA-256 / PKCS#1 v1.5）
// -----------------------------------------------------------------------------
//  内嵌签名格式（单文件分发，签名块附加在 PE 文件末尾；Windows 加载器会忽略 overlay）：
//    [ 原始 DLL 字节（signedSize 字节） ]
//    [ 签名 256 字节 ][ magic "MTSG" ][ version=1 (u32) ][ signedSize (u64) ]
//    [ trailerSize=280 (u32) ][ flags=0 (u32) ]
//  签名覆盖“前 signedSize 字节”的 SHA-256。宿主验证时按同样格式读取尾部并验签。
//
//  用法（控制台）：
//    MTSign genkey <private_blob_out> [public_blob_out]
//        生成 RSA-2048 密钥对；private 为 BCRYPT_RSAPRIVATE_BLOB 二进制（妥善保管，不要随源码分发），
//        public  为 BCRYPT_RSAPUBLIC_BLOB 二进制（供宿主内嵌 / verify 自检）。
//    MTSign sign <dll_or_file> <private_blob>
//        给文件追加（或替换已有）内嵌签名块；可重复执行（先去掉旧签名块再加新签名）。
//    MTSign verify <dll_or_file> <public_blob>
//        用公钥 blob 校验文件内嵌签名（调试用）。
//
//  说明：使用 Windows CNG（bcrypt.lib），无第三方依赖；与宿主 PluginSignature.cpp 的格式常量一致。
// =============================================================================
#include <windows.h>
#include <bcrypt.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace {

constexpr size_t kRsaBits = 2048;
constexpr size_t kSigBytes = 256;      // RSA-2048 签名固定 256 字节
constexpr uint32_t kTrailerMagic = 0x4753544Du; // 字节序列 'M' 'T' 'S' 'G'（小端）
constexpr uint32_t kTrailerVersion = 1u;
constexpr uint32_t kTrailerSize = 280u;         // 256 + 4 + 4 + 8 + 4 + 4
constexpr uint32_t kTrailerFlags = 0u;

#pragma pack(push, 1)
struct SigTrailer {
    uint8_t signature[kSigBytes];
    uint32_t magic;
    uint32_t version;
    uint64_t signedSize;
    uint32_t trailerSize;
    uint32_t flags;
};
#pragma pack(pop)
static_assert(sizeof(SigTrailer) == kTrailerSize, "签名尾块布局必须为 280 字节");

void Print(const wchar_t* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vwprintf(fmt, args);
    va_end(args);
}

bool ReadAllBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    out.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Print(L"错误: 无法打开文件（错误 %lu）: %ls\n", GetLastError(), path.c_str());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > (1LL << 31)) {
        Print(L"错误: 文件过大或无法读取大小（错误 %lu）: %ls\n", GetLastError(), path.c_str());
        CloseHandle(file);
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < out.size()) {
        DWORD chunk = static_cast<DWORD>((out.size() - done) > 0x10000000u ? 0x10000000u : (out.size() - done));
        DWORD got = 0;
        if (!ReadFile(file, out.data() + done, chunk, &got, nullptr) || got == 0) {
            Print(L"错误: 读取文件失败（错误 %lu）: %ls\n", GetLastError(), path.c_str());
            CloseHandle(file);
            return false;
        }
        done += got;
    }
    CloseHandle(file);
    return true;
}

bool WriteAllBytes(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Print(L"错误: 无法写入文件（错误 %lu）: %ls\n", GetLastError(), path.c_str());
        return false;
    }
    size_t done = 0;
    while (done < data.size()) {
        DWORD chunk = static_cast<DWORD>((data.size() - done) > 0x10000000u ? 0x10000000u : (data.size() - done));
        DWORD wrote = 0;
        if (!WriteFile(file, data.data() + done, chunk, &wrote, nullptr) || wrote != chunk) {
            Print(L"错误: 写文件失败（错误 %lu）: %ls\n", GetLastError(), path.c_str());
            CloseHandle(file);
            return false;
        }
        done += wrote;
    }
    CloseHandle(file);
    return true;
}

bool Sha256OfBytes(const uint8_t* data, size_t len, std::vector<uint8_t>& hash, std::wstring& error) {
    hash.assign(32, 0);
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = false;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
            error = L"BCryptOpenAlgorithmProvider(SHA256) 失败";
            break;
        }
        DWORD objLen = 0, cb = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cb, 0) != 0 ||
            objLen == 0) {
            error = L"BCryptGetProperty(OBJECT_LENGTH) 失败";
            break;
        }
        std::vector<uint8_t> obj(objLen);
        if (BCryptCreateHash(alg, &h, obj.data(), objLen, nullptr, 0, 0) != 0) {
            error = L"BCryptCreateHash 失败";
            break;
        }
        // 分块送入，兼容较大 DLL。
        size_t off = 0;
        while (off < len) {
            const ULONG chunk = static_cast<ULONG>((len - off) > 0x100000u ? 0x100000u : (len - off));
            if (BCryptHashData(h, const_cast<PUCHAR>(data + off), chunk, 0) != 0) {
                error = L"BCryptHashData 失败";
                break;
            }
            off += chunk;
        }
        if (off < len) break;
        if (BCryptFinishHash(h, hash.data(), static_cast<ULONG>(hash.size()), 0) != 0) {
            error = L"BCryptFinishHash 失败";
            break;
        }
        ok = true;
    } while (false);
    if (h != nullptr) BCryptDestroyHash(h);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool StripExistingTrailer(std::vector<uint8_t>& bytes) {
    if (bytes.size() < kTrailerSize) return false;
    SigTrailer t{};
    std::memcpy(&t, bytes.data() + (bytes.size() - kTrailerSize), kTrailerSize);
    if (t.magic != kTrailerMagic || t.version != kTrailerVersion || t.trailerSize != kTrailerSize) return false;
    if (t.signedSize != static_cast<uint64_t>(bytes.size() - kTrailerSize)) return false;
    bytes.resize(static_cast<size_t>(t.signedSize));
    return true;
}

int CmdGenkey(int argc, wchar_t** argv) {
    if (argc < 3) {
        Print(L"用法: MTSign genkey <private_blob_out> [public_blob_out]\n");
        return 2;
    }
    const std::wstring privOut = argv[2];
    const std::wstring pubOut = (argc >= 4) ? argv[3] : std::wstring();

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    int rc = 1;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0) {
            Print(L"错误: 打开 RSA 算法提供程序失败\n");
            break;
        }
        if (BCryptGenerateKeyPair(alg, &key, kRsaBits, 0) != 0) {
            Print(L"错误: 生成 RSA 密钥对失败\n");
            break;
        }
        if (BCryptFinalizeKeyPair(key, 0) != 0) {
            Print(L"错误: 完成 RSA 密钥对失败\n");
            break;
        }
        ULONG privLen = 0;
        if (BCryptExportKey(key, nullptr, BCRYPT_RSAPRIVATE_BLOB, nullptr, 0, &privLen, 0) != 0 || privLen == 0) {
            Print(L"错误: 导出私钥长度失败\n");
            break;
        }
        std::vector<uint8_t> priv(privLen);
        if (BCryptExportKey(key, nullptr, BCRYPT_RSAPRIVATE_BLOB, priv.data(), privLen, &privLen, 0) != 0) {
            Print(L"错误: 导出私钥失败\n");
            break;
        }
        priv.resize(privLen);
        if (!WriteAllBytes(privOut, priv)) break;
        Print(L"私钥已写入: %ls（%lu 字节，BCRYPT_RSAPRIVATE_BLOB，请妥善保管，不要随源码分发）\n", privOut.c_str(),
              privLen);

        if (!pubOut.empty()) {
            ULONG pubLen = 0;
            if (BCryptExportKey(key, nullptr, BCRYPT_RSAPUBLIC_BLOB, nullptr, 0, &pubLen, 0) != 0 || pubLen == 0) {
                Print(L"错误: 导出公钥长度失败\n");
                break;
            }
            std::vector<uint8_t> pub(pubLen);
            if (BCryptExportKey(key, nullptr, BCRYPT_RSAPUBLIC_BLOB, pub.data(), pubLen, &pubLen, 0) != 0) {
                Print(L"错误: 导出公钥失败\n");
                break;
            }
            pub.resize(pubLen);
            if (!WriteAllBytes(pubOut, pub)) break;
            Print(L"公钥已写入: %ls（%lu 字节，BCRYPT_RSAPUBLIC_BLOB，嵌入宿主 PluginSignature.cpp）\n", pubOut.c_str(),
                  pubLen);
        }
        rc = 0;
    } while (false);
    if (key != nullptr) BCryptDestroyKey(key);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
    return rc;
}

int CmdSign(int argc, wchar_t** argv) {
    if (argc < 4) {
        Print(L"用法: MTSign sign <dll_or_file> <private_blob>\n");
        return 2;
    }
    const std::wstring target = argv[2];
    const std::wstring privPath = argv[3];

    std::vector<uint8_t> bytes;
    if (!ReadAllBytes(target, bytes)) return 1;
    if (StripExistingTrailer(bytes)) Print(L"提示: 已移除旧的签名块后重新签名\n");

    std::vector<uint8_t> privBlob;
    if (!ReadAllBytes(privPath, privBlob)) return 1;

    std::vector<uint8_t> hash;
    std::wstring err;
    if (!Sha256OfBytes(bytes.data(), bytes.size(), hash, err)) {
        Print(L"错误: %ls\n", err.c_str());
        return 1;
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    int rc = 1;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0) {
            Print(L"错误: 打开 RSA 算法提供程序失败\n");
            break;
        }
        if (BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPRIVATE_BLOB, &key, privBlob.data(),
                                static_cast<ULONG>(privBlob.size()), 0) != 0) {
            Print(L"错误: 导入私钥失败（私钥文件损坏或不是 RSA-2048 BCRYPT_RSAPRIVATE_BLOB）\n");
            break;
        }
        BCRYPT_PKCS1_PADDING_INFO padding{};
        padding.pszAlgId = BCRYPT_SHA256_ALGORITHM;
        SigTrailer trailer{};
        ULONG sigLen = 0;
        if (BCryptSignHash(key, &padding, hash.data(), static_cast<ULONG>(hash.size()), trailer.signature, kSigBytes,
                           &sigLen, BCRYPT_PAD_PKCS1) != 0 ||
            sigLen != kSigBytes) {
            Print(L"错误: 签名失败（BCryptSignHash 返回错误）\n");
            break;
        }
        trailer.magic = kTrailerMagic;
        trailer.version = kTrailerVersion;
        trailer.signedSize = static_cast<uint64_t>(bytes.size());
        trailer.trailerSize = kTrailerSize;
        trailer.flags = kTrailerFlags;

        std::vector<uint8_t> out = bytes;
        const uint8_t* tp = reinterpret_cast<const uint8_t*>(&trailer);
        out.insert(out.end(), tp, tp + sizeof(trailer));
        if (!WriteAllBytes(target, out)) break;
        Print(L"签名完成: %ls（signedSize=%llu，尾部追加 %u 字节签名块，文件总大小 %zu）\n", target.c_str(),
              static_cast<unsigned long long>(bytes.size()), kTrailerSize, out.size());
        rc = 0;
    } while (false);
    if (key != nullptr) BCryptDestroyKey(key);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
    return rc;
}

int CmdVerify(int argc, wchar_t** argv) {
    if (argc < 4) {
        Print(L"用法: MTSign verify <dll_or_file> <public_blob>\n");
        return 2;
    }
    const std::wstring target = argv[2];
    const std::wstring pubPath = argv[3];
    std::vector<uint8_t> bytes;
    if (!ReadAllBytes(target, bytes)) return 1;
    if (bytes.size() < kTrailerSize) {
        Print(L"结果: 未签名（文件小于签名块大小）\n");
        return 1;
    }
    SigTrailer t{};
    std::memcpy(&t, bytes.data() + (bytes.size() - kTrailerSize), kTrailerSize);
    if (t.magic != kTrailerMagic || t.version != kTrailerVersion || t.trailerSize != kTrailerSize ||
        t.signedSize != static_cast<uint64_t>(bytes.size() - kTrailerSize)) {
        Print(L"结果: 未签名（未找到有效的 MTSG 签名块）\n");
        return 1;
    }
    std::vector<uint8_t> pubBlob;
    if (!ReadAllBytes(pubPath, pubBlob)) return 1;
    std::vector<uint8_t> hash;
    std::wstring err;
    if (!Sha256OfBytes(bytes.data(), static_cast<size_t>(t.signedSize), hash, err)) {
        Print(L"错误: %ls\n", err.c_str());
        return 1;
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    int rc = 1;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0) break;
        if (BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, pubBlob.data(),
                                static_cast<ULONG>(pubBlob.size()), 0) != 0) {
            Print(L"错误: 导入公钥失败\n");
            break;
        }
        BCRYPT_PKCS1_PADDING_INFO padding{};
        padding.pszAlgId = BCRYPT_SHA256_ALGORITHM;
        const NTSTATUS st = BCryptVerifySignature(key, &padding, hash.data(), static_cast<ULONG>(hash.size()),
                                                  t.signature, kSigBytes, BCRYPT_PAD_PKCS1);
        if (st == 0) {
            Print(L"结果: 官方签名验证通过（signedSize=%llu）\n", static_cast<unsigned long long>(t.signedSize));
            rc = 0;
        } else {
            Print(L"结果: 签名验证失败（NTSTATUS=0x%08lX）\n", static_cast<unsigned long>(st));
        }
    } while (false);
    if (key != nullptr) BCryptDestroyKey(key);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
    return rc;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        Print(L"MTSign -- MatrixTool-byZXY 官方插件内嵌签名工具（RSA-2048/SHA-256/PKCS#1 v1.5）\n");
        Print(L"用法:\n  MTSign genkey <private_blob_out> [public_blob_out]\n"
              L"  MTSign sign <dll_or_file> <private_blob>\n"
              L"  MTSign verify <dll_or_file> <public_blob>\n");
        return 2;
    }
    const std::wstring cmd = argv[1];
    if (cmd == L"genkey") return CmdGenkey(argc, argv);
    if (cmd == L"sign") return CmdSign(argc, argv);
    if (cmd == L"verify") return CmdVerify(argc, argv);
    Print(L"未知命令: %ls\n", cmd.c_str());
    return 2;
}
