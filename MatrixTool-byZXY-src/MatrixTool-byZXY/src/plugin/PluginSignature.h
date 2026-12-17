// =============================================================================
//  PluginSignature  --  官方插件“内嵌签名”验证模块
// -----------------------------------------------------------------------------
//  内嵌签名格式（单文件分发；签名块附加在 PE 文件尾部，Windows 加载器忽略 overlay）：
//    [ 原始 DLL 字节（signedSize 字节） ]
//    [ 签名 256B ][ magic "MTSG" ][ version=1 (u32) ][ signedSize (u64) ]
//    [ trailerSize=280 (u32) ][ flags=0 (u32) ]
//  签名算法：RSA-2048 + SHA-256 + PKCS#1 v1.5（Windows CNG / bcrypt）。
//  验签覆盖“前 signedSize 字节”的 SHA-256；公钥见 OfficialPublicKey.h（BCRYPT_RSAPUBLIC_BLOB）。
//
//  四态结果：
//    Official    ：签名块存在且验签通过 → 官方插件，直接加载；
//    Unsigned    ：没有可识别的签名块 → 非官方插件（弹确认框）；
//    Invalid     ：有签名块但硬件字段无效 / 验签不通过 → 非官方插件（弹确认框）；
//    VerifyError ：读文件/系统加密 API 出错（同样按非官方处理，不阻止加载，仅提示）。
// =============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace plugin {

constexpr size_t kSignatureBytes = 256;      // RSA-2048 签名长度
constexpr uint32_t kSigTrailerMagic = 0x4753544Du; // 'M' 'T' 'S' 'G'（小端）
constexpr uint32_t kSigTrailerVersion = 1u;
constexpr uint32_t kSigTrailerSize = 280u;   // 256 + 4 + 4 + 8 + 4 + 4
constexpr uint32_t kSigTrailerFlags = 0u;

enum class SignatureState {
    Official,     // 官方：签名有效
    Unsigned,     // 未签名：无 MTSG 签名块
    Invalid,      // 签名块存在但无效 / 验签不通过
    VerifyError   // 读取文件或加密 API 失败
};

struct SignatureCheck {
    SignatureState state = SignatureState::Unsigned;
    std::wstring detail; // 中文说明（进日志；不含敏感数据）

    bool isOfficial() const { return state == SignatureState::Official; }
    bool hasEmbeddedBlock = false; // 是否发现了签名块（无论是否验签通过）
};

// 从文件读取并验证内嵌签名（不修改文件）。
SignatureCheck VerifyEmbeddedSignatureFile(const std::wstring& dllPath);

// 对已读入的完整文件字节做同样的验证（供单元测试/自检使用）。
SignatureCheck VerifyEmbeddedSignatureBytes(const std::vector<uint8_t>& fileBytes);

} // namespace plugin
