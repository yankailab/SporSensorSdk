#include "spor/control.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using V = spor::wire::Value;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
template <typename F> void rejects(F operation) {
    bool rejected = false;
    try { operation(); } catch (const std::exception&) { rejected = true; }
    check(rejected, "Malformed input was accepted");
}
}
int main() {
    try {
        const std::vector<V> values{
            V::string_value("2.6.0.2"),
            V::string_value("36003A11-97A7-4FC8-A01A-254BAF774A74"),
            V::uint_value(0),
            V::map_value({{"GateOnExternalInput", V::string_value("false")}})};
        const auto payload = spor::wire::encode(values);
        const auto decoded = spor::wire::decode(payload);
        check(decoded.size() == 4, "Concatenated objects missing");
        check(decoded[3].map.at("GateOnExternalInput").string == "false", "Settings map round trip failed");
        const auto request = spor::wire::encode({V::string_value("2.6.0.2"),
            V::string_value("8D28F952-B56D-41D1-8940-EAFB8973E2A4"), V::boolean_value(false)});
        check(request.front() == 0xa7 && request.back() == 0xc2, "Known MessagePack command bytes incorrect");
        const auto framed = spor::wire::frame(payload);
        check(framed[3] == payload.size() + 4 && framed[7] == payload.size(), "Nested frame lengths wrong");

        // Every possible split, byte-at-a-time framing, and coalesced messages.
        for (std::size_t split = 0; split <= framed.size(); ++split) {
            spor::wire::FrameDecoder parser;
            auto a = parser.push(framed.data(), split);
            auto b = parser.push(framed.data() + split, framed.size() - split);
            a.insert(a.end(), b.begin(), b.end());
            check(a.size() == 1 && a[0] == payload && parser.buffered_bytes() == 0, "Split frame failed");
        }
        spor::wire::FrameDecoder parser;
        std::size_t delivered = 0;
        for (const auto& byte : framed) delivered += parser.push(&byte, 1).size();
        check(delivered == 1, "Byte-at-a-time frame failed");
        std::vector<std::uint8_t> three;
        for (int i = 0; i < 3; ++i) three.insert(three.end(), framed.begin(), framed.end());
        check(parser.push(three.data(), three.size()).size() == 3, "Coalesced frames failed");
        const auto noop = spor::wire::frame({});
        auto noops = parser.push(noop.data(), noop.size());
        check(noops.size() == 1 && noops[0].empty(), "Empty vendor notification failed");
        auto bad_frame = framed; bad_frame[3] ^= 1;
        rejects([&] { spor::wire::FrameDecoder p; p.push(bad_frame.data(), bad_frame.size()); });
        rejects([&] { spor::wire::FrameDecoder p(1); p.push(framed.data(), framed.size()); });
        rejects([] { spor::wire::decode({0xdb, 0xff, 0xff, 0xff, 0xff}); });
        rejects([] { spor::wire::decode({0xdd, 0x7f, 0xff, 0xff, 0xff}); });
        rejects([] { spor::wire::decode({0xcf, 0x00}); });
        rejects([] { spor::wire::decode({0x81, 0x01, 0x02}); });
        rejects([] { spor::wire::decode({0x82, 0xa1, 'k', 1, 0xa1, 'k', 2}); });
        rejects([] { spor::wire::decode(std::vector<std::uint8_t>(40, 0x91)); });
        for (std::int64_t n : {INT64_MIN, std::int64_t(INT32_MIN), std::int64_t(-32769),
                              std::int64_t(-128), std::int64_t(-33), std::int64_t(-1)}) {
            const auto roundtrip = spor::wire::decode(spor::wire::encode({V::int_value(n)}));
            check(roundtrip[0].signed_value == n, "Signed integer round trip failed");
        }
        const auto numeric = spor::wire::decode(spor::wire::encode({
            V::uint_value(UINT64_MAX), V::float_value(123.25f), V::double_value(-9.125)}));
        check(numeric[0].unsigned_value == UINT64_MAX && numeric[1].real == 123.25 &&
              numeric[2].real == -9.125, "Numeric round trip failed");
        std::cout << "Control codec tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
