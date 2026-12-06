#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace prismt {

enum class JsonType : uint8_t {
    Null = 0,
    Bool,
    Number,
    String,
    Array,
    Object,
};

class JsonValue {
public:
    using Array = std::vector<JsonValue>;
    using Object = std::vector<std::pair<std::string, JsonValue>>;

    JsonValue() noexcept = default;
    JsonValue(std::nullptr_t) noexcept : data_(std::monostate{}) {}
    JsonValue(bool b) noexcept : data_(b) {}
    JsonValue(int v) noexcept : data_(static_cast<double>(v)) {}
    JsonValue(int64_t v) noexcept : data_(static_cast<double>(v)) {}
    JsonValue(uint32_t v) noexcept : data_(static_cast<double>(v)) {}
    JsonValue(uint64_t v) noexcept : data_(static_cast<double>(v)) {}
    JsonValue(double v) noexcept : data_(v) {}
    JsonValue(const char* s) : data_(s ? std::string(s) : std::string{}) {}
    JsonValue(std::string_view s) : data_(std::string(s)) {}
    JsonValue(std::string s) noexcept : data_(std::move(s)) {}
    JsonValue(Array arr) noexcept : data_(std::move(arr)) {}
    JsonValue(Object obj) noexcept : data_(std::move(obj)) {}

    static JsonValue null() noexcept { return JsonValue(nullptr); }
    static JsonValue array(Array arr = {}) noexcept { return JsonValue(std::move(arr)); }
    static JsonValue object(Object obj = {}) noexcept { return JsonValue(std::move(obj)); }

    JsonType type() const noexcept { return static_cast<JsonType>(data_.index()); }
    bool is_null() const noexcept { return type() == JsonType::Null; }
    bool is_bool() const noexcept { return type() == JsonType::Bool; }
    bool is_number() const noexcept { return type() == JsonType::Number; }
    bool is_string() const noexcept { return type() == JsonType::String; }
    bool is_array() const noexcept { return type() == JsonType::Array; }
    bool is_object() const noexcept { return type() == JsonType::Object; }

    bool as_bool(bool def = false) const noexcept;
    double as_double(double def = 0.0) const noexcept;
    int64_t as_int64(int64_t def = 0) const noexcept;
    int as_int(int def = 0) const noexcept;
    const std::string& as_string_ref() const noexcept;
    std::string as_string(std::string def = {}) const;

    const Array& as_array() const noexcept;
    Array& as_array();
    const Object& as_object() const noexcept;
    Object& as_object();

    size_t size() const noexcept;
    bool empty() const noexcept;

    bool contains(std::string_view key) const noexcept;
    const JsonValue* find(std::string_view key) const noexcept;
    JsonValue* find(std::string_view key) noexcept;
    const JsonValue& at(std::string_view key) const noexcept;
    const JsonValue& at(size_t index) const noexcept;

    std::string get_string(std::string_view key, std::string def = {}) const;
    int64_t get_int64(std::string_view key, int64_t def = 0) const noexcept;
    int get_int(std::string_view key, int def = 0) const noexcept;
    double get_double(std::string_view key, double def = 0.0) const noexcept;
    bool get_bool(std::string_view key, bool def = false) const noexcept;

    JsonValue& set(std::string key, JsonValue val);
    bool erase(std::string_view key);
    void push_back(JsonValue val);

    std::string dump(bool pretty = false, int indent_spaces = 2) const;

    bool operator==(const JsonValue& other) const noexcept;
    bool operator!=(const JsonValue& other) const noexcept { return !(*this == other); }

private:
    std::variant<std::monostate, bool, double, std::string, Array, Object> data_{};
};

struct JsonParseResult {
    JsonValue value;
    bool ok = false;
    std::string error;
    size_t offset = 0;
};

JsonParseResult parse_json(std::string_view input);

} // namespace prismt
