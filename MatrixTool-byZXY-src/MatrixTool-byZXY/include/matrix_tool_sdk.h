// =============================================================================
//  matrix_tool_sdk.h  --  MatrixTool-byZXY 插件 SDK（v1.1：DLL 加载 / 内嵌签名 / 可选设置面板导出）
// -----------------------------------------------------------------------------
//  设计目标
//    1. 把“算法（Validator）”与“覆盖层渲染器”解耦：算法只产出图元，宿主负责画。
//    2. 所有跨边界结构体都带 structSize / sdkVersion，便于以后向后兼容地扩展字段。
//    3. 纯虚接口 IValidator 是 DLL 插件的入口；宿主内置的“天线算法”（AntennaValidator）
//       与第三方 DLL 插件实现同一接口。SDK v1.1 起宿主支持从 <exe目录>\plugins\*.dll 加载。
//
//  重要约定 / 已知限制（NOTE）
//    * 本头文件使用 C++ 虚接口。x86 下成员函数默认使用 thiscall，因此插件必须使用
//      与本 EXE 相同的编译器 ABI（建议 MSVC 同一工具集）构建；x64 下 ABI 统一。
//      若未来需要跨编译器/跨语言插件，可在 v2 增加纯 C 函数表包装层，本版不引入。
//    * 图元坐标单位为“投影空间像素”，原点在左上角，X 向右、Y 向下。
//    * 颜色为 0.0f ~ 1.0f 的直通 alpha（非预乘）；渲染器负责转成预乘 BGRA。
//    * 当前宿主只渲染 MT_PRIMITIVE_LINE；点/方框/文字字段已预留但会被宿主忽略。
//      插件算法需要的数据全部由宿主通过 Context 传入（插件可以自行创建线程，加载器不限制）。
//    * 必须导出的函数（宿主加载插件时按名字 GetProcAddress）：
//        extern "C" __declspec(dllexport) IValidator* MT_CALL MtCreateValidator(uint32_t hostSdkVersion);
//        extern "C" __declspec(dllexport) void       MT_CALL MtDestroyValidator(IValidator* validator);
//      MtCreateValidator 应在 hostSdkVersion 的主版本号不匹配时返回 nullptr。
//    * 可选导出的设置面板函数（SDK v1.1 预留 UI 扩展点；不导出则宿主忽略）：
//        extern "C" __declspec(dllexport) void* MT_CALL MtCreateSettingsPanel(void* parentHwnd, const MtHostServices* host);
//        extern "C" __declspec(dllexport) void  MT_CALL MtDestroySettingsPanel(void* panelHwnd);
//      parentHwnd 为宿主“设置”页插件容器窗口的 HWND（插件可在其中创建子控件，或返回自己的子窗口 HWND）；
//      返回 nullptr 表示不提供面板。切换活动插件/退出时宿主调用 MtDestroySettingsPanel(panelHwnd)
//      （若导出），随后销毁容器子窗口。host 指针仅在本次调用内有效。
//    * 官方插件签名（内嵌签名，单文件分发）：
//      宿主对每个 DLL 读取文件并校验尾部内嵌签名块（RSA-2048 / SHA-256 / PKCS#1 v1.5）：
//        [原始 DLL 字节（signedSize）] + [签名 256B][magic "MTSG"][version=1][signedSize u64][trailerSize=280][flags=0]
//      签名覆盖前 signedSize 字节；官方签名工具见 tools/mtsign/MTSign.cpp（genkey / sign / verify）。
//      验签通过=官方插件直接加载；未签名或验签失败=非官方插件，每次启动都会弹出风险确认框由用户选择。
// =============================================================================

#ifndef MATRIX_TOOL_SDK_H
#define MATRIX_TOOL_SDK_H

#include <stdint.h>
#include <stddef.h>

#define MT_SDK_VERSION_MAJOR 1u
#define MT_SDK_VERSION_MINOR 1u   // 1.1：宿主支持 DLL 加载、内嵌签名识别、可选设置面板导出、多线程插件
// 高 16 位主版本，低 16 位次版本。宿主只保证同主版本兼容。
#define MT_SDK_VERSION ((uint32_t)((MT_SDK_VERSION_MAJOR << 16) | MT_SDK_VERSION_MINOR))
// 接口 ABI 代号：修改 IValidator 虚表顺序或回调签名时必须递增。
#define MT_SDK_ABI_VERSION 1u

#if defined(_MSC_VER)
#  define MT_CALL __cdecl
#  define MT_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#  define MT_CALL
#  define MT_PLUGIN_EXPORT extern "C"
#endif

// -----------------------------------------------------------------------------
//  图元协议
// -----------------------------------------------------------------------------
enum MtPrimitiveType : uint32_t {
    MT_PRIMITIVE_LINE  = 1,   // 本轮唯一实现：线段
    MT_PRIMITIVE_POINT = 2,   // 预留，未实现
    MT_PRIMITIVE_RECT  = 3,   // 预留，未实现（方框）
    MT_PRIMITIVE_TEXT  = 4    // 预留，未实现（文字）
};

// 图元通用结构（v1）。字段解释随 type 不同：
//   LINE : (x1,y1)=起点，(x2,y2)=终点；r,g,b,a=颜色；thickness=线宽(像素)。
//   POINT: (x1,y1)=圆心；thickness 预留作直径；其余字段未使用。
//   RECT : (x1,y1)=左上角，(x2,y2)=右下角；radius=圆角半径(预留)；thickness=边框宽度。
//   TEXT : (x1,y1)=文字基线起点；height 预留作字号；text/textLength 指向 UTF-16 字符串，
//          字符串只需在 validate() 返回前保持有效，宿主 sink 会同步消费。
// 注：reserved 字段必须由插件清零，宿主保留未来解释权。
struct MtPrimitive {
    uint32_t structSize;      // 必须为 sizeof(MtPrimitive)，或未来扩展后的更大尺寸
    uint32_t type;            // MtPrimitiveType
    float x1;
    float y1;
    float x2;
    float y2;
    float r;                  // 0..1 直通 alpha
    float g;
    float b;
    float a;
    float thickness;          // 线段宽度（像素）
    uint32_t flags;           // 预留
    float height;             // 预留：点直径 / 文字字号等
    float radius;             // 预留：圆角
    uint32_t textLength;      // 预留：文字 UTF-16 码元数（不含结尾 0）
    const wchar_t* text;      // 预留：文字内容（未实现）
    uint32_t reserved[4];     // 预留
};

// 同步接收图元。push() 返回后宿主不再持有 primitives 指针，但 TEXT 指向的字符串
// 在 validate() 返回前必须保持有效。
struct MtPrimitiveSink {
    uint32_t structSize;      // sizeof(MtPrimitiveSink)
    void* userData;           // 宿主上下文，插件不得解引用
    void (MT_CALL *push)(void* userData, const MtPrimitive* primitives, uint32_t count);
};

// -----------------------------------------------------------------------------
//  Validator 输入
// -----------------------------------------------------------------------------
enum MtEntityFlags : uint32_t {
    MT_ENTITY_FLAG_NONE = 0,
    MT_ENTITY_FLAG_PARTIAL_SOURCE = 1u << 0  // 预留
};

struct MtEntity {
    uint32_t structSize;      // sizeof(MtEntity)
    uint32_t flags;           // MtEntityFlags
    double worldX;            // 世界坐标（由内存中的 float32 读入后提升为 double）
    double worldY;
    double worldZ;
    uint64_t sourceAddress;   // 该实体 X 分量在目标进程中的地址（用于调试/显示）
    uint32_t entityIndex;     // 宿主分配的顺序索引，从 0 开始
    uint32_t reserved;        // 必须清零
};

struct MtViewport {
    uint32_t structSize;      // sizeof(MtViewport)
    float width;              // 投影使用的屏幕宽（物理像素；可能来自手动覆盖）
    float height;             // 投影使用的屏幕高
    float dpiScale;           // 仅作提示，覆盖层坐标已是物理像素
    uint32_t reserved;        // 必须清零
};

// 宿主已按配置解码、换算成“规范 4×4 行主序”的矩阵。
// 规范形式：m[row * 4 + col]，满足 v' = v · M（行向量右乘），v = [x, y, z, 1]。
// NOTE（约定解耦）：配置里的“存储主序 order（row_major/column_major）”与
// “乘法约定 mulSide（row_vector: v'=v·M / column_vector: v'=M·v）”是两件独立的事；
// 二者都在宿主解码阶段处理完毕——mulSide=column_vector 时宿主已把逻辑矩阵转置，
// 因此插件收到的 m 永远是行向量形式，不需要也不应该再判断 order / mulSide。
struct MtProjection {
    uint32_t structSize;      // sizeof(MtProjection)
    uint32_t valid;           // 1=可用；0=矩阵无效（此时不应产出依赖投影的图元）
    float m[16];              // 规范 4×4 行主序；v' = [x,y,z,1] · M
    float viewportWidth;      // 与 MtViewport.width 相同（冗余，方便插件单独使用）
    float viewportHeight;
    float nearW;              // 裁剪阈值：clip.w <= nearW 视为相机后方（当前恒为 0）
};

// 算法唯一可见的宿主数据。不包含 GUI/配置/进程句柄。
struct MtValidatorContext {
    uint32_t structSize;      // sizeof(MtValidatorContext)
    uint32_t sdkVersion;      // 宿主编译期 MT_SDK_VERSION
    const MtEntity* entities; // 实体数组，仅在 validate() 调用期间有效
    uint32_t entityCount;
    uint32_t flags;           // 预留，必须为 0
    MtViewport viewport;
    MtProjection projection;
    uint64_t matrixAddress;   // 当前候选矩阵在目标进程中的绝对地址
    uint64_t timestampMs;     // 宿主单调时钟毫秒，仅作调试
};

// -----------------------------------------------------------------------------
//  Validator 元信息 / 宿主服务
// -----------------------------------------------------------------------------
struct MtPluginInfo {
    uint32_t structSize;      // sizeof(MtPluginInfo)
    uint32_t sdkVersion;      // 插件编译期 MT_SDK_VERSION
    uint32_t apiVersion;      // MT_SDK_ABI_VERSION
    uint32_t reserved0;
    wchar_t id[64];           // 稳定唯一标识，如 L"builtin.antenna"
    wchar_t name[128];        // 显示名
    wchar_t version[32];      // 插件版本，如 L"1.0.0"
    wchar_t reserved1[16];
};

enum MtLogLevel : int32_t {
    MT_LOG_INFO = 0,
    MT_LOG_WARNING = 1,
    MT_LOG_ERROR = 2
};

struct MtHostServices {
    uint32_t structSize;      // sizeof(MtHostServices)
    uint32_t hostSdkVersion;  // MT_SDK_VERSION
    void* hostContext;        // 宿主上下文，插件不得解引用
    // 可选日志回调；在 validate() 内应尽量少调用，避免拖慢渲染线程。
    void (MT_CALL *log)(void* hostContext, int32_t level, const wchar_t* message);
};

// -----------------------------------------------------------------------------
//  IValidator：未来 DLL 插件的纯虚入口；本轮由内置 AntennaValidator 实现
// -----------------------------------------------------------------------------
class IValidator {
public:
    virtual ~IValidator() {}

    // 填写元信息。返回 false 表示插件拒绝被宿主使用。
    virtual bool getInfo(MtPluginInfo* info) const = 0;

    // 宿主在加载后调用一次。errorBuffer 为 UTF-16 缓冲区，容量按 wchar_t 个数计。
    // host 指针仅在本次调用内保证有效；如需长期使用，插件应复制内容。
    virtual bool initialize(const MtHostServices* host, wchar_t* errorBuffer, uint32_t errorCapacityChars) = 0;

    // 每次刷新调用一次。实现必须是“纯函数式”的：只读 context，只通过 sink 输出图元。
    // 不要在这里 Sleep、弹窗、开进程句柄或保存 UI 状态。
    virtual void validate(const MtValidatorContext* context, const MtPrimitiveSink* sink) = 0;

    // 卸载前调用一次。之后宿主不再调用 validate()。
    virtual void shutdown() = 0;
};

// 只检查不会随指针宽度变化的布局；MtPrimitive 的精确尺寸随 x86/x64 变化（末尾有指针），
// 因此用下限检查并在 SDK 版本变更时人工核对。
#if defined(__cplusplus) && __cplusplus >= 201103L
static_assert(sizeof(MtEntity) == 48, "MtEntity 布局被意外改变，请递增 SDK 版本并更新文档");
static_assert(sizeof(MtPrimitive) >= 80, "MtPrimitive 布局被意外改变，请递增 SDK 版本并更新文档");
#endif

#endif // MATRIX_TOOL_SDK_H
