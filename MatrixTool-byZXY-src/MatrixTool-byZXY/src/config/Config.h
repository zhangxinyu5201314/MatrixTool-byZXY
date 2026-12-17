// 全部持久化配置的 schema、默认值、校验与 JSON 读写。
// 默认配置文件：%APPDATA%\MatrixTool-byZXY\config.json（首次运行自动生成）。
#pragma once

#include "math/MatrixMath.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mtcfg {

constexpr int kConfigVersion = 1;
constexpr size_t kCandidateGroupSize = 10;   // 候选矩阵每 10 个一组
constexpr int kDefaultStride = 0x2C;         // 实体数组默认 stride
constexpr int kMaxEntityCountPerSource = 4096;
constexpr uint32_t kMaxEntitySpanBytes = 16u * 1024u * 1024u; // 数组源单次块读上限

struct ProcessConfig {
    std::wstring processName = L"game.exe";
    std::wstring moduleName = L"game.exe";
};

struct EntitySourceConfig {
    bool isArray = false;     // false: 单个实体基址；true: 实体数组（起始地址 + 数量 + stride）
    std::wstring address;     // 绝对十六进制地址 或 模块名+偏移
    int count = 1;            // 仅数组模式使用；单个模式恒为 1
};

struct EntityConfig {
    uint32_t offsetX = 0x0;   // 坐标结构体：X/Y/Z 各 float32，连续存放
    uint32_t offsetY = 0x4;
    uint32_t offsetZ = 0x8;
    uint32_t stride = static_cast<uint32_t>(kDefaultStride);
    std::vector<EntitySourceConfig> sources; // 配置里的“实体地址列表”
};

struct ScreenConfig {
    bool autoSize = true;     // true: 实时使用目标窗口客户区宽高；false: 用 width/height
    int width = 1920;
    int height = 1080;
};

struct ColorConfig {
    int r = 255;
    int g = 64;
    int b = 64;
    int a = 230;              // 0..255 直通 alpha
};

struct OverlayConfig {
    ColorConfig lineColor;
    double thickness = 2.0;   // 像素
    int refreshIntervalMs = 16;
};

struct HotkeyConfig {
    bool enabled = true;
    std::wstring previous = L"Left";       // 当前组内上一个
    std::wstring next = L"Right";          // 当前组内下一个
    std::wstring prevGroup = L"Up";        // 上一组
    std::wstring nextGroup = L"Down";      // 下一组
    std::wstring toggleLock = L"F8";       // 锁定/解锁当前矩阵（设计说明见方案）
};

struct CaptureConfig {
    std::wstring method = L"wgc";          // "wgc"（优先）/ "bitblt"（回退）；本轮仅预留，不采集
};

struct ImportConfig {
    bool ctPreferRealAddress = true;
    int csvAddressColumn = 0;              // 0-based
    std::wstring lastFilePath;
};

struct CandidatesConfig {
    std::vector<std::wstring> addresses;
    int activeIndex = 0;
};

// 界面状态（不属于业务，但属于“全量配置持久化”的一部分）。
struct UiConfig {
    int pickerLastTab = 0;   // 进程选择器上次所在 Tab：0=应用程序 1=进程 2=窗口（校验 0..2）
};

// DLL 插件加载配置（旧配置缺省 plugin 段时全部取默认值，不产生警告）。
struct PluginConfig {
    bool enabled = true;                          // true: 扫描 <exe目录>\plugins 与 extraDir；false: 只使用内置校验器
    std::wstring active = L"builtin.antenna";     // 当前活动校验器 id：内置 "builtin.antenna" 或已加载 DLL 的 getInfo().id
    std::wstring extraDir;                        // 额外插件目录（可空；相对路径相对 EXE 所在目录）
};

struct Config {
    int configVersion = kConfigVersion;
    ProcessConfig process;
    matrixmath::MatrixLayout matrix;
    EntityConfig entity;
    ScreenConfig screen;
    OverlayConfig overlay;
    HotkeyConfig hotkeys;
    CaptureConfig capture;
    ImportConfig import;
    CandidatesConfig candidates;
    UiConfig ui;
    PluginConfig plugin;
};

// 结构与取值范围校验（不校验模块是否能解析、热键字母是否合法——那需要运行期上下文）。
bool ValidateConfig(const Config& cfg, std::wstring& error);

// 默认路径：%APPDATA%\MatrixTool-byZXY\config.json；失败时退回 EXE 所在目录。
std::wstring DefaultConfigPath();

enum class LoadStatus {
    Loaded,              // 成功读取并校验
    CreatedDefault,      // 首次运行：已写出默认配置
    InvalidUsedDefaults  // 读取/解析/校验失败：本次使用默认配置，原文件未覆盖
};

struct LoadResult {
    LoadStatus status = LoadStatus::Loaded;
    std::wstring message;
    std::vector<std::wstring> warnings;
    // 细分原因（供日志证据与规则归因/自动修复使用；不改变 status 的原有语义）：
    bool fileMissing = false;          // 首次运行：配置文件不存在
    bool readFailed = false;           // 文件读取失败
    bool parseOrValidateFailed = false; // JSON 解析失败或校验失败
};

// 读取配置；文件不存在时生成默认配置（CreateDirectory + 原子写入）。
LoadResult LoadOrCreate(const std::wstring& path, Config& out);

// 安全自动修复（只动本工具自己的配置文件，符合“自动修复只针对工具自身配置/权限/目录”的边界）：
//   1) 原文件存在则先备份为 <path>.bak（config.bak）；备份写失败则中止，不覆盖原文件；
//   2) 逐字段容错：JSON 能解析时坏字段回退默认值、其余字段保留；解析/校验失败则用默认配置重建；
//   3) 原子写回规范化后的修正版。
// 返回 true 表示修复后的配置已写回且 out 可用；hadBackup/backupPath 输出备份信息；warnings 输出修复说明。
bool RepairConfigFile(const std::wstring& path, Config& out, std::wstring& backupPath,
                      std::vector<std::wstring>& warnings, std::wstring& error, bool& hadBackup);

// 原子写入（先写 .tmp 再替换）。
bool Save(const std::wstring& path, const Config& cfg, std::wstring& error);

std::string Serialize(const Config& cfg);
// 解析 JSON 文本；字段级类型错误会写入 warnings 并退回该字段默认值。
bool Deserialize(const std::string& json, Config& out, std::wstring& error, std::vector<std::wstring>& warnings);

} // namespace mtcfg
