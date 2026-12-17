#include "config/Config.h"
#include "common/FileUtil.h"
#include "common/Json.h"
#include "common/StringUtil.h"
#include "common/WinCommon.h"

#include <algorithm>
#include <cmath>
#include <knownfolders.h>
#include <limits>

namespace mtcfg {

namespace {

void AddWarn(std::vector<std::wstring>& warnings, const std::wstring& message) {
    if (warnings.size() < 128) warnings.push_back(message);
}

const JsonValue* GetObjectField(const JsonValue& parent, const char* key, const std::wstring& label,
                                std::vector<std::wstring>& warnings) {
    if (!parent.isObject()) return nullptr;
    const JsonValue* v = parent.find(key);
    if (v == nullptr || v->isNull()) return nullptr;
    if (!v->isObject()) {
        AddWarn(warnings, label + L" 应为 JSON 对象，已使用默认值");
        return nullptr;
    }
    return v;
}

std::wstring ReadString(const JsonValue* obj, const char* key, const std::wstring& def,
                        const std::wstring& label, std::vector<std::wstring>& warnings) {
    if (obj == nullptr || !obj->isObject()) return def;
    const JsonValue* v = obj->find(key);
    if (v == nullptr || v->isNull()) return def;
    if (!v->isString()) {
        AddWarn(warnings, label + L" 应为字符串，已使用默认值");
        return def;
    }
    bool ok = false;
    const std::wstring s = util::Utf8ToWide(v->asString(), &ok);
    if (!ok) {
        AddWarn(warnings, label + L" 不是有效的 UTF-8 字符串，已使用默认值");
        return def;
    }
    return s;
}

bool ReadBool(const JsonValue* obj, const char* key, bool def, const std::wstring& label,
              std::vector<std::wstring>& warnings) {
    if (obj == nullptr || !obj->isObject()) return def;
    const JsonValue* v = obj->find(key);
    if (v == nullptr || v->isNull()) return def;
    if (!v->isBool()) {
        AddWarn(warnings, label + L" 应为 true/false，已使用默认值");
        return def;
    }
    return v->asBool();
}

double ReadDouble(const JsonValue* obj, const char* key, double def, const std::wstring& label,
                  std::vector<std::wstring>& warnings) {
    if (obj == nullptr || !obj->isObject()) return def;
    const JsonValue* v = obj->find(key);
    if (v == nullptr || v->isNull()) return def;
    double d = 0.0;
    if (v->isNumber()) {
        d = v->asNumber();
    } else if (v->isString() && util::ParseDoubleDec(util::Utf8ToWide(v->asString()), d)) {
        // 允许 "2.0" 这类字符串，方便手工编辑
    } else {
        AddWarn(warnings, label + L" 应为数字，已使用默认值");
        return def;
    }
    if (!std::isfinite(d)) {
        AddWarn(warnings, label + L" 不是有限数字，已使用默认值");
        return def;
    }
    return d;
}

int ReadInt(const JsonValue* obj, const char* key, int def, const std::wstring& label,
            std::vector<std::wstring>& warnings) {
    if (obj == nullptr || !obj->isObject()) return def;
    const JsonValue* v = obj->find(key);
    if (v == nullptr || v->isNull()) return def;
    double d = 0.0;
    if (v->isNumber()) {
        d = v->asNumber();
    } else if (v->isString()) {
        int parsed = 0;
        if (util::ParseIntDec(util::Utf8ToWide(v->asString()), parsed)) return parsed;
        AddWarn(warnings, label + L" 不是有效的十进制整数，已使用默认值");
        return def;
    } else {
        AddWarn(warnings, label + L" 应为整数，已使用默认值");
        return def;
    }
    if (!std::isfinite(d) || std::floor(d) != d || d < static_cast<double>(std::numeric_limits<int>::min()) ||
        d > static_cast<double>(std::numeric_limits<int>::max())) {
        AddWarn(warnings, label + L" 应为 32 位整数，已使用默认值");
        return def;
    }
    return static_cast<int>(d);
}

// 偏移/stride 支持 JSON 数字或 "0x2C" 十六进制字符串。
uint64_t ReadUIntFlex(const JsonValue* obj, const char* key, uint64_t def, const std::wstring& label,
                      std::vector<std::wstring>& warnings) {
    if (obj == nullptr || !obj->isObject()) return def;
    const JsonValue* v = obj->find(key);
    if (v == nullptr || v->isNull()) return def;
    if (v->isString()) {
        uint64_t parsed = 0;
        if (util::ParseUInt64Number(util::Utf8ToWide(v->asString()), parsed)) return parsed;
        AddWarn(warnings, label + L" 不是有效的非负整数/0x 十六进制数，已使用默认值");
        return def;
    }
    if (!v->isNumber()) {
        AddWarn(warnings, label + L" 应为整数或十六进制字符串，已使用默认值");
        return def;
    }
    const double d = v->asNumber();
    if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d || d > 9007199254740991.0) {
        AddWarn(warnings, label + L" 应为非负整数，已使用默认值");
        return def;
    }
    return static_cast<uint64_t>(d);
}

uint32_t ReadUInt32Flex(const JsonValue* obj, const char* key, uint32_t def, const std::wstring& label,
                        std::vector<std::wstring>& warnings) {
    const uint64_t v = ReadUIntFlex(obj, key, static_cast<uint64_t>(def), label, warnings);
    if (v > 0xFFFFFFFFull) {
        AddWarn(warnings, label + L" 超出 32 位无符号范围，已使用默认值");
        return def;
    }
    return static_cast<uint32_t>(v);
}

} // namespace

bool ValidateConfig(const Config& cfg, std::wstring& error) {
    if (cfg.configVersion != kConfigVersion) {
        error = L"不支持的配置版本 " + std::to_wstring(cfg.configVersion) + L"（当前仅支持 " +
                std::to_wstring(kConfigVersion) + L"）";
        return false;
    }
    // 尺寸字段允许 1..8 以便未来扩展；本轮投影在 MatrixMath::ValidateLayout 中强制 4×4。
    if (cfg.matrix.rows < 1 || cfg.matrix.rows > 8 || cfg.matrix.cols < 1 || cfg.matrix.cols > 8) {
        error = L"matrix.rows / matrix.cols 必须在 1..8 之间";
        return false;
    }
    if (cfg.matrix.elementType != matrixmath::MatrixElementType::Float32 &&
        cfg.matrix.elementType != matrixmath::MatrixElementType::Float64) {
        error = L"matrix.elementType 无效";
        return false;
    }
    if (cfg.matrix.order != matrixmath::MatrixStorageOrder::RowMajor &&
        cfg.matrix.order != matrixmath::MatrixStorageOrder::ColumnMajor) {
        error = L"matrix.order 无效";
        return false;
    }
    // mulSide 与 order 独立：order 管内存排布，mulSide 管 v'=v·M 还是 v'=M·v。
    if (cfg.matrix.mulSide != matrixmath::MatrixMulSide::RowVector &&
        cfg.matrix.mulSide != matrixmath::MatrixMulSide::ColumnVector) {
        error = L"matrix.mulSide 无效";
        return false;
    }

    const EntityConfig& e = cfg.entity;
    if (e.offsetX > 0xFFFFu || e.offsetY > 0xFFFFu || e.offsetZ > 0xFFFFu) {
        error = L"entity.offset.x/y/z 不能超过 0xFFFF";
        return false;
    }
    if (e.stride < 1u || e.stride > 0x100000u) {
        error = L"entity.stride 必须在 1..0x100000 之间";
        return false;
    }
    if (e.sources.size() > 256) {
        error = L"实体坐标源过多（上限 256 个）";
        return false;
    }
    const uint32_t maxOff = std::max({e.offsetX, e.offsetY, e.offsetZ});
    const uint32_t minOff = std::min({e.offsetX, e.offsetY, e.offsetZ});
    for (size_t i = 0; i < e.sources.size(); ++i) {
        const EntitySourceConfig& s = e.sources[i];
        const std::wstring label = L"第 " + std::to_wstring(i + 1) + L" 个实体坐标源";
        if (util::Trim(s.address).empty()) {
            error = label + L"的地址为空";
            return false;
        }
        if (s.isArray) {
            if (s.count < 1 || s.count > kMaxEntityCountPerSource) {
                error = label + L"的数量必须在 1.." + std::to_wstring(kMaxEntityCountPerSource) + L" 之间";
                return false;
            }
            if (static_cast<uint64_t>(maxOff) + 4u > e.stride) {
                error = label + L"是实体数组，但 entity.stride (0x" + util::Hex(e.stride, false) +
                        L") 小于坐标最大偏移+4 (0x" + util::Hex(static_cast<uint64_t>(maxOff) + 4u, false) + L")";
                return false;
            }
            const uint64_t span = static_cast<uint64_t>(s.count - 1) * e.stride +
                                  (static_cast<uint64_t>(maxOff) + 4u - minOff);
            if (span > kMaxEntitySpanBytes) {
                error = label + L"的读取范围（" + std::to_wstring(span) +
                        L" 字节）超过单次块读上限 16MB，请减小数量或 stride";
                return false;
            }
        }
    }

    if (cfg.screen.width < 1 || cfg.screen.width > 32768 || cfg.screen.height < 1 || cfg.screen.height > 32768) {
        error = L"screen.width / screen.height 必须在 1..32768 之间";
        return false;
    }
    const ColorConfig& c = cfg.overlay.lineColor;
    if (c.r < 0 || c.r > 255 || c.g < 0 || c.g > 255 || c.b < 0 || c.b > 255 || c.a < 0 || c.a > 255) {
        error = L"overlay.lineColor 的 R/G/B/A 必须在 0..255 之间";
        return false;
    }
    if (!std::isfinite(cfg.overlay.thickness) || cfg.overlay.thickness < 0.5 || cfg.overlay.thickness > 32.0) {
        error = L"overlay.thickness 必须在 0.5..32.0 像素之间";
        return false;
    }
    if (cfg.overlay.refreshIntervalMs < 8 || cfg.overlay.refreshIntervalMs > 1000) {
        error = L"overlay.refreshIntervalMs 必须在 8..1000 之间";
        return false;
    }

    const HotkeyConfig& h = cfg.hotkeys;
    const std::wstring* keys[] = {&h.previous, &h.next, &h.prevGroup, &h.nextGroup, &h.toggleLock};
    for (const std::wstring* k : keys) {
        if (util::Trim(*k).empty()) {
            error = L"hotkeys 中存在空的键名";
            return false;
        }
    }

    if (!util::EqualsIgnoreCase(cfg.capture.method, L"wgc") &&
        !util::EqualsIgnoreCase(cfg.capture.method, L"bitblt")) {
        error = L"capture.method 必须是 \"wgc\" 或 \"bitblt\"";
        return false;
    }
    if (cfg.import.csvAddressColumn < 0 || cfg.import.csvAddressColumn > 255) {
        error = L"import.csvAddressColumn 必须在 0..255 之间";
        return false;
    }
    if (cfg.candidates.addresses.size() > 200000) {
        error = L"候选地址数量过多（上限 200000）";
        return false;
    }
    if (cfg.candidates.addresses.empty()) {
        if (cfg.candidates.activeIndex != 0) {
            error = L"candidates.activeIndex 在候选列表为空时必须为 0";
            return false;
        }
    } else if (cfg.candidates.activeIndex < 0 ||
               static_cast<size_t>(cfg.candidates.activeIndex) >= cfg.candidates.addresses.size()) {
        error = L"candidates.activeIndex 超出候选地址数量";
        return false;
    }
    if (cfg.ui.pickerLastTab < 0 || cfg.ui.pickerLastTab > 2) {
        error = L"ui.pickerLastTab 必须是 0（应用程序）、1（进程）或 2（窗口）";
        return false;
    }
    if (util::Trim(cfg.plugin.active).empty()) {
        error = L"plugin.active 不能为空（可使用内置 id \"builtin.antenna\"）";
        return false;
    }
    return true;
}

std::wstring DefaultConfigPath() {
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &known)) && known != nullptr) {
        std::wstring base = known;
        CoTaskMemFree(known);
        if (!base.empty()) return base + L"\\MatrixTool-byZXY\\config.json";
    }
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(buf, n) + L"\\MatrixTool-byZXY\\config.json";
    wchar_t exe[MAX_PATH] = {};
    const DWORD m = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (m > 0) return util::DirectoryOf(std::wstring(exe, m)) + L"\\config.json";
    return L"config.json";
}

std::string Serialize(const Config& cfg) {
    JsonValue root = JsonValue::makeObject();
    root.set("configVersion", cfg.configVersion);

    JsonValue process = JsonValue::makeObject();
    process.set("name", util::WideToUtf8(cfg.process.processName));
    process.set("module", util::WideToUtf8(cfg.process.moduleName));
    root.set("process", process);

    JsonValue matrix = JsonValue::makeObject();
    matrix.set("rows", cfg.matrix.rows);
    matrix.set("cols", cfg.matrix.cols);
    matrix.set("elementType", cfg.matrix.elementType == matrixmath::MatrixElementType::Float64 ? "float64" : "float32");
    matrix.set("order", cfg.matrix.order == matrixmath::MatrixStorageOrder::ColumnMajor ? "column_major" : "row_major");
    matrix.set("mulSide", cfg.matrix.mulSide == matrixmath::MatrixMulSide::ColumnVector ? "column_vector" : "row_vector");
    matrix.set("ignoreLastRow", cfg.matrix.ignoreLastRow);
    root.set("matrix", matrix);

    JsonValue entity = JsonValue::makeObject();
    JsonValue offset = JsonValue::makeObject();
    offset.set("x", util::WideToUtf8(util::Hex(cfg.entity.offsetX)));
    offset.set("y", util::WideToUtf8(util::Hex(cfg.entity.offsetY)));
    offset.set("z", util::WideToUtf8(util::Hex(cfg.entity.offsetZ)));
    entity.set("offset", offset);
    entity.set("stride", util::WideToUtf8(util::Hex(cfg.entity.stride)));
    JsonValue sources = JsonValue::makeArray();
    for (const EntitySourceConfig& s : cfg.entity.sources) {
        JsonValue item = JsonValue::makeObject();
        item.set("mode", s.isArray ? "array" : "single");
        item.set("address", util::WideToUtf8(s.address));
        item.set("count", s.isArray ? s.count : 1);
        sources.push(item);
    }
    entity.set("sources", sources);
    root.set("entity", entity);

    JsonValue screen = JsonValue::makeObject();
    screen.set("auto", cfg.screen.autoSize);
    screen.set("width", cfg.screen.width);
    screen.set("height", cfg.screen.height);
    root.set("screen", screen);

    JsonValue overlay = JsonValue::makeObject();
    JsonValue color = JsonValue::makeObject();
    color.set("r", cfg.overlay.lineColor.r);
    color.set("g", cfg.overlay.lineColor.g);
    color.set("b", cfg.overlay.lineColor.b);
    color.set("a", cfg.overlay.lineColor.a);
    overlay.set("lineColor", color);
    overlay.set("thickness", cfg.overlay.thickness);
    overlay.set("refreshIntervalMs", cfg.overlay.refreshIntervalMs);
    root.set("overlay", overlay);

    JsonValue hotkeys = JsonValue::makeObject();
    hotkeys.set("enabled", cfg.hotkeys.enabled);
    hotkeys.set("previous", util::WideToUtf8(cfg.hotkeys.previous));
    hotkeys.set("next", util::WideToUtf8(cfg.hotkeys.next));
    hotkeys.set("prevGroup", util::WideToUtf8(cfg.hotkeys.prevGroup));
    hotkeys.set("nextGroup", util::WideToUtf8(cfg.hotkeys.nextGroup));
    hotkeys.set("toggleLock", util::WideToUtf8(cfg.hotkeys.toggleLock));
    root.set("hotkeys", hotkeys);

    JsonValue capture = JsonValue::makeObject();
    capture.set("method", util::WideToUtf8(cfg.capture.method));
    root.set("capture", capture);

    JsonValue import = JsonValue::makeObject();
    import.set("ctPreferRealAddress", cfg.import.ctPreferRealAddress);
    import.set("csvAddressColumn", cfg.import.csvAddressColumn);
    import.set("lastFilePath", util::WideToUtf8(cfg.import.lastFilePath));
    root.set("import", import);

    JsonValue candidates = JsonValue::makeObject();
    JsonValue addresses = JsonValue::makeArray();
    for (const std::wstring& a : cfg.candidates.addresses) addresses.push(util::WideToUtf8(a));
    candidates.set("addresses", addresses);
    candidates.set("activeIndex", cfg.candidates.activeIndex);
    root.set("candidates", candidates);

    JsonValue ui = JsonValue::makeObject();
    ui.set("pickerLastTab", cfg.ui.pickerLastTab);
    root.set("ui", ui);

    JsonValue plugin = JsonValue::makeObject();
    plugin.set("enabled", cfg.plugin.enabled);
    plugin.set("active", util::WideToUtf8(cfg.plugin.active));
    plugin.set("extraDir", util::WideToUtf8(cfg.plugin.extraDir));
    root.set("plugin", plugin);

    return root.dump(2);
}

bool Deserialize(const std::string& json, Config& out, std::wstring& error, std::vector<std::wstring>& warnings) {
    JsonValue root;
    std::string jsonError;
    if (!JsonValue::parse(json, root, jsonError)) {
        error = L"JSON 解析失败：" + util::Utf8ToWide(jsonError);
        return false;
    }
    if (!root.isObject()) {
        error = L"配置根节点必须是 JSON 对象";
        return false;
    }

    Config c; // 以默认值为基底，逐字段覆盖

    c.configVersion = ReadInt(&root, "configVersion", c.configVersion, L"configVersion", warnings);

    if (const JsonValue* process = GetObjectField(root, "process", L"process", warnings)) {
        c.process.processName = util::Trim(ReadString(process, "name", c.process.processName, L"process.name", warnings));
        c.process.moduleName = util::Trim(ReadString(process, "module", c.process.moduleName, L"process.module", warnings));
    }
    if (const JsonValue* matrix = GetObjectField(root, "matrix", L"matrix", warnings)) {
        c.matrix.rows = ReadInt(matrix, "rows", c.matrix.rows, L"matrix.rows", warnings);
        c.matrix.cols = ReadInt(matrix, "cols", c.matrix.cols, L"matrix.cols", warnings);
        const std::wstring et = util::ToLowerAscii(util::Trim(
            ReadString(matrix, "elementType", L"float32", L"matrix.elementType", warnings)));
        if (et == L"float32" || et == L"f32") c.matrix.elementType = matrixmath::MatrixElementType::Float32;
        else if (et == L"float64" || et == L"f64") c.matrix.elementType = matrixmath::MatrixElementType::Float64;
        else AddWarn(warnings, L"matrix.elementType 未知（仅支持 float32/float64），已使用 float32");

        const std::wstring order = util::ToLowerAscii(util::Trim(
            ReadString(matrix, "order", L"row_major", L"matrix.order", warnings)));
        if (order == L"row_major" || order == L"rowmajor") c.matrix.order = matrixmath::MatrixStorageOrder::RowMajor;
        else if (order == L"column_major" || order == L"columnmajor" || order == L"col_major") {
            c.matrix.order = matrixmath::MatrixStorageOrder::ColumnMajor;
        } else {
            AddWarn(warnings, L"matrix.order 未知（仅支持 row_major/column_major），已使用 row_major");
        }

        // 乘法约定（与 order 独立）：旧配置没有该字段时静默取默认 row_vector，保持向后兼容。
        const std::wstring mulSide = util::ToLowerAscii(util::Trim(
            ReadString(matrix, "mulSide", L"row_vector", L"matrix.mulSide", warnings)));
        if (mulSide == L"row_vector" || mulSide == L"rowvector" || mulSide == L"row") {
            c.matrix.mulSide = matrixmath::MatrixMulSide::RowVector;
        } else if (mulSide == L"column_vector" || mulSide == L"columnvector" || mulSide == L"col_vector" ||
                   mulSide == L"column" || mulSide == L"col") {
            c.matrix.mulSide = matrixmath::MatrixMulSide::ColumnVector;
        } else {
            AddWarn(warnings, L"matrix.mulSide 未知（仅支持 row_vector/column_vector），已使用 row_vector");
        }
        c.matrix.ignoreLastRow = ReadBool(matrix, "ignoreLastRow", c.matrix.ignoreLastRow, L"matrix.ignoreLastRow", warnings);
    }
    if (const JsonValue* entity = GetObjectField(root, "entity", L"entity", warnings)) {
        if (const JsonValue* offset = GetObjectField(*entity, "offset", L"entity.offset", warnings)) {
            c.entity.offsetX = ReadUInt32Flex(offset, "x", c.entity.offsetX, L"entity.offset.x", warnings);
            c.entity.offsetY = ReadUInt32Flex(offset, "y", c.entity.offsetY, L"entity.offset.y", warnings);
            c.entity.offsetZ = ReadUInt32Flex(offset, "z", c.entity.offsetZ, L"entity.offset.z", warnings);
        }
        c.entity.stride = ReadUInt32Flex(entity, "stride", c.entity.stride, L"entity.stride", warnings);
        c.entity.sources.clear();
        const JsonValue* sources = entity->find("sources");
        if (sources != nullptr && !sources->isArray()) {
            AddWarn(warnings, L"entity.sources 应为数组，已按空列表处理");
        } else if (sources != nullptr) {
            int idx = 0;
            for (const JsonValue& item : sources->arrayItems()) {
                ++idx;
                const std::wstring label = L"entity.sources[" + std::to_wstring(idx - 1) + L"]";
                if (!item.isObject()) {
                    AddWarn(warnings, label + L" 应为对象，已跳过");
                    continue;
                }
                EntitySourceConfig src;
                const std::wstring mode = util::ToLowerAscii(util::Trim(
                    ReadString(&item, "mode", L"single", label + L".mode", warnings)));
                if (mode == L"array") src.isArray = true;
                else if (mode == L"single") src.isArray = false;
                else AddWarn(warnings, label + L".mode 未知（仅支持 single/array），已按 single 处理");
                src.address = util::Trim(ReadString(&item, "address", L"", label + L".address", warnings));
                src.count = ReadInt(&item, "count", 1, label + L".count", warnings);
                if (!src.isArray) src.count = 1;
                c.entity.sources.push_back(std::move(src));
            }
        }
    }
    if (const JsonValue* screen = GetObjectField(root, "screen", L"screen", warnings)) {
        c.screen.autoSize = ReadBool(screen, "auto", c.screen.autoSize, L"screen.auto", warnings);
        c.screen.width = ReadInt(screen, "width", c.screen.width, L"screen.width", warnings);
        c.screen.height = ReadInt(screen, "height", c.screen.height, L"screen.height", warnings);
    }
    if (const JsonValue* overlay = GetObjectField(root, "overlay", L"overlay", warnings)) {
        if (const JsonValue* color = GetObjectField(*overlay, "lineColor", L"overlay.lineColor", warnings)) {
            c.overlay.lineColor.r = ReadInt(color, "r", c.overlay.lineColor.r, L"overlay.lineColor.r", warnings);
            c.overlay.lineColor.g = ReadInt(color, "g", c.overlay.lineColor.g, L"overlay.lineColor.g", warnings);
            c.overlay.lineColor.b = ReadInt(color, "b", c.overlay.lineColor.b, L"overlay.lineColor.b", warnings);
            c.overlay.lineColor.a = ReadInt(color, "a", c.overlay.lineColor.a, L"overlay.lineColor.a", warnings);
        }
        c.overlay.thickness = ReadDouble(overlay, "thickness", c.overlay.thickness, L"overlay.thickness", warnings);
        c.overlay.refreshIntervalMs =
            ReadInt(overlay, "refreshIntervalMs", c.overlay.refreshIntervalMs, L"overlay.refreshIntervalMs", warnings);
    }
    if (const JsonValue* hotkeys = GetObjectField(root, "hotkeys", L"hotkeys", warnings)) {
        c.hotkeys.enabled = ReadBool(hotkeys, "enabled", c.hotkeys.enabled, L"hotkeys.enabled", warnings);
        c.hotkeys.previous = util::Trim(ReadString(hotkeys, "previous", c.hotkeys.previous, L"hotkeys.previous", warnings));
        c.hotkeys.next = util::Trim(ReadString(hotkeys, "next", c.hotkeys.next, L"hotkeys.next", warnings));
        c.hotkeys.prevGroup = util::Trim(ReadString(hotkeys, "prevGroup", c.hotkeys.prevGroup, L"hotkeys.prevGroup", warnings));
        c.hotkeys.nextGroup = util::Trim(ReadString(hotkeys, "nextGroup", c.hotkeys.nextGroup, L"hotkeys.nextGroup", warnings));
        c.hotkeys.toggleLock = util::Trim(ReadString(hotkeys, "toggleLock", c.hotkeys.toggleLock, L"hotkeys.toggleLock", warnings));
    }
    if (const JsonValue* capture = GetObjectField(root, "capture", L"capture", warnings)) {
        c.capture.method = util::ToLowerAscii(util::Trim(
            ReadString(capture, "method", c.capture.method, L"capture.method", warnings)));
    }
    if (const JsonValue* import = GetObjectField(root, "import", L"import", warnings)) {
        c.import.ctPreferRealAddress =
            ReadBool(import, "ctPreferRealAddress", c.import.ctPreferRealAddress, L"import.ctPreferRealAddress", warnings);
        c.import.csvAddressColumn = ReadInt(import, "csvAddressColumn", c.import.csvAddressColumn, L"import.csvAddressColumn", warnings);
        c.import.lastFilePath = ReadString(import, "lastFilePath", c.import.lastFilePath, L"import.lastFilePath", warnings);
    }
    if (const JsonValue* candidates = GetObjectField(root, "candidates", L"candidates", warnings)) {
        c.candidates.addresses.clear();
        const JsonValue* addresses = candidates->find("addresses");
        if (addresses != nullptr && !addresses->isArray()) {
            AddWarn(warnings, L"candidates.addresses 应为数组，已按空列表处理");
        } else if (addresses != nullptr) {
            for (const JsonValue& item : addresses->arrayItems()) {
                if (!item.isString()) {
                    AddWarn(warnings, L"candidates.addresses 中存在非字符串项，已跳过");
                    continue;
                }
                bool ok = false;
                const std::wstring spec = util::Trim(util::Utf8ToWide(item.asString(), &ok));
                if (!ok) {
                    AddWarn(warnings, L"candidates.addresses 中存在无效 UTF-8 项，已跳过");
                    continue;
                }
                if (!spec.empty()) c.candidates.addresses.push_back(spec);
            }
        }
        c.candidates.activeIndex = ReadInt(candidates, "activeIndex", 0, L"candidates.activeIndex", warnings);
        // 容错：手工编辑越界时夹紧并给出警告，而不是让整份配置回退为默认值。
        if (c.candidates.addresses.empty()) {
            if (c.candidates.activeIndex != 0) {
                AddWarn(warnings, L"candidates.activeIndex 在列表为空时被重置为 0");
                c.candidates.activeIndex = 0;
            }
        } else if (c.candidates.activeIndex < 0 ||
                   static_cast<size_t>(c.candidates.activeIndex) >= c.candidates.addresses.size()) {
            AddWarn(warnings, L"candidates.activeIndex 越界，已夹紧到有效范围");
            if (c.candidates.activeIndex < 0) c.candidates.activeIndex = 0;
            else c.candidates.activeIndex = static_cast<int>(c.candidates.addresses.size() - 1);
        }
    }
    // 旧配置没有 ui 段：保持默认 0（应用程序页），不产生警告。
    if (const JsonValue* ui = GetObjectField(root, "ui", L"ui", warnings)) {
        c.ui.pickerLastTab = ReadInt(ui, "pickerLastTab", c.ui.pickerLastTab, L"ui.pickerLastTab", warnings);
        if (c.ui.pickerLastTab < 0 || c.ui.pickerLastTab > 2) {
            AddWarn(warnings, L"ui.pickerLastTab 越界（仅 0..2），已夹紧");
            c.ui.pickerLastTab = std::max(0, std::min(2, c.ui.pickerLastTab));
        }
    }
    // 旧配置没有 plugin 段：保持默认（enabled=true, active="builtin.antenna", extraDir=""），不产生警告。
    if (const JsonValue* plugin = GetObjectField(root, "plugin", L"plugin", warnings)) {
        c.plugin.enabled = ReadBool(plugin, "enabled", c.plugin.enabled, L"plugin.enabled", warnings);
        c.plugin.active = util::Trim(ReadString(plugin, "active", c.plugin.active, L"plugin.active", warnings));
        if (c.plugin.active.empty()) {
            AddWarn(warnings, L"plugin.active 为空，已回退为 builtin.antenna");
            c.plugin.active = L"builtin.antenna";
        }
        c.plugin.extraDir = util::Trim(ReadString(plugin, "extraDir", c.plugin.extraDir, L"plugin.extraDir", warnings));
    }

    out = std::move(c);
    return true;
}

bool Save(const std::wstring& path, const Config& cfg, std::wstring& error) {
    return util::AtomicWriteFile(path, Serialize(cfg), error);
}

LoadResult LoadOrCreate(const std::wstring& path, Config& out) {
    LoadResult result;
    Config defaults;

    if (!util::FileExists(path)) {
        out = defaults;
        result.fileMissing = true;
        std::wstring err;
        if (Save(path, out, err)) {
            result.status = LoadStatus::CreatedDefault;
            result.message = L"首次运行：已生成默认配置文件 " + path;
        } else {
            result.status = LoadStatus::InvalidUsedDefaults;
            result.message = L"未找到配置文件，且生成默认配置失败（本次使用内存默认值）：" + err;
        }
        return result;
    }

    std::vector<uint8_t> bytes;
    std::wstring ioError;
    if (!util::ReadAllBytes(path, bytes, ioError)) {
        out = defaults;
        result.status = LoadStatus::InvalidUsedDefaults;
        result.readFailed = true;
        result.message = L"读取配置文件失败，已使用默认配置：" + ioError;
        return result;
    }
    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) offset = 3;
    const std::string json(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);

    Config parsed;
    std::wstring parseError;
    std::vector<std::wstring> warnings;
    if (!Deserialize(json, parsed, parseError, warnings)) {
        out = defaults;
        result.status = LoadStatus::InvalidUsedDefaults;
        result.parseOrValidateFailed = true;
        result.message = L"配置文件解析失败，已使用默认配置（原文件未覆盖）：" + parseError;
        return result;
    }
    std::wstring validateError;
    if (!ValidateConfig(parsed, validateError)) {
        out = defaults;
        result.status = LoadStatus::InvalidUsedDefaults;
        result.parseOrValidateFailed = true;
        result.message = L"配置文件内容无效，已使用默认配置（原文件未覆盖）：" + validateError;
        return result;
    }
    out = std::move(parsed);
    result.status = LoadStatus::Loaded;
    result.message = L"已加载配置文件 " + path;
    result.warnings = std::move(warnings);
    return result;
}

bool RepairConfigFile(const std::wstring& path, Config& out, std::wstring& backupPath,
                      std::vector<std::wstring>& warnings, std::wstring& error, bool& hadBackup) {
    out = Config{};
    warnings.clear();
    error.clear();
    hadBackup = false;
    backupPath = path + L".bak"; // 默认目录下即 config.bak

    if (!util::FileExists(path)) {
        // 配置文件不存在：创建目录（AtomicWriteFile 内部会递归建目录）并生成默认配置。
        std::wstring saveErr;
        if (!Save(path, out, saveErr)) {
            error = saveErr;
            return false;
        }
        warnings.push_back(L"配置文件不存在，已生成默认配置");
        return true;
    }

    std::vector<uint8_t> bytes;
    std::wstring ioError;
    if (!util::ReadAllBytes(path, bytes, ioError)) {
        error = ioError;
        return false;
    }

    // 先备份原文件（config.bak）；备份失败则中止，绝不覆盖原文件。
    std::wstring backupErr;
    if (!util::WriteAllBytes(backupPath, bytes.empty() ? nullptr : bytes.data(), bytes.size(), backupErr)) {
        error = L"备份原配置失败: " + backupErr;
        return false;
    }
    hadBackup = true;

    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) offset = 3;
    const std::string json(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);

    Config repaired;
    std::wstring parseError;
    std::vector<std::wstring> fieldWarnings;
    const bool parsedOk = Deserialize(json, repaired, parseError, fieldWarnings);
    std::wstring validateError;
    if (parsedOk && ValidateConfig(repaired, validateError)) {
        // 逐字段容错：Deserialize 已把坏字段回退默认值，其余字段保留。
        out = std::move(repaired);
        if (!fieldWarnings.empty()) {
            warnings = fieldWarnings;
        } else {
            warnings.push_back(L"配置内容有效，已规范化重写");
        }
        std::wstring saveErr;
        if (!Save(path, out, saveErr)) {
            error = saveErr;
            return false;
        }
        return true;
    }

    // JSON 无法解析或校验失败：备份后以默认配置重建（原内容仍在 config.bak 中）。
    out = Config{};
    const std::wstring reason = parsedOk ? validateError : parseError;
    warnings.push_back(L"原配置无法解析/校验失败（" + reason + L"），已用默认配置重建");
    std::wstring saveErr;
    if (!Save(path, out, saveErr)) {
        error = saveErr;
        return false;
    }
    return true;
}

} // namespace mtcfg
