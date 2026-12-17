# MatrixTool-byZXY
QQ交流群：330864502
> 矩阵验证 + 屏幕叠加工具 · x64 Win32 原生 C++17（无 MFC / Qt）
>
> 当前版本：**v1.1.0**（2026-12-17） · 插件 SDK：**v1.1**（`MT_SDK_ABI_VERSION = 1`）

MatrixTool-byZXY 是一个“**矩阵验证 + 屏幕叠加**”工具：附加到目标进程（只读），读取内存中的 4×4 矩阵与实体坐标，按可配置的主序 / 乘法约定解码投影，由校验器（内置天线算法或 DLL 插件）产出图元，再用置顶、鼠标穿透的分层窗口把结果画到目标窗口上，肉眼比对即可判断哪个矩阵是正确的。

本软件以 **GPLv3** 发布，欢迎自由使用、修改与分发，同时欢迎你编写 DLL 插件扩展图元算法。

---

## 目录

- [功能特性](#功能特性)
- [技术栈](#技术栈)
- [快速开始](#快速开始)
  - [环境要求](#环境要求)
  - [构建](#构建)
  - [运行](#运行)
- [配置说明](#配置说明)
- [插件开发（DLL）](#插件开发dll)
  - [插件能做什么](#插件能做什么)
  - [三条硬边界](#三条硬边界)
  - [最小插件示例](#最小插件示例)
  - [构建你的插件](#构建你的插件)
  - [安装与加载](#安装与加载)
  - [官方签名（可选）](#官方签名可选)
- [项目结构](#项目结构)
- [架构与数据流](#架构与数据流)
- [日志与诊断](#日志与诊断)
- [常见问题](#常见问题)
- [许可](#许可)

---

## 功能特性

1. **CE 风格进程选择器**：应用程序 / 进程 / 窗口 三 Tab，按 PID 附加目标进程（**只读**）。
2. **候选矩阵地址列表**：支持导入 `.ct / .txt / .csv`，或手填地址；支持绝对地址与 `模块名+偏移`；支持 CT 表 XML 文本粘贴解析。
3. **灵活的矩阵解码**：可配置 `存储主序(order) × 乘法约定(mulSide) × 元素类型 × 忽略末行`，转置为规范行向量矩阵并做 `v' = v·M` 投影。
4. **校验器产出图元**：内置天线算法（`AntennaValidator`），或通过 DLL 插件实现自定义图元算法（当前支持线段 `MT_PRIMITIVE_LINE`）。
5. **屏幕叠加渲染**：置顶、鼠标穿透的分层窗口（`UpdateLayeredWindow` + GDI+ 抗锯齿）绘制到目标窗口客户区。
6. **热键比对**：组内 ←/→、组间 ↑/↓、F8 锁定，快速切换候选矩阵肉眼比对。
7. **DLL 插件系统**：启动时扫描插件目录，内嵌 RSA 签名识别官方 / 非官方插件，设置页支持活动插件热切换与可选设置面板。
8. **完善的诊断**：三层日志、判死证据、规则归因与安全自动修复，便于事后排查。

> 边界声明：本工具**只读取**目标进程内存，**绝不**写入目标内存、注入代码或修改矩阵 / 地址。

---

## 技术栈

| 项 | 说明 |
|---|---|
| 语言标准 | C++17，MSVC `/W4 /permissive- /utf-8 /EHsc` |
| 窗口库 | 纯 Win32 API（`user32/gdi32/gdiplus/comctl32/comdlg32/shell32/ole32/advapi32`）；插件验签 / 签名用 Windows CNG（`bcrypt`） |
| 构建 | CMake ≥ 3.20；已用 VS 2026（MSVC 14.52）+ `Visual Studio 18 2026` 生成器验证；目标：主程序 `MatrixTool-byZXY`、签名工具 `MTSign` |
| 位宽 | 主目标 x64；源码保留 x86 分支，发布 / 验证均 x64 |
| 产物 | `MatrixTool-byZXY.exe`（WIN32 GUI 子系统，嵌入清单：Common Controls v6、PerMonitorV2 DPI、asInvoker） |
| 第三方依赖 | 无（JSON、ZIP、日志、进程枚举全部自写） |
| 线程模型 | 单进程、单 UI 线程 |

---

## 快速开始

### 环境要求

- Windows 10/11 x64；
- Visual Studio 2026（`Visual Studio 18 2026` 生成器）或 VS 2022（生成器名换成 `Visual Studio 17 2022`）；
- CMake ≥ 3.20（可用 VS 自带：`Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`）；
- Windows SDK 10.0.19041 及以上（`_WIN32_WINNT=0x0A00`）。

### 构建

```bat
cd MatrixTool-byZXY
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release --parallel
:: 产物：build\Release\MatrixTool-byZXY.exe
```

> 使用 VS 2022 时把生成器换成 `-G "Visual Studio 17 2022"`。
> 新增源文件只需加入 `CMakeLists.txt` 中的 `MATRIXTOOL_SOURCES`；头文件搜索路径已包含 `include/` 与 `src/`。

### 运行

```
MatrixTool-byZXY.exe [--config <path>] [-c <path>] [--config=<path>]
```

- 不带 `--config` 时默认配置路径：`%APPDATA%\MatrixTool-byZXY\config.json`
  （依次回退：`%APPDATA%` → EXE 目录 `config.json`）。
- 启动若非管理员：弹框询问是否 `runas` 提权重启（带同一 `--config`）；拒绝后仍以受限权限运行（部分进程无法打开）。
- 配置目录 / 文件 / 字段异常时自动修复并弹一次汇总提示；首次运行生成默认 `config.json`。

---

## 配置说明

完整字段示例见 `config.example.json`。下表为常用字段（`matrix.*` / `process.*` 之外的字段可在 UI 三页编辑并“应用”）：

| 键 | 类型 / 取值 | 默认 | 说明 |
|---|---|---|---|
| `matrix.rows` / `matrix.cols` | int | 4 / 4 | 当前仅接受 4×4 |
| `matrix.elementType` | `float32` / `float64` | `float32` | 原始矩阵元素类型 |
| `matrix.order` | `row_major` / `column_major` | `row_major` | **存储主序**：16 元素内存排布 |
| `matrix.mulSide` | `row_vector` / `column_vector` | `row_vector` | **乘法约定**：`v'=v·M` 或 `v'=M·v`（与主序独立） |
| `matrix.ignoreLastRow` | bool | false | 逻辑末行强制 `[0,0,0,1]` |
| `entity.offset.x/y/z` | 十六进制字符串 | `0x0/0x4/0x8` | 坐标 X/Y/Z 相对实体基址偏移 |
| `entity.stride` | 十六进制字符串 | `0x2C` | 实体数组步长（字节） |
| `entity.sources[]` | 数组 | 示例 2 项 | `{ "mode": "single"\|"array", "address": "...", "count": N }` |
| `screen.auto` | bool | true | true 用目标客户区实时宽高；false 用手动 `width/height` |
| `overlay.lineColor.r/g/b/a` | 0..255 | 255/64/64/230 | 线颜色（a 为直通 alpha，传给插件归一化到 0..1） |
| `overlay.thickness` | double | 2.0 | 线宽（像素） |
| `overlay.refreshIntervalMs` | int | 16 | tick 周期（毫秒），约 60Hz |
| `hotkeys.previous/next` | 键名 | `Left`/`Right` | 组内上一个 / 下一个候选 |
| `hotkeys.prevGroup/nextGroup` | 键名 | `Up`/`Down` | 上一组 / 下一组 |
| `hotkeys.toggleLock` | 键名 | `F8` | 锁定 / 解锁当前矩阵 |
| `candidates.addresses` | string[] | 示例 2 项 | 候选地址（十六进制绝对 或 `模块名+偏移`） |
| `plugin.enabled` | bool | true | 是否扫描加载插件；false 时仅用内置校验器 |
| `plugin.active` | string | `"builtin.antenna"` | 活动校验器 id：内置或 DLL 的 `getInfo().id` |
| `plugin.extraDir` | string | `""` | 额外插件目录（相对 EXE 目录或绝对路径） |

**地址语法**（`memory::ParseAddressSpec`）：

- 纯十六进制绝对地址：`1D100119400`、`0x7FF6A1B2C3D4`；
- 模块名 + 偏移：`game.exe+1A2B3C`、`game.exe + 0x1A2B3C`、`"game.exe"+1A2B3C`；
- 不支持多级指针（`[addr]+off` 会明确报错）。

---

## 插件开发（DLL）

插件 SDK 头文件：`include/matrix_tool_sdk.h`（**唯一的跨边界头文件**）。
内置 `AntennaValidator` 与 DLL 插件实现同一个 `IValidator` 接口，可直接参考 `src/algorithm/AntennaValidator.*` 作为插件模板。

### 插件能做什么

- 实现自定义图元算法：只读 `MtValidatorContext`，向 `MtPrimitiveSink` 推送图元（当前仅线段）；
- 可选导出设置面板（`MtCreateSettingsPanel`），挂载到主窗口“设置”页插件分组；
- 宿主加载器**只负责加载 / 调用 /  uninstall（`validate` 用 SEH 保护）/ 卸载**，**不检查、不限制**插件行为（弹窗、进程句柄、多线程、I/O 均不拦截）。

### 三条硬边界

改插件 / 改宿主前务必知道：

1. **算法只产出图元**：`validate()` 只读上下文、只推图元；不接触窗口、GDI+、配置、进程句柄。
2. **内存读取集中**：全工程只有 `MemoryReader.cpp` 调用 `OpenProcess`。
3. **插件接口是唯一扩展点**：换插件不改主流程；加载器只做加载 / 调用 / 卸载。

### 最小插件示例

```cpp
// my_validator.cpp  ——  实现 IValidator 并导出
#include "matrix_tool_sdk.h"
#include <vector>

class MyValidator : public IValidator {
public:
    const MtValidatorInfo& getInfo() const override {
        static MtValidatorInfo info{};
        info.id      = "my.demo";
        info.name    = "My Demo Validator";
        info.version = "1.0.0";
        return info;
    }
    void initialize(const MtValidatorHost* host) override { (void)host; }
    void shutdown() override {}
    void validate(const MtValidatorContext* ctx, MtPrimitiveSink* sink) override {
        if (!ctx || !sink) return;
        // 读取 ctx，计算图元，推送到 sink（当前仅支持线段 MT_PRIMITIVE_LINE）
        // sink->pushLine(...);
    }
};

extern "C" __declspec(dllexport) IValidator* MtCreateValidator() { return new MyValidator(); }
extern "C" __declspec(dllexport) void        MtDestroyValidator(IValidator* p) { delete p; }
// 可选：extern "C" __declspec(dllexport) HWND MtCreateSettingsPanel(HWND parent, RECT rc);
```

### 构建你的插件

- 编译为 **x64 DLL**，C++17；
- include 路径指向 `include/`，`#include "matrix_tool_sdk.h"`；
- 导出 `MtCreateValidator` 与 `MtDestroyValidator`（C 链接）；`getInfo().id` 需全局唯一（重复时先加载者生效）。

### 安装与加载

1. 把 DLL 放到 **`<exe目录>\plugins\*.dll`**，或在配置里设置 `plugin.extraDir`；
2. 确保 `plugin.enabled = true`；
3. 启动工具（插件启动时一次性加载，替换 DLL 需重启工具）；
4. 在“设置”页“当前插件”下拉框热切换活动插件；顶部状态条显示 `插件已加载 · X官方 · Y第三方`。

> 未签名 / 验签失败的插件视为**非官方插件**，每次启动弹窗确认（默认拒绝，可“继续加载 / 拒绝加载”），不记忆选择。

### 官方签名（可选）

官方插件使用“内嵌签名”：签名块尾随在 DLL 文件末尾（RSA-2048 / SHA-256 / PKCS#1 v1.5），宿主内置公钥验签，验签通过直接加载、不再弹窗。签名工具见 `tools/mtsign/MTSign.cpp`（`genkey / sign / verify`）。

---

## 项目结构

```
MatrixTool-byZXY/
├─ CMakeLists.txt                       # 构建脚本（x64 GUI 可执行文件）
├─ config.example.json                  # 全字段配置示例
├─ include/
│  └─ matrix_tool_sdk.h                 # 插件 SDK v1.1（唯一的跨边界头文件）
├─ tools/
│  └─ mtsign/MTSign.cpp                 # 官方插件内嵌签名工具（genkey / sign / verify）
├─ examples/                            # 候选地址导入示例、进程黑名单格式示例
├─ docs/                                # 01..05 需求与方案文档
└─ src/
   ├─ main.cpp                          # wWinMain：DPI、--config、提权、日志、消息循环
   ├─ common/                           # 基础设施（StringUtil/FileUtil/Json/Logger/ErrorAnalyzer…）
   ├─ config/Config.*                   # 配置结构、校验、修复、序列化
   ├─ math/                             # 纯数学（MatrixMath 解码 / Projection 投影）
   ├─ mem/                              # 目标进程相关（MemoryReader/AddressResolver/…）
   ├─ candidates/CandidateManager.*     # 候选列表：分组、循环、锁定
   ├─ algorithm/                        # 校验器与图元收集（AntennaValidator / PrimitiveCollector）
   ├─ render/OverlayWindow.*            # 分层置顶穿透窗口 + GDI+ 画线
   ├─ input/HotkeyManager.*             # 全局热键（低级钩子）
   ├─ app/                              # AppController 业务总控 + IAppUi 回调
   ├─ plugin/                           # PluginManager / PluginSignature / OfficialPublicKey
   └─ ui/                               # MainWindow 与各类对话框
```

---

## 架构与数据流

```
main
 └─ ui (MainWindow / 各类对话框)
     └─ app (AppController, IAppUi)
         ├─ config / candidates
         ├─ math (MatrixMath, Projection)
         ├─ mem (MemoryReader 唯一 OpenProcess / AddressResolver / …)
         ├─ algorithm (AntennaValidator : IValidator, PrimitiveCollector)   ← 插件边界
         ├─ render (OverlayWindow)
         ├─ input (HotkeyManager)
         └─ common (Logger, ErrorAnalyzer, …)
```

**每帧 tick**：读内存 → 解码矩阵 → 投影 → `validate()`（SEH 保护）→ collector 收集图元 → render 渲染。

- `algorithm` 只依赖 SDK 头与 `math/Projection.h`，不依赖 app/ui/mem/render；
- `render` 只消费 `std::vector<MtPrimitive>`（LINE）；
- `app` 不 include 任何 `ui/*`，仅通过 `IAppUi` 回调通知窗口。

---

## 日志与诊断

日志统一落盘到 **EXE 所在目录** `logs/`：

```
<exe目录>/logs/
├─ full.log             # 第 1 层完整日志（5MB 滚动，每次启动重置）
├─ actions.log          # 第 2 层用户动作日志（带事件 ID，跨启动保留）
└─ errors/
   └─ 快照_YYYYMMDD-HHMMSS-mmm.log   # 第 3 层错误快照（>200 份清理最旧）
```

主窗口底部提供“日志 / 最近错误…”入口：查看快照、打开日志目录、导出 `<exe目录>` 外的 ZIP 包。
插件相关日志来源标记为 `PLUGIN`（签名校验、确认结果、加载 / 卸载、热切换、SEH 捕获的崩溃等）。

---

## 常见问题

| 现象 | 排查 |
|---|---|
| 选进程后附加失败 | 看 `full.log` 的 `OpenProcess` / `特权` 记录与 `errors/` 快照；尝试管理员运行 |
| 覆盖层不出来 | 目标窗口是否最小化、是否独占全屏（独占全屏会盖住分层窗口，请改无边框 / 窗口化） |
| 天线位置整体偏移 / 上下颠倒 | 核对 `order × mulSide`、投影宽高自动 / 手动、矩阵是否为目标实际使用的矩阵 |
| 模块切换后地址解析失败 | `模块+偏移` 共用“模块”下拉框所选模块基址，勿混用不同模块的偏移地址 |
| 进程选择器看不到某进程 | 位数列 `?` 多为受保护进程；确认权限，必要时管理员运行 |
| 插件没被加载 / 第三方为 0 | 看 `full.log` 的 `PLUGIN` 记录（文件位置、签名 / 确认、导出 / 版本 / 初始化失败原因）；`plugin.enabled` 是否为 true |
| 非官方插件每次启动都弹窗 | 设计如此，不记忆选择；用 `MTSign sign` 加内嵌签名后不再弹窗 |
| 修改插件后仍按旧逻辑运行 | 插件启动时一次性加载，替换 DLL 需重启工具 |
| 设置页没有插件设置面板 | 插件未导出 `MtCreateSettingsPanel` 或返回 nullptr |

---

## 许可

本项目以 **GNU General Public License v3.0 (GPLv3)** 发布。

你可以自由地运行、学习、修改和分发本软件，但分发时须遵守 GPLv3 的条款：衍生作品同样必须以 GPLv3 开源，并保留版权与许可声明。完整许可文本见仓库中的 [LICENSE](./LICENSE) 文件，或访问 <https://www.gnu.org/licenses/gpl-3.0.html>。

> 说明：插件 SDK 头 `include/matrix_tool_sdk.h` 是本项目的一部分，同样受 GPLv3 约束。你编写的插件若链接 / 依赖本项目接口，其分发亦应遵循 GPLv3。

---

## 致谢

- 进程选择器、日志归因、自动修复等设计详见 `docs/01..04` 文档；
- 插件 ABI 与加载器设计详见 `docs/05-开发文档与DLL插件指南.md`。
