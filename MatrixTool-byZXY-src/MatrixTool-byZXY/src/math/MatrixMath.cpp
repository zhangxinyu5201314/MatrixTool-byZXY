#include "math/MatrixMath.h"

#include <cfloat>
#include <cmath>
#include <cstring>

namespace matrixmath {

size_t ElementSize(MatrixElementType type) {
    return type == MatrixElementType::Float64 ? 8u : 4u;
}

size_t RawByteSize(const MatrixLayout& layout) {
    if (layout.rows <= 0 || layout.cols <= 0 || layout.rows > 64 || layout.cols > 64) return 0;
    const size_t count = static_cast<size_t>(layout.rows) * static_cast<size_t>(layout.cols);
    return count * ElementSize(layout.elementType);
}

bool ValidateLayout(const MatrixLayout& layout, std::wstring& error) {
    // 取舍说明：透视投影公式只对齐次 4×4 有定义。配置保留了 rows/cols 字段，
    // 但本轮除 4×4 之外都会在这里被拒绝并给出明确错误，而不是静默算错。
    if (layout.rows != 4 || layout.cols != 4) {
        error = L"本轮仅支持 4×4 投影矩阵（当前配置为 " + std::to_wstring(layout.rows) + L"×" +
                std::to_wstring(layout.cols) + L"）";
        return false;
    }
    // order 与 mulSide 必须各自是合法枚举；配置校验已检查，这里做防御性检查（例如未来插件传参）。
    if (layout.order != MatrixStorageOrder::RowMajor && layout.order != MatrixStorageOrder::ColumnMajor) {
        error = L"matrix.order 无效（仅支持 row_major / column_major）";
        return false;
    }
    if (layout.mulSide != MatrixMulSide::RowVector && layout.mulSide != MatrixMulSide::ColumnVector) {
        error = L"matrix.mulSide 无效（仅支持 row_vector / column_vector）";
        return false;
    }
    return true;
}

size_t RawElementIndex(int row, int col, MatrixStorageOrder order) {
    // 存储主序只影响“逻辑 (row, col) -> 原始元素序号”的映射，与乘法约定无关。
    return (order == MatrixStorageOrder::RowMajor) ? static_cast<size_t>(row * 4 + col)
                                                   : static_cast<size_t>(col * 4 + row);
}

bool TranslationRawIndices(const MatrixLayout& layout, int outIndices[3]) {
    if (outIndices == nullptr) return false;
    for (int i = 0; i < 3; ++i) {
        int row = 0;
        int col = 0;
        if (layout.mulSide == MatrixMulSide::ColumnVector) {
            // v' = M · v：平移在逻辑第 4 列（M[0..2][3]）。
            row = i;
            col = 3;
        } else {
            // v' = v · M：平移在逻辑第 4 行（M[3][0..2]）。
            row = 3;
            col = i;
        }
        outIndices[i] = static_cast<int>(RawElementIndex(row, col, layout.order));
    }
    return true;
}

bool HomogeneousRawIndices(const MatrixLayout& layout, int outIndices[4]) {
    if (outIndices == nullptr) return false;
    for (int i = 0; i < 4; ++i) {
        int row = 0;
        int col = 0;
        if (layout.mulSide == MatrixMulSide::ColumnVector) {
            // v' = M · v：w 取逻辑第 4 行的四个元素（依次乘 x, y, z, 1）。
            row = 3;
            col = i;
        } else {
            // v' = v · M：w 取逻辑第 4 列的四个元素（依次乘 x, y, z, 1）。
            row = i;
            col = 3;
        }
        outIndices[i] = static_cast<int>(RawElementIndex(row, col, layout.order));
    }
    return true;
}

bool DecodeCanonicalMatrix(const uint8_t* raw, size_t rawSize, const MatrixLayout& layout,
                           float canonical[16], std::wstring& error) {
    if (!ValidateLayout(layout, error)) return false;
    if (raw == nullptr) {
        error = L"矩阵原始数据为空";
        return false;
    }
    const size_t elemSize = ElementSize(layout.elementType);
    const size_t expected = 16u * elemSize;
    if (rawSize < expected) {
        error = L"矩阵缓冲区长度不足（需要 " + std::to_wstring(expected) + L" 字节，实际 " +
                std::to_wstring(rawSize) + L" 字节）";
        return false;
    }

    double logical[4][4] = {};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            // 主序只影响“内存下标 <-> 逻辑 (row, col)”的映射：
            //   行主序：mem[row * 4 + col]
            //   列主序：mem[col * 4 + row]（同一逻辑矩阵按列连续存放）
            const size_t memIndex = RawElementIndex(r, c, layout.order);
            const uint8_t* p = raw + memIndex * elemSize;
            double value = 0.0;
            if (layout.elementType == MatrixElementType::Float64) {
                double tmp = 0.0;
                std::memcpy(&tmp, p, sizeof(tmp));
                value = tmp;
            } else {
                float tmp = 0.0f;
                std::memcpy(&tmp, p, sizeof(tmp));
                value = static_cast<double>(tmp);
            }
            logical[r][c] = value;
        }
    }

    // ignoreLastRow：在转置之前，把【逻辑矩阵第 4 行】强制为 [0, 0, 0, 1]。
    //   row_vector    : 该行是平移行 → 平移清零；w 仍来自逻辑第 4 列（不保证为 1）。
    //   column_vector : 该行是 w 行   → w 强制为 1；平移（逻辑第 4 列）保持不变。
    // NOTE：放在有限性检查之前，被忽略的行即使含 NaN/Inf 垃圾也不会导致解码失败。
    if (layout.ignoreLastRow) {
        for (int c = 0; c < 4; ++c) logical[3][c] = (c == 3) ? 1.0 : 0.0;
    }

    // 乘法约定只在输出阶段体现：column_vector 时转置成行向量规范形（v · M^T ≡ M · v），
    // 使下游（Projection / SDK / AntennaValidator）只需实现 v' = v · M 一种乘法。
    const bool transpose = (layout.mulSide == MatrixMulSide::ColumnVector);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double v = logical[r][c];
            if (!std::isfinite(v) || std::fabs(v) > static_cast<double>(FLT_MAX)) {
                error = L"矩阵包含非有限值或超出 float32 范围的元素（逻辑位置 [" +
                        std::to_wstring(r) + L"][" + std::to_wstring(c) + L"]）";
                return false;
            }
            const int outIndex = transpose ? (c * 4 + r) : (r * 4 + c);
            canonical[outIndex] = static_cast<float>(v);
        }
    }
    return true;
}

} // namespace matrixmath
