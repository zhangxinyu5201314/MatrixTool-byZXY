// 宿主侧图元收集器：实现 MtPrimitiveSink::push，只接受本轮支持的 LINE 图元。
// 其他类型（POINT/RECT/TEXT）会被计数并忽略，不进入渲染器。
#pragma once

#include "matrix_tool_sdk.h"

#include <cmath>
#include <cstddef>
#include <vector>

class PrimitiveCollector {
public:
    std::vector<MtPrimitive> lines;
    size_t unsupportedCount = 0;
    size_t invalidCount = 0;

    void clear() {
        lines.clear();
        unsupportedCount = 0;
        invalidCount = 0;
    }

    MtPrimitiveSink sink() {
        MtPrimitiveSink s{};
        s.structSize = static_cast<uint32_t>(sizeof(MtPrimitiveSink));
        s.userData = this;
        s.push = &PrimitiveCollector::Push;
        return s;
    }

    static void MT_CALL Push(void* userData, const MtPrimitive* primitives, uint32_t count) {
        if (userData == nullptr) return;
        PrimitiveCollector* self = static_cast<PrimitiveCollector*>(userData);
        if (primitives == nullptr) return;
        for (uint32_t i = 0; i < count; ++i) {
            const MtPrimitive& p = primitives[i];
            if (p.structSize < sizeof(MtPrimitive)) {
                ++self->invalidCount;
                continue;
            }
            if (p.type != MT_PRIMITIVE_LINE) {
                // 点/方框/文字：协议已预留字段，但本轮渲染器不实现，直接忽略。
                ++self->unsupportedCount;
                continue;
            }
            if (!std::isfinite(p.x1) || !std::isfinite(p.y1) || !std::isfinite(p.x2) ||
                !std::isfinite(p.y2) || !std::isfinite(p.r) || !std::isfinite(p.g) ||
                !std::isfinite(p.b) || !std::isfinite(p.a) || !std::isfinite(p.thickness)) {
                ++self->invalidCount;
                continue;
            }
            self->lines.push_back(p);
        }
    }
};

// 比较两帧图元是否完全一致（用于跳过无变化的 UpdateLayeredWindow）。
inline bool SameLinePrimitive(const MtPrimitive& a, const MtPrimitive& b) {
    return a.type == b.type && a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2 &&
           a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a && a.thickness == b.thickness &&
           a.flags == b.flags;
}

inline bool SameLinePrimitives(const std::vector<MtPrimitive>& a, const std::vector<MtPrimitive>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!SameLinePrimitive(a[i], b[i])) return false;
    }
    return true;
}
