#include "plugin/PluginSignature.h"

#include "common/FileUtil.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"
#include "plugin/OfficialPublicKey.h"

#include <bcrypt.h>

#include <cstring>
#include <vector>

namespace plugin {

namespace {

#pragma pack(push, 1)
struct SigTrailer {
    uint8_t signature[kSignatureBytes];
    uint32_t magic;
    uint32_t version;
    uint64_t signedSize;
    uint32_t trailerSize;
    uint32_t flags;
};
#pragma pack(pop)
static_assert(sizeof(SigTrailer) == kSigTrailerSize, "签名尾块布局必须为 280 字节");

std::wstring NtStatusText(long status) {
    wchar_t buf[32] = {};
    swprintf_s(buf, L"0x%08X", static_cast<unsigned long>(status));
    return buf;
}

bool Sha256OfBytes(const uint8_t* data, size_t len, std::vector<uint8_t>& hash, std::wstring& error) {
    hash.assign(32, 0);
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = false;
    std::vector<uint8_t> obj;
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
        obj.resize(objLen);
        if (BCryptCreateHash(alg, &h, obj.data(), objLen, nullptr, 0, 0) != 0) {
            error = L"BCryptCreateHash 失败";
            break;
        }
        size_t off = 0;
        bool hashFail = false;
        while (off < len) {
            const ULONG chunk = static_cast<ULONG>((len - off) > 0x100000u ? 0x100000u : (len - off));
            if (BCryptHashData(h, const_cast<PUCHAR>(data + off), chunk, 0) != 0) {
                error = L"BCryptHashData 失败";
                hashFail = true;
                break;
            }
            off += chunk;
        }
        if (hashFail) break;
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

} // namespace

SignatureCheck VerifyEmbeddedSignatureBytes(const std::vector<uint8_t>& fileBytes) {
    SignatureCheck check;
    if (fileBytes.size() < kSigTrailerSize) {
        check.state = SignatureState::Unsigned;
        check.detail = L"未找到内嵌签名块（文件过小）";
        return check;
    }

    SigTrailer trailer{};
    std::memcpy(&trailer, fileBytes.data() + (fileBytes.size() - kSigTrailerSize), kSigTrailerSize);
    if (trailer.magic != kSigTrailerMagic) {
        check.state = SignatureState::Unsigned;
        check.detail = L"未找到内嵌签名块（无 MTSG 标记）";
        return check;
    }
    check.hasEmbeddedBlock = true;

    const uint64_t expectedSignedSize = static_cast<uint64_t>(fileBytes.size() - kSigTrailerSize);
    if (trailer.version != kSigTrailerVersion || trailer.trailerSize != kSigTrailerSize ||
        trailer.flags != kSigTrailerFlags || trailer.signedSize != expectedSignedSize) {
        check.state = SignatureState::Invalid;
        check.detail = L"内嵌签名块头字段无效（version/trailerSize/flags/signedSize 不一致）";
        return check;
    }

    std::vector<uint8_t> hash;
    std::wstring hashError;
    if (!Sha256OfBytes(fileBytes.data(), static_cast<size_t>(trailer.signedSize), hash, hashError)) {
        check.state = SignatureState::VerifyError;
        check.detail = L"计算 SHA-256 失败: " + hashError;
        return check;
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    long verifyStatus = -1;
    bool apiOk = false;
    std::wstring apiError;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0) {
            apiError = L"BCryptOpenAlgorithmProvider(RSA) 失败";
            break;
        }
        if (BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key,
                                const_cast<PUCHAR>(kOfficialPublicKeyBlob), static_cast<ULONG>(kOfficialPublicKeyBlobSize),
                                0) != 0) {
            apiError = L"BCryptImportKeyPair(公钥) 失败";
            break;
        }
        BCRYPT_PKCS1_PADDING_INFO padding{};
        padding.pszAlgId = BCRYPT_SHA256_ALGORITHM;
        verifyStatus = BCryptVerifySignature(key, &padding, hash.data(), static_cast<ULONG>(hash.size()),
                                             const_cast<PUCHAR>(trailer.signature), kSignatureBytes, BCRYPT_PAD_PKCS1);
        apiOk = true;
    } while (false);
    if (key != nullptr) BCryptDestroyKey(key);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);

    if (!apiOk) {
        check.state = SignatureState::VerifyError;
        check.detail = L"验签 API 失败: " + apiError;
        return check;
    }
    if (verifyStatus == 0) {
        check.state = SignatureState::Official;
        check.detail = L"内嵌签名验证通过（RSA-2048/SHA-256）";
        return check;
    }
    check.state = SignatureState::Invalid;
    check.detail = L"签名验证不通过（NTSTATUS=" + NtStatusText(verifyStatus) + L"，文件可能被修改或并非官方签名）";
    return check;
}

SignatureCheck VerifyEmbeddedSignatureFile(const std::wstring& dllPath) {
    SignatureCheck check;
    std::vector<uint8_t> bytes;
    std::wstring readError;
    if (!util::ReadAllBytes(dllPath, bytes, readError)) {
        check.state = SignatureState::VerifyError;
        check.detail = L"读取 DLL 文件失败: " + readError;
        return check;
    }
    return VerifyEmbeddedSignatureBytes(bytes);
}

} // namespace plugin
