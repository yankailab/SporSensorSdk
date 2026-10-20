#include "spor/detail/json.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <locale>
#include <stdexcept>

namespace {
using V = spor::wire::Value;
using spor::detail::parse_json;
using spor::detail::to_json;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template <typename F> void rejects(F operation) {
    bool threw = false;
    try { operation(); } catch (const std::runtime_error&) { threw = true; }
    check(threw, "invalid JSON/value accepted");
}
bool same_bits(double a, double b) {
    std::uint64_t x, y; std::memcpy(&x, &a, sizeof(x)); std::memcpy(&y, &b, sizeof(y)); return x == y;
}
struct CommaDecimal : std::numpunct<char> {
    char do_decimal_point() const override { return ','; }
};
} // namespace

int main() {
    try {
        auto settings = parse_json(R"({"sensor":{"laser":1,"name":"Line scanner"},"enabled":true,"missing":null,"axes":[-2,3.5]})");
        check(settings.map.at("sensor").map.at("laser").unsigned_value == 1, "nested setting missing");
        settings.map.at("sensor").map.at("laser") = V::int_value(2);
        const auto updated = parse_json(to_json(settings));
        check(updated.map.at("sensor").map.at("laser").unsigned_value == 2 &&
              updated.map.at("sensor").map.at("name").string == "Line scanner" &&
              updated.map.at("enabled").boolean &&
              updated.map.at("missing").type == V::Type::Nil &&
              updated.map.at("axes").array[1].real == 3.5, "nested read/modify/write changed unrelated data");
        check(parse_json(" \t\r\nfalse \r\n").boolean == false, "whitespace parsing failed");
        check(parse_json("-9223372036854775808").signed_value == INT64_MIN, "int64 minimum failed");
        check(parse_json("18446744073709551615").unsigned_value == UINT64_MAX, "uint64 maximum failed");
        check(to_json(V::int_value(INT64_MIN)) == "-9223372036854775808", "int64 serialization failed");
        check(to_json(V::uint_value(UINT64_MAX)) == "18446744073709551615", "uint64 serialization failed");
        const auto unicode = parse_json(R"("\u0000\b\f\n\r\t\"\\\/\u4e2d\u6587\ud83d\ude80")").string;
        const std::string expected = std::string("\0\b\f\n\r\t\"\\/", 9) +
                                     "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x9a\x80";
        check(unicode == expected, "Unicode/escape decode failed");
        check(parse_json(to_json(V::string_value(unicode))).string == unicode, "Unicode/escape round trip failed");
        for (unsigned byte = 0; byte < 32; ++byte) {
            const std::string value(1, static_cast<char>(byte));
            check(parse_json(to_json(V::string_value(value))).string == value, "control-byte escape failed");
        }
        for (const auto& malformed : {
                "", " ", "+1", "01", "-01", "-", ".5", "1.", "1e", "1e+", "--1", "1 2", "nullx",
                "NaN", "Infinity", "-Infinity", "1e9999", "18446744073709551616", "-9223372036854775809",
                "[1,]", "{", "{\"x\":}", "{\"x\" 1}", "{1:2}", "{\"x\":1,}", "[,1]", "[true false]",
                "\"\\x\"", "\"\\u123\"", "\"\\uZZZZ\"", "\"\\ud800\"", "\"\\udc00\"",
                "\"\\ud800\\u1234\"", "\"\\udc00\\ud800\"", "\"unterminated",
                "{\"x\":1,\"x\":2}", "{\"x\":1,\"\\u0078\":2}"})
            rejects([&] { parse_json(malformed); });
        rejects([] { parse_json(std::string("\"a\nb\"")); });
        rejects([] { parse_json(std::string("\xef\xbb\xbf") + "null"); });
        for (const std::string& invalid_utf8 : {
                std::string("\x80"), std::string("\xc0\x80"), std::string("\xe0\x80\x80"),
                std::string("\xed\xa0\x80"), std::string("\xf4\x90\x80\x80"),
                std::string("\xf5\x80\x80\x80"), std::string("\xe2\x82"), std::string("\xc2x")}) {
            rejects([&] { parse_json("\"" + invalid_utf8 + "\""); });
            rejects([&] { to_json(V::string_value(invalid_utf8)); });
            rejects([&] { to_json(V::map_value({{invalid_utf8, V{}}})); });
        }
        for (double value : {0.0, -0.0, 0.1, -123.45678901234567, 1.2345678901234567,
                             (std::numeric_limits<double>::min)(), (std::numeric_limits<double>::max)(),
                             std::numeric_limits<double>::denorm_min()}) {
            const auto encoded = to_json(V::double_value(value));
            const auto parsed = parse_json(encoded);
            check(parsed.type == V::Type::Float64 && same_bits(parsed.real, value), "finite double bits changed");
        }
        check(std::signbit(parse_json("-0").real), "negative zero lost");
        rejects([] { to_json(V::double_value(std::numeric_limits<double>::infinity())); });
        rejects([] { to_json(V::double_value(std::numeric_limits<double>::quiet_NaN())); });
        {
            const auto previous = std::locale();
            std::locale::global(std::locale(previous, new CommaDecimal));
            try {
                check(parse_json("3.25").real == 3.25 && to_json(V::double_value(3.25)) == "3.25",
                      "JSON number depends on process locale");
            } catch (...) { std::locale::global(previous); throw; }
            std::locale::global(previous);
        }
        const std::string maximum_depth = std::string(64, '[') + "0" + std::string(64, ']');
        check(to_json(parse_json(maximum_depth)) == maximum_depth, "allowed nesting depth rejected");
        rejects([&] { parse_json("[" + maximum_depth + "]"); });
        auto too_deep = parse_json(maximum_depth);
        too_deep = V::array_value({std::move(too_deep)});
        rejects([&] { to_json(too_deep); });
        rejects([] { parse_json(std::string(4 * 1024 * 1024 + 1, ' ')); });
        rejects([] { to_json(V::string_value(std::string(4 * 1024 * 1024, 'x'))); });
        rejects([] { to_json(V::string_value(std::string(1024 * 1024, '\0'))); });
        std::string excessive_nodes = "[0";
        for (std::size_t i = 1; i < 262144; ++i) excessive_nodes += ",0";
        excessive_nodes += "]";
        rejects([&] { parse_json(excessive_nodes); });
        rejects([] { to_json(V::array_value(std::vector<V>(262144))); });
        std::cout << "JSON codec tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
