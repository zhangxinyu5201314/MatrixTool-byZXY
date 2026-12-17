// 极简 JSON DOM（无第三方依赖）。用于配置读写；字符串统一为 UTF-8。
// 支持：null / bool / number / string / array / object；不支持注释和尾随逗号。
#pragma once

#include <string>
#include <utility>
#include <vector>

class JsonValue {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    JsonValue();
    JsonValue(std::nullptr_t);
    JsonValue(bool v);
    JsonValue(int v);
    JsonValue(double v);
    JsonValue(const char* v);
    JsonValue(const std::string& v);

    static JsonValue makeArray();
    static JsonValue makeObject();

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool def = false) const;
    double asNumber(double def = 0.0) const;
    const std::string& asString() const;
    const std::vector<JsonValue>& arrayItems() const { return array_; }
    const std::vector<std::pair<std::string, JsonValue>>& objectItems() const { return object_; }

    // 仅对 Array 有效；对非 Array 调用会把它变成只含一个元素的 Array（配置构建时方便）。
    void push(JsonValue v);
    // 仅对 Object 有效；同名 key 已存在则覆盖，否则追加。
    void set(const std::string& key, JsonValue v);
    // 仅对 Object 有效；找不到返回 nullptr（按插入顺序反向查找，重复 key 取最后一个）。
    const JsonValue* find(const std::string& key) const;

    std::string dump(int indent = 2) const;

    // 解析整段文本；允许前后空白，不允许尾随数据。
    static bool parse(const std::string& text, JsonValue& out, std::string& error);

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    std::vector<JsonValue> array_;
    std::vector<std::pair<std::string, JsonValue>> object_;
};
