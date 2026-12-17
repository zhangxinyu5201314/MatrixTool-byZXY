#include "math/Projection.h"

#include <cmath>

namespace projection {

ProjectionResult WorldToScreen(const float canonicalM[16], double worldX, double worldY, double worldZ,
                               double viewportWidth, double viewportHeight) {
    ProjectionResult r;
    if (canonicalM == nullptr || !(viewportWidth > 0.0) || !(viewportHeight > 0.0)) return r;

    const double v[4] = {worldX, worldY, worldZ, 1.0};
    double clip[4] = {0.0, 0.0, 0.0, 0.0};

    // 行向量右乘：clip[j] = Σ_i v[i] * M[i][j]。M 为规范行主序 float。
    for (int j = 0; j < 4; ++j) {
        double sum = 0.0;
        for (int i = 0; i < 4; ++i) {
            sum += v[i] * static_cast<double>(canonicalM[i * 4 + j]);
        }
        clip[j] = sum;
        if (!std::isfinite(clip[j])) return r;
    }

    r.clipW = clip[3];
    // w <= 0：相机平面或相机背后的点，按需求不绘制；NaN 也会在这里被排除（比较为 false）。
    if (!(clip[3] > 0.0)) {
        r.wPositive = false;
        return r;
    }
    r.wPositive = true;

    r.ndcX = clip[0] / clip[3];
    r.ndcY = clip[1] / clip[3];
    // 标准 X 映射。
    r.screenX = r.ndcX * 0.5 * viewportWidth + viewportWidth * 0.5;
    // 标准 Y 映射（Y 轴朝下）。没有额外的 + height*0.5，见 Projection.h 勘误说明。
    r.screenY = (1.0 - r.ndcY) * 0.5 * viewportHeight;

    r.finite = std::isfinite(r.ndcX) && std::isfinite(r.ndcY) && std::isfinite(r.screenX) &&
               std::isfinite(r.screenY);
    return r;
}

} // namespace projection
