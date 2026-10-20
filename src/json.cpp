#include "spor/detail/json.hpp"

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace spor::detail {
namespace {
using Value = wire::Value;
using Type = Value::Type;
constexpr std::size_t max_bytes = 4 * 1024 * 1024;
constexpr std::size_t max_nodes = 262144;
constexpr unsigned max_depth = 64;

[[noreturn]] void invalid(const char* reason) {
    throw std::runtime_error(std::string("JSON: ") + reason);
}
void count_node(std::size_t& nodes) {
    if (++nodes > max_nodes) invalid("node limit exceeded");
}
bool digit(char c) { return c >= '0' && c <= '9'; }
unsigned hex(char c) {
    if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
    invalid("invalid hexadecimal Unicode escape");
}
// Return the width of one validated UTF-8 code point. ASCII is accepted here;
// callers separately enforce JSON's restrictions on literal control characters.
std::size_t utf8_width(const std::string& text, std::size_t offset) {
    const auto first = static_cast<unsigned char>(text[offset]);
    if (first < 0x80) return 1;
    std::size_t width;
    std::uint32_t codepoint, minimum;
    if (first >= 0xc2 && first <= 0xdf) { width = 2; codepoint = first & 0x1f; minimum = 0x80; }
    else if (first >= 0xe0 && first <= 0xef) { width = 3; codepoint = first & 0x0f; minimum = 0x800; }
    else if (first >= 0xf0 && first <= 0xf4) { width = 4; codepoint = first & 0x07; minimum = 0x10000; }
    else invalid("invalid UTF-8 leading byte");
    if (width > text.size() - offset) invalid("truncated UTF-8 sequence");
    for (std::size_t i = 1; i < width; ++i) {
        const auto next = static_cast<unsigned char>(text[offset + i]);
        if ((next & 0xc0) != 0x80) invalid("invalid UTF-8 continuation byte");
        codepoint = (codepoint << 6) | (next & 0x3f);
    }
    if (codepoint < minimum || codepoint > 0x10ffff ||
        (codepoint >= 0xd800 && codepoint <= 0xdfff))
        invalid("invalid Unicode scalar value");
    return width;
}
void append_codepoint(std::string& result, std::uint32_t cp) {
    if (cp <= 0x7f) result.push_back(static_cast<char>(cp));
    else if (cp <= 0x7ff) {
        result.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp <= 0xffff) {
        result.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        result.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        result.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
}

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {
        if (text.size() > max_bytes) invalid("input exceeds 4 MiB");
    }
    Value parse() {
        whitespace();
        auto value = one(0);
        whitespace();
        if (pos_ != text_.size()) invalid("trailing content");
        return value;
    }
private:
    bool consume(char c) {
        if (pos_ < text_.size() && text_[pos_] == c) { ++pos_; return true; }
        return false;
    }
    char take() {
        if (pos_ == text_.size()) invalid("unexpected end of input");
        return text_[pos_++];
    }
    void whitespace() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' ||
                                     text_[pos_] == '\n' || text_[pos_] == '\r')) ++pos_;
    }
    void literal(const char* tail) {
        while (*tail) if (take() != *tail++) invalid("invalid literal");
    }
    std::uint32_t hex4() {
        std::uint32_t result = 0;
        for (int i = 0; i < 4; ++i) result = (result << 4) | hex(take());
        return result;
    }
    std::string string_body() {
        std::string value;
        while (pos_ < text_.size()) {
            const auto c = static_cast<unsigned char>(text_[pos_]);
            if (c == '"') { ++pos_; return value; }
            if (c < 0x20) invalid("unescaped control character");
            if (c != '\\') {
                const auto width = utf8_width(text_, pos_);
                value.append(text_, pos_, width); pos_ += width;
                continue;
            }
            ++pos_;
            switch (take()) {
            case '"': value.push_back('"'); break;
            case '\\': value.push_back('\\'); break;
            case '/': value.push_back('/'); break;
            case 'b': value.push_back('\b'); break;
            case 'f': value.push_back('\f'); break;
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case 'u': {
                auto cp = hex4();
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (take() != '\\' || take() != 'u') invalid("missing low surrogate");
                    const auto low = hex4();
                    if (low < 0xdc00 || low > 0xdfff) invalid("invalid low surrogate");
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) invalid("unpaired low surrogate");
                append_codepoint(value, cp); break;
            }
            default: invalid("invalid escape");
            }
        }
        invalid("unterminated string");
    }
    Value number() {
        const auto start = pos_;
        const bool negative = consume('-');
        if (pos_ == text_.size()) invalid("incomplete number");
        if (consume('0')) {
            if (pos_ < text_.size() && digit(text_[pos_])) invalid("leading zero in number");
        } else {
            if (text_[pos_] < '1' || text_[pos_] > '9') invalid("invalid number");
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        }
        bool floating = false;
        if (consume('.')) {
            floating = true;
            if (pos_ == text_.size() || !digit(text_[pos_])) invalid("fraction requires digits");
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            floating = true; ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            if (pos_ == text_.size() || !digit(text_[pos_])) invalid("exponent requires digits");
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        }
        if (!floating) {
            std::uint64_t magnitude = 0;
            const auto limit = negative ? std::uint64_t(INT64_MAX) + 1 : UINT64_MAX;
            for (auto i = start + (negative ? 1 : 0); i < pos_; ++i) {
                const auto d = static_cast<unsigned>(text_[i] - '0');
                if (magnitude > (limit - d) / 10) invalid("integer outside 64-bit range");
                magnitude = magnitude * 10 + d;
            }
            if (!negative) return Value::uint_value(magnitude);
            if (magnitude == std::uint64_t(INT64_MAX) + 1) return Value::int_value(INT64_MIN);
            if (magnitude == 0) return Value::double_value(-0.0);
            return Value::int_value(-static_cast<std::int64_t>(magnitude));
        }
        // Classic locale makes JSON decimal parsing independent of the process locale.
        std::istringstream input(text_.substr(start, pos_ - start));
        input.imbue(std::locale::classic());
        double result = 0;
        input >> std::noskipws >> result;
        if (input.fail() || !input.eof() || !std::isfinite(result))
            invalid("floating-point number outside finite double range");
        return Value::double_value(result);
    }
    Value one(unsigned depth) {
        count_node(nodes_);
        if (pos_ == text_.size()) invalid("missing value");
        const char first = text_[pos_];
        if (first == '-' || digit(first)) return number();
        ++pos_;
        switch (first) {
        case 'n': literal("ull"); return {};
        case 't': literal("rue"); return Value::boolean_value(true);
        case 'f': literal("alse"); return Value::boolean_value(false);
        case '"': return Value::string_value(string_body());
        case '[': {
            if (depth >= max_depth) invalid("nesting limit exceeded");
            std::vector<Value> items; whitespace();
            if (consume(']')) return Value::array_value(std::move(items));
            for (;;) {
                items.push_back(one(depth + 1)); whitespace();
                if (consume(']')) break;
                if (!consume(',')) invalid("expected array comma");
                whitespace();
            }
            return Value::array_value(std::move(items));
        }
        case '{': {
            if (depth >= max_depth) invalid("nesting limit exceeded");
            std::map<std::string, Value> items; whitespace();
            if (consume('}')) return Value::map_value(std::move(items));
            for (;;) {
                count_node(nodes_);
                if (!consume('"')) invalid("object key must be a string");
                auto key = string_body(); whitespace();
                if (!consume(':')) invalid("expected object colon");
                if (items.find(key) != items.end()) invalid("duplicate object key");
                whitespace();
                auto value = one(depth + 1);
                items.emplace(std::move(key), std::move(value)); whitespace();
                if (consume('}')) break;
                if (!consume(',')) invalid("expected object comma");
                whitespace();
            }
            return Value::map_value(std::move(items));
        }
        default: invalid("unexpected token");
        }
    }
    const std::string& text_;
    std::size_t pos_ = 0, nodes_ = 0;
};

class Writer {
public:
    std::string render(const Value& value) { one(value, 0); return std::move(text_); }
private:
    void append(const char* data, std::size_t size) {
        if (size > max_bytes - text_.size()) invalid("output exceeds 4 MiB");
        text_.append(data, size);
    }
    void append(const std::string& value) { append(value.data(), value.size()); }
    void character(char c) { append(&c, 1); }
    void string(const std::string& value) {
        character('"');
        for (std::size_t pos = 0; pos < value.size();) {
            const auto c = static_cast<unsigned char>(value[pos]);
            switch (c) {
            case '"': append("\\\"", 2); ++pos; break;
            case '\\': append("\\\\", 2); ++pos; break;
            case '\b': append("\\b", 2); ++pos; break;
            case '\f': append("\\f", 2); ++pos; break;
            case '\n': append("\\n", 2); ++pos; break;
            case '\r': append("\\r", 2); ++pos; break;
            case '\t': append("\\t", 2); ++pos; break;
            default:
                if (c < 0x20) {
                    constexpr char digits[] = "0123456789abcdef";
                    const char escaped[]{'\\', 'u', '0', '0', digits[c >> 4], digits[c & 15]};
                    append(escaped, sizeof(escaped)); ++pos;
                } else {
                    const auto width = utf8_width(value, pos);
                    append(value.data() + pos, width); pos += width;
                }
                break;
            }
        }
        character('"');
    }
    void one(const Value& value, unsigned depth) {
        count_node(nodes_);
        switch (value.type) {
        case Type::Nil: append("null", 4); break;
        case Type::Boolean:
            if (value.boolean) append("true", 4); else append("false", 5);
            break;
        case Type::Unsigned: append(std::to_string(value.unsigned_value)); break;
        case Type::Signed: append(std::to_string(value.signed_value)); break;
        case Type::Float32:
        case Type::Float64: {
            if (!std::isfinite(value.real)) invalid("cannot serialize a non-finite number");
            std::ostringstream output;
            output.imbue(std::locale::classic());
            output << std::setprecision(17) << value.real;
            if (!output) invalid("failed to format a floating-point number");
            auto result = output.str();
            if (result.find_first_of(".eE") == std::string::npos) result += ".0";
            append(result); break;
        }
        case Type::String: string(value.string); break;
        case Type::Array: {
            if (depth >= max_depth) invalid("nesting limit exceeded");
            character('['); bool first = true;
            for (const auto& item : value.array) {
                if (!first) character(',');
                first = false;
                one(item, depth + 1);
            }
            character(']'); break;
        }
        case Type::Map: {
            if (depth >= max_depth) invalid("nesting limit exceeded");
            character('{'); bool first = true;
            for (const auto& item : value.map) {
                count_node(nodes_);
                if (!first) character(',');
                first = false;
                string(item.first); character(':'); one(item.second, depth + 1);
            }
            character('}'); break;
        }
        default: invalid("invalid value type");
        }
    }
    std::string text_;
    std::size_t nodes_ = 0;
};
} // namespace

wire::Value parse_json(const std::string& json) { return Parser(json).parse(); }
std::string to_json(const wire::Value& value) { return Writer().render(value); }
} // namespace spor::detail
