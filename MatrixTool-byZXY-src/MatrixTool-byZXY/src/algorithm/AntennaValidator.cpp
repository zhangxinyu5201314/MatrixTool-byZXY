#include "algorithm/AntennaValidator.h"
#include "math/Projection.h"

#include <cmath>
#include <cstring>
#include <cwchar>
#include <vector>

namespace {

void CopyWide(wchar_t* dst, size_t capacity, const wchar_t* src) {
    if (dst == nullptr || capacity == 0) return;
    if (src == nullptr) {
        dst[0] = L'\0';
        return;
    }
    size_t i = 0;
    for (; i + 1 < capacity && src[i] != L'\0'; ++i) dst[i] = src[i];
    dst[i] = L'\0';
}

} // namespace

AntennaValidator::AntennaValidator() = default;

void AntennaValidator::setStyle(float r, float g, float b, float a, float thickness) {
    r_ = r;
    g_ = g;
    b_ = b;
    a_ = a;
    thickness_ = thickness;
}

bool AntennaValidator::getInfo(MtPluginInfo* info) const {
    if (info == nullptr) return false;
    std::memset(info, 0, sizeof(*info));
    info->structSize = static_cast<uint32_t>(sizeof(MtPluginInfo));
    info->sdkVersion = MT_SDK_VERSION;
    info->apiVersion = MT_SDK_ABI_VERSION;
    CopyWide(info->id, sizeof(info->id) / sizeof(info->id[0]), L"builtin.antenna");
    CopyWide(info->name, sizeof(info->name) / sizeof(info->name[0]), L"内置天线算法");
    CopyWide(info->version, sizeof(info->version) / sizeof(info->version[0]), L"1.0.0");
    return true;
}

bool AntennaValidator::initialize(const MtHostServices* host, wchar_t* errorBuffer, uint32_t errorCapacityChars) {
    (void)host; // 本内置算法不需要宿主日志；保留参数以匹配 SDK。
    if (errorBuffer != nullptr && errorCapacityChars > 0) errorBuffer[0] = L'\0';
    initialized_ = true;
    return true;
}

void AntennaValidator::validate(const MtValidatorContext* context, const MtPrimitiveSink* sink) {
    if (!initialized_ || context == nullptr || sink == nullptr || sink->push == nullptr) return;
    if (context->structSize < sizeof(MtValidatorContext)) return;
    if (!context->projection.valid) return;
    if (context->entities == nullptr || context->entityCount == 0) return;

    // 投影使用 MtProjection 自带的宽高（与宿主 MtViewport 相同），避免插件读到不一致的冗余字段。
    const float width = context->projection.viewportWidth;
    const float height = context->projection.viewportHeight;
    if (!(width > 0.0f) || !(height > 0.0f)) return;

    std::vector<MtPrimitive> out;
    out.reserve(context->entityCount);

    for (uint32_t i = 0; i < context->entityCount; ++i) {
        const MtEntity& e = context->entities[i];
        if (e.structSize < sizeof(MtEntity)) continue;

        // 行向量右乘 + 透视除法；w <= 0（相机背后）不产出图元。
        const projection::ProjectionResult pr = projection::WorldToScreen(
            context->projection.m, e.worldX, e.worldY, e.worldZ,
            static_cast<double>(width), static_cast<double>(height));
        if (!pr.visible()) continue;
        if (!std::isfinite(pr.screenX) || !std::isfinite(pr.screenY)) continue;

        // 天线：从屏幕顶端 (屏幕X, 0) 垂直向下画到投影点 (屏幕X, 屏幕Y)。
        // 不画方框、不画名字、不画距离；Y 超出屏幕时由渲染器裁剪。
        MtPrimitive p{};
        p.structSize = static_cast<uint32_t>(sizeof(MtPrimitive));
        p.type = MT_PRIMITIVE_LINE;
        p.x1 = static_cast<float>(pr.screenX);
        p.y1 = 0.0f;
        p.x2 = p.x1;
        p.y2 = static_cast<float>(pr.screenY);
        if (!std::isfinite(p.x1) || !std::isfinite(p.y2)) continue;
        p.r = r_;
        p.g = g_;
        p.b = b_;
        p.a = a_;
        p.thickness = thickness_;
        p.flags = 0;
        out.push_back(p);
    }

    if (!out.empty()) {
        sink->push(sink->userData, out.data(), static_cast<uint32_t>(out.size()));
    }
}

void AntennaValidator::shutdown() {
    initialized_ = false;
}
