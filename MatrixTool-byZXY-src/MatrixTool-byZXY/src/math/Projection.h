// 世界坐标 -> 屏幕坐标投影。
//
// 规范矩阵 M：行主序 4×4 float，v' = v · M（行向量右乘），v = [x, y, z, 1]。
//   NOTE（约定解耦）：配置里的“存储主序 order”和“乘法约定 mulSide”是两件独立的事，
//   二者都在 matrixmath::DecodeCanonicalMatrix 里处理完；本函数只接受已经规范化成
//   “行向量右乘”的 canonical 矩阵：
//     * 配置为 row_vector    → canonical 就是逻辑矩阵本身；
//     * 配置为 column_vector → canonical 是逻辑矩阵的转置（v · M^T ≡ M · v）。
//   因此这里不需要、也不应该再关心 order / mulSide。
//
//   clip.x = x*M[0][0] + y*M[1][0] + z*M[2][0] + 1*M[3][0]
//   clip.y = x*M[0][1] + y*M[1][1] + z*M[2][1] + 1*M[3][1]
//   clip.w = x*M[0][3] + y*M[1][3] + z*M[2][3] + 1*M[3][3]
//   （M[3][0..2] 是规范化后的平移分量；原始内存下标取决于 order × mulSide 的组合，
//     见 MatrixMath.h 的对照表与 TranslationRawIndices()）
//
// 透视除法与屏幕映射（X 向右、Y 向下，原点左上角）：
//   ndcX = clip.x / clip.w
//   ndcY = clip.y / clip.w
//   screenX = ndcX * 0.5 * width  + width  * 0.5
//   screenY = (1 - ndcY) * 0.5 * height
//   clip.w <= 0 表示点在相机平面或背后，不绘制。
//
// IMPORTANT（需求原文勘误）：
//   需求原文写作 “屏幕Y = (1 - clip.y/clip.w) * 0.5 * 高 + 高 * 0.5”。
//   多出的 “+ 高*0.5” 会让 ndcY=0（画面中心）落到屏幕底边 Y=高，且 ndcY=1 落到 0.5*高，
//   与“标准投影、Y 轴朝下”矛盾，属于笔误。本实现采用标准式 (1 - ndcY) * 0.5 * 高，
//   否则所有天线会系统性下移半屏，人工判定必然失败。详见方案“取舍分析”。
#pragma once

namespace projection {

struct ProjectionResult {
    bool wPositive = false;  // clip.w > 0（否则在相机背后，不绘制）
    bool finite = false;     // 中间与结果均为有限值
    double clipW = 0.0;
    double ndcX = 0.0;
    double ndcY = 0.0;
    double screenX = 0.0;
    double screenY = 0.0;

    bool visible() const { return wPositive && finite; }
};

ProjectionResult WorldToScreen(const float canonicalM[16], double worldX, double worldY, double worldZ,
                               double viewportWidth, double viewportHeight);

} // namespace projection
