// 矩阵读取与规范化：把目标进程里的原始字节，按配置换算成“规范 4×4 行主序 float 矩阵”（v' = v · M）。
//
// 两个互相独立的概念（IMPORTANT：不要把“存储顺序”和“乘法约定”混为一谈）：
//
//   1) order（存储主序，仅管内存排布）——16 个元素在内存里怎么摆：
//        row_major    : mem[r * 4 + c]
//        column_major : mem[c * 4 + r]（同一逻辑矩阵按列连续存放）
//
//   2) mulSide（乘法约定，仅管数学乘法侧）——齐次变换是行向量右乘还是列向量左乘：
//        row_vector    v' = v · M ：平移在逻辑第 4 行 (r=3, c=0..2)，w 取逻辑第 4 列 (c=3)；
//        column_vector v' = M · v ：平移在逻辑第 4 列 (r=0..2, c=3)，w 取逻辑第 4 行 (r=3)。
//
//   平移在内存中的下标由两者共同决定（原始元素序号 0..15）：
//        row_major    + row_vector    → 平移 @ 12, 13, 14
//        column_major + row_vector    → 平移 @ 3, 7, 11
//        row_major    + column_vector → 平移 @ 3, 7, 11
//        column_major + column_vector → 平移 @ 12, 13, 14
//   也就是说“平移在内存 12/13/14”既可能是 行主序+行向量，也可能是 列主序+列向量；
//   只切换 order 而不切换 mulSide，会把平移从错误的位置取出来（典型症状：怎么换候选都不对）。
//
// 规范化：为让投影、SDK 与内置 Validator 只处理一种乘法侧，解码阶段统一输出“行向量规范形”：
//        row_vector    → canonical[r][c] = M[r][c]
//        column_vector → canonical[r][c] = M[c][r]（转置；v · M^T ≡ M · v）
//
// ignoreLastRow（NOTE：旧版注释“w 恒为 1”只在列向量约定下成立，已更正）：
//   把【逻辑矩阵第 4 行（r=3）】强制为 [0, 0, 0, 1]，在任何转置之前执行。
//        row_vector    ：第 4 行是平移行 → 平移 (M[3][0..2]) 清零；w 仍取逻辑第 4 列，不一定恒为 1；
//        column_vector ：第 4 行是 w 行    → w 被强制为 1（透视项清零）；平移在逻辑第 4 列，保持不变。
//    若原始行是 NaN/Inf 垃圾，开启本开关后不会因被忽略的行而解码失败。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace matrixmath {

enum class MatrixElementType { Float32, Float64 };
enum class MatrixStorageOrder { RowMajor, ColumnMajor };   // 仅决定内存排布
enum class MatrixMulSide { RowVector, ColumnVector };      // 仅决定 v'=v·M 还是 v'=M·v

struct MatrixLayout {
    int rows = 4;
    int cols = 4;
    MatrixElementType elementType = MatrixElementType::Float32;
    MatrixStorageOrder order = MatrixStorageOrder::RowMajor;
    MatrixMulSide mulSide = MatrixMulSide::RowVector;
    bool ignoreLastRow = false;
};

size_t ElementSize(MatrixElementType type);

// rows * cols * elementSize；参数离谱时返回 0。
size_t RawByteSize(const MatrixLayout& layout);

// 投影语义要求 4×4；其他尺寸会被明确拒绝（见方案“取舍分析”）。
bool ValidateLayout(const MatrixLayout& layout, std::wstring& error);

// 逻辑位置 (row, col) 在原始内存中的“元素序号”0..15（与元素类型无关）。
size_t RawElementIndex(int row, int col, MatrixStorageOrder order);

// 平移三个分量（x/y/z 的平移项）在原始内存中的元素序号，共 3 个。
// 用于界面上提示“当前约定下平移从哪几个元素取”，便于人工核对。
bool TranslationRawIndices(const MatrixLayout& layout, int outIndices[3]);

// 齐次 w 的四个系数（依次乘 x, y, z, 1）在原始内存中的元素序号，共 4 个。
bool HomogeneousRawIndices(const MatrixLayout& layout, int outIndices[4]);

// raw 至少 rawSize 字节。成功时 canonical 为 16 个 float 的“行向量规范形”矩阵，
// 满足 v' = [x, y, z, 1] · canonical（行主序 m[row*4+col]）。
bool DecodeCanonicalMatrix(const uint8_t* raw, size_t rawSize, const MatrixLayout& layout,
                           float canonical[16], std::wstring& error);

} // namespace matrixmath
