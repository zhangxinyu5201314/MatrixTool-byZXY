#include "common/Json.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

void AppendUtf8(std::string& out, unsigned int cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}

    bool parseDocument(JsonValue& out, std::string& error) {
        skipWs();
        if (!parseValue(out, 0)) {
            error = error_ + "（字节偏移 " + std::to_string(pos_) + "）";
            return false;
        }
        skipWs();
        if (pos_ != text_.size()) {
            error = "JSON 尾部存在多余内容（字节偏移 " + std::to_string(pos_) + "）";
            return false;
        }
        return true;
    }

private:
    const std::string& text_;
    size_t pos_ = 0;
    std::string error_;

    bool fail(const char* msg) {
        if (error_.empty()) error_ = msg;
        return false;
    }

    void skipWs() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > 128) return fail("JSON 嵌套过深");
        skipWs();
        if (pos_ >= text_.size()) return fail("JSON 意外结束");
        const char c = text_[pos_];
        if (c == '{') return parseObject(out, depth);
        if (c == '[') return parseArray(out, depth);
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = JsonValue(s);
            return true;
        }
        if (c == 't') {
            if (text_.compare(pos_, 4, "true") == 0) { pos_ += 4; out = JsonValue(true); return true; }
            return fail("无效的 JSON 字面量");
        }
        if (c == 'f') {
            if (text_.compare(pos_, 5, "false") == 0) { pos_ += 5; out = JsonValue(false); return true; }
            return fail("无效的 JSON 字面量");
        }
        if (c == 'n') {
            if (text_.compare(pos_, 4, "null") == 0) { pos_ += 4; out = JsonValue(); return true; }
            return fail("无效的 JSON 字面量");
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return fail("JSON 中出现意外字符");
    }

    bool parseObject(JsonValue& out, int depth) {
        ++pos_; // '{'
        out = JsonValue::makeObject();
        skipWs();
        if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
        while (true) {
            skipWs();
            if (pos_ >= text_.size() || text_[pos_] != '"') return fail("JSON 对象的键必须是字符串");
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= text_.size() || text_[pos_] != ':') return fail("JSON 对象缺少 ':'");
            ++pos_;
            JsonValue value;
            if (!parseValue(value, depth + 1)) return false;
            out.set(key, value);
            skipWs();
            if (pos_ >= text_.size()) return fail("JSON 对象未闭合");
            if (text_[pos_] == ',') { ++pos_; continue; }
            if (text_[pos_] == '}') { ++pos_; return true; }
            return fail("JSON 对象缺少 ',' 或 '}'");
        }
    }

    bool parseArray(JsonValue& out, int depth) {
        ++pos_; // '['
        out = JsonValue::makeArray();
        skipWs();
        if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
        while (true) {
            JsonValue value;
            if (!parseValue(value, depth + 1)) return false;
            out.push(value);
            skipWs();
            if (pos_ >= text_.size()) return fail("JSON 数组未闭合");
            if (text_[pos_] == ',') { ++pos_; continue; }
            if (text_[pos_] == ']') { ++pos_; return true; }
            return fail("JSON 数组缺少 ',' 或 ']'");
        }
    }

    bool parseHex4(unsigned int& out) {
        if (pos_ + 4 > text_.size()) return fail("\\u 转义不完整");
        unsigned int v = 0;
        for (int i = 0; i < 4; ++i) {
            const int d = HexVal(text_[pos_ + static_cast<size_t>(i)]);
            if (d < 0) return fail("\\u 转义包含非十六进制字符");
            v = (v << 4) | static_cast<unsigned int>(d);
        }
        pos_ += 4;
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return fail("期望字符串");
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("JSON 字符串包含未转义控制字符");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= text_.size()) return fail("JSON 字符串转义不完整");
            const char esc = text_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int u1 = 0;
                    if (!parseHex4(u1)) return false;
                    unsigned int cp = u1;
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (pos_ + 6 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                            return fail("JSON 代理对不完整");
                        }
                        pos_ += 2;
                        unsigned int u2 = 0;
                        if (!parseHex4(u2)) return false;
                        if (u2 < 0xDC00 || u2 > 0xDFFF) return fail("JSON 代理对无效");
                        cp = 0x10000 + ((u1 - 0xD800) << 10) + (u2 - 0xDC00);
                    } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                        return fail("JSON 出现孤立低代理项");
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("JSON 字符串包含无效转义");
            }
        }
        return fail("JSON 字符串未闭合");
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return fail("JSON 数字不完整");
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        } else {
            return fail("JSON 数字格式错误");
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            const size_t fracStart = pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
            if (pos_ == fracStart) return fail("JSON 数字小数部分为空");
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const size_t expStart = pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
            if (pos_ == expStart) return fail("JSON 数字指数部分为空");
        }
        const std::string token = text_.substr(start, pos_ - start);
        char* end = nullptr;
        errno = 0;
        const double v = std::strtod(token.c_str(), &end);
        if (end != token.c_str() + token.size() || !std::isfinite(v)) return fail("JSON 数字超出范围");
        out = JsonValue(v);
        return true;
    }
};

void DumpString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void DumpNumber(std::string& out, double v) {
    if (!std::isfinite(v)) { out += "null"; return; }
    if (v == 0.0) { out += "0"; return; }
    const double intPart = std::floor(v);
    if (v == intPart && std::fabs(v) < 1e15) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.0f", v);
        out += buf;
        return;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    out += buf;
}

void DumpValue(std::string& out, const JsonValue& v, int indent, int depth) {
    const std::string pad(static_cast<size_t>((indent > 0 ? indent : 0) * depth), ' ');
    const std::string padInner(static_cast<size_t>((indent > 0 ? indent : 0) * (depth + 1)), ' ');
    const bool pretty = indent > 0;
    switch (v.type()) {
        case JsonValue::Type::Null: out += "null"; break;
        case JsonValue::Type::Bool: out += v.asBool() ? "true" : "false"; break;
        case JsonValue::Type::Number: DumpNumber(out, v.asNumber()); break;
        case JsonValue::Type::String: DumpString(out, v.asString()); break;
        case JsonValue::Type::Array: {
            const auto& items = v.arrayItems();
            if (items.empty()) { out += "[]"; break; }
            out += pretty ? "[\n" : "[";
            for (size_t i = 0; i < items.size(); ++i) {
                if (pretty) out += padInner;
                DumpValue(out, items[i], indent, depth + 1);
                if (i + 1 < items.size()) out += ",";
                if (pretty) out += "\n";
            }
            if (pretty) out += pad;
            out += "]";
            break;
        }
        case JsonValue::Type::Object: {
            const auto& items = v.objectItems();
            if (items.empty()) { out += "{}"; break; }
            out += pretty ? "{\n" : "{";
            for (size_t i = 0; i < items.size(); ++i) {
                if (pretty) out += padInner;
                DumpString(out, items[i].first);
                out += pretty ? ": " : ":";
                DumpValue(out, items[i].second, indent, depth + 1);
                if (i + 1 < items.size()) out += ",";
                if (pretty) out += "\n";
            }
            if (pretty) out += pad;
            out += "}";
            break;
        }
    }
}

} // namespace

JsonValue::JsonValue() : type_(Type::Null) {}
JsonValue::JsonValue(std::nullptr_t) : type_(Type::Null) {}
JsonValue::JsonValue(bool v) : type_(Type::Bool), bool_(v) {}
JsonValue::JsonValue(int v) : type_(Type::Number), number_(static_cast<double>(v)) {}
JsonValue::JsonValue(double v) : type_(Type::Number), number_(v) {}
JsonValue::JsonValue(const char* v) : type_(Type::String), string_(v ? v : "") {}
JsonValue::JsonValue(const std::string& v) : type_(Type::String), string_(v) {}

JsonValue JsonValue::makeArray() {
    JsonValue v;
    v.type_ = Type::Array;
    return v;
}

JsonValue JsonValue::makeObject() {
    JsonValue v;
    v.type_ = Type::Object;
    return v;
}

bool JsonValue::asBool(bool def) const {
    return type_ == Type::Bool ? bool_ : def;
}

double JsonValue::asNumber(double def) const {
    return type_ == Type::Number ? number_ : def;
}

const std::string& JsonValue::asString() const {
    static const std::string kEmpty;
    return type_ == Type::String ? string_ : kEmpty;
}

void JsonValue::push(JsonValue v) {
    if (type_ != Type::Array) {
        *this = makeArray();
    }
    array_.push_back(std::move(v));
}

void JsonValue::set(const std::string& key, JsonValue v) {
    if (type_ != Type::Object) {
        *this = makeObject();
    }
    for (auto& kv : object_) {
        if (kv.first == key) {
            kv.second = std::move(v);
            return;
        }
    }
    object_.emplace_back(key, std::move(v));
}

const JsonValue* JsonValue::find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    for (auto it = object_.rbegin(); it != object_.rend(); ++it) {
        if (it->first == key) return &it->second;
    }
    return nullptr;
}

std::string JsonValue::dump(int indent) const {
    std::string out;
    DumpValue(out, *this, indent, 0);
    if (indent > 0) out.push_back('\n');
    return out;
}

bool JsonValue::parse(const std::string& text, JsonValue& out, std::string& error) {
    Parser parser(text);
    JsonValue value;
    if (!parser.parseDocument(value, error)) return false;
    out = std::move(value);
    return true;
}
