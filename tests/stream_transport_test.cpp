#include "spor/stream.hpp"
#include "spor/detail/tcp.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <future>
#include <iostream>
#include <string>
#include <utility>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Socket = spor::detail::SocketHandle;
using Clock = std::chrono::steady_clock;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

struct OwnedSocket {
    Socket value = spor::detail::invalid_socket;
    OwnedSocket() = default;
    explicit OwnedSocket(Socket socket) : value(socket) {}
    OwnedSocket(const OwnedSocket&) = delete;
    OwnedSocket& operator=(const OwnedSocket&) = delete;
    ~OwnedSocket() { close(); }
    void close() {
        if (value != spor::detail::invalid_socket) spor::detail::close_socket(value);
        value = spor::detail::invalid_socket;
    }
};
struct Listener : OwnedSocket {
    std::uint16_t port = 0;
    Listener() {
        spor::detail::ensure_network();
        value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        check(value != spor::detail::invalid_socket, "mock socket failed");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(bind(value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0, "mock bind failed");
        check(listen(value, 2) == 0, "mock listen failed");
#ifdef _WIN32
        int len = sizeof(address);
#else
        socklen_t len = sizeof(address);
#endif
        check(getsockname(value, reinterpret_cast<sockaddr*>(&address), &len) == 0, "mock getsockname failed");
        port = ntohs(address.sin_port);
    }
    Socket accept_one() {
        spor::detail::ready(value, false, Clock::now() + std::chrono::seconds(3));
        const auto accepted = accept(value, nullptr, nullptr);
        check(accepted != spor::detail::invalid_socket, "mock accept failed");
        int one = 1;
        if (setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one)) != 0) {
            spor::detail::close_socket(accepted);
            throw std::runtime_error("mock TCP_NODELAY failed");
        }
        return accepted;
    }
};
Bytes read_exact(Socket s, std::size_t size) {
    Bytes bytes(size); std::size_t offset = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (offset < size) {
        spor::detail::ready(s, false, deadline);
        const auto n = recv(s, reinterpret_cast<char*>(bytes.data() + offset), static_cast<int>(size - offset), 0);
        check(n > 0, "mock peer closed early");
        offset += static_cast<std::size_t>(n);
    }
    return bytes;
}
void send_bytes(Socket s, const Bytes& bytes, bool fragmented = false) {
    std::size_t offset = 0, fragment = 0;
    const std::array<std::size_t, 6> cuts{1, 2, 1, 3, 7, 17};
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (offset < bytes.size()) {
        spor::detail::ready(s, true, deadline);
        const auto size = fragmented ? std::min(bytes.size() - offset, cuts[fragment++ % cuts.size()])
                                    : bytes.size() - offset;
        const auto n = send(s, reinterpret_cast<const char*>(bytes.data() + offset), static_cast<int>(size),
#ifdef _WIN32
                            0
#else
                            MSG_NOSIGNAL
#endif
                            );
        check(n > 0, "mock send failed");
        offset += static_cast<std::size_t>(n);
    }
}
void expect_closed(Socket s) {
    spor::detail::ready(s, false, Clock::now() + std::chrono::seconds(3));
    char byte = 0;
    const auto n = recv(s, &byte, 1, 0);
    if (n == 0) return;
    // An abortive close is also acceptable when rejecting malformed input.
    if (n < 0) {
        const auto e = spor::detail::socket_error();
#ifdef _WIN32
        if (e == WSAECONNRESET) return;
#else
        if (e == ECONNRESET) return;
#endif
    }
    throw std::runtime_error("stream did not close both sockets");
}
void integer(Bytes& out, std::uint64_t value, unsigned width, bool little = false) {
    for (unsigned i = 0; i < width; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * (little ? i : width - i - 1))));
}
void text(Bytes& out, const std::string& value) {
    integer(out, value.size(), 4); out.insert(out.end(), value.begin(), value.end());
}
void real(Bytes& out, double value) {
    std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); integer(out, bits, 8, true);
}
Bytes legacy_profile() {
    // Minimal independent uncompressed legacy fixture: one uniform top line.
    Bytes bytes;
    text(bytes, "2.6.0.2");
    text(bytes, "AB7AB0CB-75CB-47B6-8F5F-842A4F964621");
    integer(bytes, 7, 8); integer(bytes, 12345, 8); integer(bytes, 9, 8);
    bytes.insert(bytes.end(), {1, 0}); // Top present, bottom absent.
    integer(bytes, 1, 4); // One top line.
    bytes.insert(bytes.end(), {1, 1}); // Ordered, uniform.
    for (const double v : {0.5, 0.25, -1.0, 0.0, -5.0, 5.0, 10.0, 2.0}) real(bytes, v);
    integer(bytes, 3, 4);
    integer(bytes, 4, 2); integer(bytes, static_cast<std::uint16_t>(-8), 2); integer(bytes, 32000, 2);
    bytes.push_back(0); // No brightness.
    return bytes;
}
Bytes measurement_notification() {
    // Exact 57-byte SDK packet captured with measurement output enabled:
    // frame 22 and zero measurement blocks, encoded as two MessagePack integers.
    Bytes bytes;
    text(bytes, "2.6.0.2");
    text(bytes, "4612934F-F5D0-44DA-8360-7EE3DB6C2DCB");
    integer(bytes, 2, 4);
    bytes.insert(bytes.end(), {0x16, 0x00});
    return bytes;
}
Bytes zmtp_frame(const Bytes& body, std::uint8_t flags = 0, bool long_length = false) {
    Bytes result{static_cast<std::uint8_t>(flags | (long_length ? 2 : 0))};
    check(long_length || body.size() <= 255, "short mock frame too large");
    integer(result, body.size(), long_length ? 8 : 1);
    result.insert(result.end(), body.begin(), body.end()); return result;
}
std::pair<std::uint8_t, Bytes> receive_frame(Socket s) {
    const auto flag = read_exact(s, 1)[0];
    const auto length = read_exact(s, (flag & 2) ? 8 : 1);
    std::size_t size = 0;
    for (auto b : length) size = (size << 8) | b;
    check(size <= 65536, "oversized client mock frame");
    return {flag, read_exact(s, size)};
}
Bytes ready(const std::string& socket_type) {
    Bytes result{5, 'R','E','A','D','Y', 11, 'S','o','c','k','e','t','-','T','y','p','e'};
    integer(result, socket_type.size(), 4);
    result.insert(result.end(), socket_type.begin(), socket_type.end());
    return result;
}
enum class Scenario { good, flags, oversized, multipart, timeout, bad_greeting, bad_ready, truncated };
const char* name(Scenario scenario) {
    switch (scenario) {
    case Scenario::good: return "fragmented/coalesced profiles, interleaved measurements and PING";
    case Scenario::flags: return "invalid ZMTP flags";
    case Scenario::oversized: return "oversized ZMTP length";
    case Scenario::multipart: return "unexpected multipart message";
    case Scenario::timeout: return "receive timeout";
    case Scenario::bad_greeting: return "invalid greeting";
    case Scenario::bad_ready: return "invalid READY socket type";
    case Scenario::truncated: return "truncated ZMTP frame";
    }
    return "unknown";
}
void verify_profile(const std::vector<spor::ProfileFrame>& frames) {
    check(frames.size() == 1, "wrong decoded frame count");
    const auto& frame = frames[0];
    check(frame.frame_id == 7 && frame.timestamp == 12345 && frame.encoder == 9, "wrong decoded stamps");
    check(frame.lines.size() == 1 && frame.lines[0].points.size() == 3, "wrong decoded line dimensions");
    const auto& points = frame.lines[0].points;
    check(points[0].valid && points[0].x == -1.0 && points[0].z == 3.0, "wrong first X/Z");
    check(points[1].valid && points[1].x == -0.5 && points[1].z == 0.0, "wrong second X/Z");
    check(!points[2].valid && points[2].x == 0.0 && points[2].z == spor::invalid_coordinate,
          "invalid sample was not preserved");
}
void run_case(Scenario scenario) {
    Listener service_listener, pub_listener;
    auto mock = std::async(std::launch::async, [&] {
        OwnedSocket service(service_listener.accept_one()), publisher(pub_listener.accept_one());
        const auto client_greeting = read_exact(publisher.value, 64);
        check(client_greeting[0] == 0xff && client_greeting[9] == 0x7f &&
              client_greeting[10] == 3 && client_greeting[11] == 0 &&
              std::equal(client_greeting.begin() + 12, client_greeting.begin() + 16, "NULL"),
              "client did not advertise ZMTP 3.0 NULL");
        Bytes greeting(64);
        greeting[0] = 0xff; greeting[9] = 0x7f; greeting[10] = 3; greeting[11] = 1;
        std::copy_n("NULL", 4, greeting.begin() + 12);
        if (scenario == Scenario::bad_greeting) greeting[12] = 'X';
        send_bytes(publisher.value, greeting, true);
        if (scenario == Scenario::bad_greeting) {
            expect_closed(publisher.value); expect_closed(service.value); return;
        }
        const auto client_ready = receive_frame(publisher.value);
        check(client_ready.first == 4 && client_ready.second == ready("SUB"), "incorrect client READY");
        send_bytes(publisher.value, zmtp_frame(ready(scenario == Scenario::bad_ready ? "PULL" : "PUB"), 4), true);
        if (scenario == Scenario::bad_ready) {
            expect_closed(publisher.value); expect_closed(service.value); return;
        }
        check(read_exact(publisher.value, 3) == Bytes({0, 1, 1}), "missing empty-topic subscription");
        switch (scenario) {
        case Scenario::good: {
            send_bytes(service.value, Bytes{0xab, 0xcd, 0xef}); // Opaque service bytes should be discarded.
            send_bytes(publisher.value, zmtp_frame(Bytes{4,'P','I','N','G',0,10,'t','e','s','t'}, 4), true);
            const auto pong = receive_frame(publisher.value);
            check(pong.first == 4 && pong.second == Bytes({4,'P','O','N','G','t','e','s','t'}), "incorrect PONG context");
            // Measurements can share this PUB stream. Each receive() must skip
            // them and return the next profile, never an early empty result.
            // Different ZMTP length encodings are coalesced and fragmented in TCP.
            auto payload = zmtp_frame(measurement_notification());
            const auto first = zmtp_frame(legacy_profile(), 0, true);
            payload.insert(payload.end(), first.begin(), first.end());
            const auto measurement = zmtp_frame(measurement_notification());
            payload.insert(payload.end(), measurement.begin(), measurement.end());
            const auto second = zmtp_frame(legacy_profile());
            payload.insert(payload.end(), second.begin(), second.end());
            send_bytes(publisher.value, payload, true);
            break;
        }
        case Scenario::flags: send_bytes(publisher.value, Bytes{0x80}); break;
        case Scenario::oversized: {
            Bytes header{2}; integer(header, 4097, 8); send_bytes(publisher.value, header, true); break;
        }
        case Scenario::multipart: send_bytes(publisher.value, Bytes{1, 0}); break;
        case Scenario::timeout: break; // Let receive deadline expire.
        case Scenario::truncated:
            send_bytes(publisher.value, Bytes{2, 0, 0, 0}); publisher.close();
            expect_closed(service.value); return;
        default: throw std::runtime_error("unexpected scenario");
        }
        expect_closed(publisher.value); expect_closed(service.value);
    });
    spor::StreamOptions options;
    options.address = "127.0.0.1";
    options.data_port = service_listener.port;
    options.publish_port = pub_listener.port;
    options.timeout = std::chrono::milliseconds(750);
    options.limits.max_message_bytes = 4096;
    spor::ProfileStream stream(options);
    check(!stream.connected(), "constructor opened network connections");
    bool failed = false;
    std::string error;
    try {
        stream.connect();
        check(stream.connected(), "connect did not mark stream connected");
        verify_profile(stream.receive());
        verify_profile(stream.receive());
    } catch (const std::runtime_error& e) { failed = true; error = e.what(); }
    if (scenario == Scenario::good) {
        if (failed) throw std::runtime_error(error);
        stream.disconnect();
    } else {
        check(failed, "invalid peer or timeout did not throw");
        check(!stream.connected(), "failed operation left stream connected");
    }
    mock.get();
}
} // namespace

int main() {
    for (const auto scenario : {Scenario::good, Scenario::flags, Scenario::oversized, Scenario::multipart,
                               Scenario::timeout, Scenario::bad_greeting, Scenario::bad_ready, Scenario::truncated}) {
        try { run_case(scenario); }
        catch (const std::exception& e) {
            std::cerr << name(scenario) << ": " << e.what() << "\n";
            return 1;
        }
    }
    std::cout << "Stream loopback transport tests passed (8 scenarios)\n";
    return 0;
}
