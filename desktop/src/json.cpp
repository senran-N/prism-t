#include "json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace prismt {

namespace {

constexpr int kMaxJsonDepth = 512;

const JsonValue& null_sentinel() noexcept {
    static const JsonValue kNull{};
    return kNull;
}

const JsonValue::Array& empty_array_sentinel() noexcept {
    static const JsonValue::Array kEmpty{};
    return kEmpty;
}

const JsonValue::Object& empty_object_sentinel() noexcept {
    static const JsonValue::Object kEmpty{};
    return kEmpty;
}

const std::string& empty_string_sentinel() noexcept {
    static const std::string kEmpty{};
    return kEmpty;
}

bool append_utf8_codepoint(std::string& out, uint32_t cp) {
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    return true;
}

int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void write_escaped_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (ch < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
}

void write_number(std::string& out, double d) {
    if (!std::isfinite(d)) {
        out.append("null");
        return;
    }
    if (d == 0.0) {
        out.push_back('0');
        return;
    }
    constexpr double kMaxExactInt = 9007199254740992.0; // 2^53
    if (d >= -kMaxExactInt && d <= kMaxExactInt && std::trunc(d) == d) {
        const auto iv = static_cast<int64_t>(d);
        char buf[32];
        const auto res = std::to_chars(buf, buf + sizeof(buf), iv);
        if (res.ec == std::errc{}) {
            out.append(buf, static_cast<size_t>(res.ptr - buf));
            return;
        }
    }
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof(buf), d);
    if (res.ec == std::errc{}) {
        out.append(buf, static_cast<size_t>(res.ptr - buf));
        return;
    }
    std::snprintf(buf, sizeof(buf), "%.17g", d);
    out.append(buf);
}

void dump_impl(const JsonValue& v, std::string& out, bool pretty, int indent_spaces, int depth) {
    switch (v.type()) {
        case JsonType::Null:
            out.append("null");
            break;
        case JsonType::Bool:
            out.append(v.as_bool() ? "true" : "false");
            break;
        case JsonType::Number:
            write_number(out, v.as_double());
            break;
        case JsonType::String:
            write_escaped_string(out, v.as_string_ref());
            break;
        case JsonType::Array: {
            const auto& arr = v.as_array();
            if (arr.empty()) {
                out.append("[]");
                break;
            }
            out.push_back('[');
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent_spaces), ' ');
                }
                dump_impl(arr[i], out, pretty, indent_spaces, depth + 1);
            }
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent_spaces), ' ');
            }
            out.push_back(']');
            break;
        }
        case JsonType::Object: {
            const auto& obj = v.as_object();
            if (obj.empty()) {
                out.append("{}");
                break;
            }
            out.push_back('{');
            for (size_t i = 0; i < obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent_spaces), ' ');
                }
                write_escaped_string(out, obj[i].first);
                out.push_back(':');
                if (pretty) out.push_back(' ');
                dump_impl(obj[i].second, out, pretty, indent_spaces, depth + 1);
            }
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent_spaces), ' ');
            }
            out.push_back('}');
            break;
        }
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view src) noexcept : src_(src) {}

    JsonParseResult parse() {
        skip_ws();
        JsonValue val;
        if (!parse_value(val, 0)) {
            return {JsonValue::null(), false, error_, error_offset_};
        }
        skip_ws();
        if (pos_ != src_.size()) {
            return {JsonValue::null(), false, "unexpected trailing tokens after JSON value", pos_};
        }
        return {std::move(val), true, {}, pos_};
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    std::string error_;
    size_t error_offset_ = 0;

    bool fail(std::string msg, size_t at) {
        if (error_.empty()) {
            error_ = std::move(msg);
            error_offset_ = at;
        }
        return false;
    }

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxJsonDepth) {
            return fail("JSON nesting depth limit exceeded", pos_);
        }
        skip_ws();
        if (pos_ >= src_.size()) {
            return fail("unexpected end of JSON input", pos_);
        }
        const char c = src_[pos_];
        switch (c) {
            case 'n': return parse_literal("null", JsonValue::null(), out);
            case 't': return parse_literal("true", JsonValue(true), out);
            case 'f': return parse_literal("false", JsonValue(false), out);
            case '"': {
                std::string s;
                if (!parse_string(s)) return false;
                out = JsonValue(std::move(s));
                return true;
            }
            case '[': return parse_array(out, depth + 1);
            case '{': return parse_object(out, depth + 1);
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return parse_number(out);
                }
                return fail("unexpected character in JSON value", pos_);
        }
    }

    bool parse_literal(std::string_view lit, JsonValue val, JsonValue& out) {
        if (src_.substr(pos_, lit.size()) != lit) {
            return fail("invalid JSON literal", pos_);
        }
        pos_ += lit.size();
        out = std::move(val);
        return true;
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) {
            return fail("truncated \\uXXXX escape", pos_);
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const int d = hex_digit(src_[pos_ + static_cast<size_t>(i)]);
            if (d < 0) {
                return fail("invalid hex digit in \\uXXXX escape", pos_ + static_cast<size_t>(i));
            }
            v = (v << 4) | static_cast<uint32_t>(d);
        }
        pos_ += 4;
        out = v;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return fail("expected '\"' to start JSON string", pos_);
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_]);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c < 0x20u) {
                return fail("unescaped control character in JSON string", pos_);
            }
            if (c == '\\') {
                ++pos_;
                if (pos_ >= src_.size()) {
                    return fail("unterminated escape sequence in JSON string", pos_);
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        const size_t esc_start = pos_ - 2;
                        uint32_t code1 = 0;
                        if (!parse_hex4(code1)) return false;
                        if (code1 >= 0xD800u && code1 <= 0xDBFFu) {
                            if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                                return fail("unpaired high UTF-16 surrogate in JSON string", esc_start);
                            }
                            pos_ += 2;
                            uint32_t code2 = 0;
                            if (!parse_hex4(code2)) return false;
                            if (code2 < 0xDC00u || code2 > 0xDFFFu) {
                                return fail("invalid low UTF-16 surrogate in JSON string", esc_start);
                            }
                            const uint32_t cp = 0x10000u + (((code1 - 0xD800u) << 10) | (code2 - 0xDC00u));
                            if (!append_utf8_codepoint(out, cp)) {
                                return fail("invalid Unicode scalar value", esc_start);
                            }
                        } else if (code1 >= 0xDC00u && code1 <= 0xDFFFu) {
                            return fail("unexpected low UTF-16 surrogate in JSON string", esc_start);
                        } else {
                            if (!append_utf8_codepoint(out, code1)) {
                                return fail("invalid Unicode codepoint", esc_start);
                            }
                        }
                        break;
                    }
                    default:
                        return fail("invalid escape character in JSON string", pos_ - 1);
                }
            } else {
                out.push_back(static_cast<char>(c));
                ++pos_;
            }
        }
        return fail("unterminated JSON string", pos_);
    }

    bool parse_number(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < src_.size() && src_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= src_.size()) {
            return fail("incomplete negative number", start);
        }
        if (src_[pos_] == '0') {
            ++pos_;
            if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                return fail("leading zero not permitted in JSON number", pos_);
            }
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("invalid digit in JSON number", pos_);
        }

        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("expected digit after decimal point in JSON number", pos_);
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }

        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return fail("expected exponent digit in JSON number", pos_);
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }

        const std::string_view token = src_.substr(start, pos_ - start);
        double val = 0.0;
        const auto res = std::from_chars(token.data(), token.data() + token.size(), val);
        if (res.ec == std::errc::result_out_of_range || !std::isfinite(val)) {
            return fail("JSON number out of IEEE-754 double range", start);
        }
        if (res.ec != std::errc{} || res.ptr != token.data() + token.size()) {
            return fail("failed to parse JSON number", start);
        }
        out = JsonValue(val);
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        ++pos_; // skip '['
        JsonValue::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out = JsonValue(std::move(arr));
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) {
                return fail("unterminated JSON array", pos_);
            }
            if (src_[pos_] == ']') {
                ++pos_;
                out = JsonValue(std::move(arr));
                return true;
            }
            if (src_[pos_] != ',') {
                return fail("expected ',' or ']' in JSON array", pos_);
            }
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, int depth) {
        ++pos_; // skip '{'
        JsonValue::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out = JsonValue(std::move(obj));
            return true;
        }
        while (true) {
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != '"') {
                return fail("expected string key in JSON object", pos_);
            }
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                return fail("expected ':' after JSON object key", pos_);
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            bool updated = false;
            for (auto& kv : obj) {
                if (kv.first == key) {
                    kv.second = std::move(val);
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                obj.emplace_back(std::move(key), std::move(val));
            }
            skip_ws();
            if (pos_ >= src_.size()) {
                return fail("unterminated JSON object", pos_);
            }
            if (src_[pos_] == '}') {
                ++pos_;
                out = JsonValue(std::move(obj));
                return true;
            }
            if (src_[pos_] != ',') {
                return fail("expected ',' or '}' in JSON object", pos_);
            }
            ++pos_;
        }
    }
};

} // namespace

bool JsonValue::as_bool(bool def) const noexcept {
    if (const auto* p = std::get_if<bool>(&data_)) {
        return *p;
    }
    return def;
}

double JsonValue::as_double(double def) const noexcept {
    if (const auto* p = std::get_if<double>(&data_)) {
        return *p;
    }
    return def;
}

int64_t JsonValue::as_int64(int64_t def) const noexcept {
    if (const auto* p = std::get_if<double>(&data_)) {
        if (std::isfinite(*p)) {
            return static_cast<int64_t>(std::llround(*p));
        }
    }
    return def;
}

int JsonValue::as_int(int def) const noexcept {
    return static_cast<int>(as_int64(static_cast<int64_t>(def)));
}

const std::string& JsonValue::as_string_ref() const noexcept {
    if (const auto* p = std::get_if<std::string>(&data_)) {
        return *p;
    }
    return empty_string_sentinel();
}

std::string JsonValue::as_string(std::string def) const {
    if (const auto* p = std::get_if<std::string>(&data_)) {
        return *p;
    }
    return def;
}

const JsonValue::Array& JsonValue::as_array() const noexcept {
    if (const auto* p = std::get_if<Array>(&data_)) {
        return *p;
    }
    return empty_array_sentinel();
}

JsonValue::Array& JsonValue::as_array() {
    if (!is_array()) {
        data_ = Array{};
    }
    return std::get<Array>(data_);
}

const JsonValue::Object& JsonValue::as_object() const noexcept {
    if (const auto* p = std::get_if<Object>(&data_)) {
        return *p;
    }
    return empty_object_sentinel();
}

JsonValue::Object& JsonValue::as_object() {
    if (!is_object()) {
        data_ = Object{};
    }
    return std::get<Object>(data_);
}

size_t JsonValue::size() const noexcept {
    if (const auto* a = std::get_if<Array>(&data_)) return a->size();
    if (const auto* o = std::get_if<Object>(&data_)) return o->size();
    if (const auto* s = std::get_if<std::string>(&data_)) return s->size();
    return 0;
}

bool JsonValue::empty() const noexcept {
    if (is_null()) return true;
    return size() == 0;
}

bool JsonValue::contains(std::string_view key) const noexcept {
    return find(key) != nullptr;
}

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
    const auto* obj = std::get_if<Object>(&data_);
    if (!obj) return nullptr;
    for (const auto& kv : *obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

JsonValue* JsonValue::find(std::string_view key) noexcept {
    auto* obj = std::get_if<Object>(&data_);
    if (!obj) return nullptr;
    for (auto& kv : *obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

const JsonValue& JsonValue::at(std::string_view key) const noexcept {
    if (const JsonValue* p = find(key)) {
        return *p;
    }
    return null_sentinel();
}

const JsonValue& JsonValue::at(size_t index) const noexcept {
    const auto* arr = std::get_if<Array>(&data_);
    if (arr && index < arr->size()) {
        return (*arr)[index];
    }
    return null_sentinel();
}

std::string JsonValue::get_string(std::string_view key, std::string def) const {
    const JsonValue* v = find(key);
    return v ? v->as_string(std::move(def)) : def;
}

int64_t JsonValue::get_int64(std::string_view key, int64_t def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_int64(def) : def;
}

int JsonValue::get_int(std::string_view key, int def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_int(def) : def;
}

double JsonValue::get_double(std::string_view key, double def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_double(def) : def;
}

bool JsonValue::get_bool(std::string_view key, bool def) const noexcept {
    const JsonValue* v = find(key);
    return v ? v->as_bool(def) : def;
}

JsonValue& JsonValue::set(std::string key, JsonValue val) {
    auto& obj = as_object();
    for (auto& kv : obj) {
        if (kv.first == key) {
            kv.second = std::move(val);
            return kv.second;
        }
    }
    obj.emplace_back(std::move(key), std::move(val));
    return obj.back().second;
}

bool JsonValue::erase(std::string_view key) {
    auto* obj = std::get_if<Object>(&data_);
    if (!obj) return false;
    for (auto it = obj->begin(); it != obj->end(); ++it) {
        if (it->first == key) {
            obj->erase(it);
            return true;
        }
    }
    return false;
}

void JsonValue::push_back(JsonValue val) {
    as_array().push_back(std::move(val));
}

std::string JsonValue::dump(bool pretty, int indent_spaces) const {
    std::string out;
    out.reserve(128);
    dump_impl(*this, out, pretty, indent_spaces > 0 ? indent_spaces : 2, 0);
    return out;
}

bool JsonValue::operator==(const JsonValue& other) const noexcept {
    return data_ == other.data_;
}

JsonParseResult parse_json(std::string_view input) {
    JsonParser parser(input);
    return parser.parse();
}

} // namespace prismt
