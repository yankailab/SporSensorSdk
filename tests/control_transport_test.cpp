#include "spor/control.hpp"
#include "spor/detail/tcp.hpp"
#include <future>
#include <iostream>
#include <limits>

namespace {
using V = spor::wire::Value;
using Socket = spor::detail::SocketHandle;
using Clock = std::chrono::steady_clock;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct OwnedSocket {
    Socket value = spor::detail::invalid_socket;
    ~OwnedSocket() { if (value != spor::detail::invalid_socket) spor::detail::close_socket(value); }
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
        const auto result = accept(value, nullptr, nullptr);
        check(result != spor::detail::invalid_socket, "mock accept failed");
        return result;
    }
};
std::vector<std::uint8_t> read_exact(Socket s, std::size_t size) {
    std::vector<std::uint8_t> bytes(size);
    std::size_t offset = 0;
    while (offset < size) {
        spor::detail::ready(s, false, Clock::now() + std::chrono::seconds(3));
        const auto n = recv(s, reinterpret_cast<char*>(bytes.data() + offset), static_cast<int>(size - offset), 0);
        check(n > 0, "mock peer closed early");
        offset += static_cast<std::size_t>(n);
    }
    return bytes;
}
std::vector<V> receive_command(Socket s, const std::string& expected_guid) {
    auto header = read_exact(s, 8);
    const auto size = (std::uint32_t(header[4]) << 24) | (std::uint32_t(header[5]) << 16) |
                      (std::uint32_t(header[6]) << 8) | header[7];
    check(size < 8192, "unbounded mock command length");
    auto body = read_exact(s, size);
    header.insert(header.end(), body.begin(), body.end());
    spor::wire::FrameDecoder decoder;
    const auto frames = decoder.push(header.data(), header.size());
    check(frames.size() == 1, "bad command framing");
    auto values = spor::wire::decode(frames[0]);
    check(values.size() >= 2 && values[0].string == "2.6.0.2" && values[1].string == expected_guid,
          "incorrect request version or GUID");
    return values;
}
void send_bytes(Socket s, const std::vector<std::uint8_t>& bytes, bool fragmented) {
    std::size_t pos = 0;
    while (pos != bytes.size()) {
        spor::detail::ready(s, true, Clock::now() + std::chrono::seconds(3));
        const auto count = fragmented ? std::size_t(1) : bytes.size() - pos;
        const auto n = send(s, reinterpret_cast<const char*>(bytes.data() + pos), static_cast<int>(count),
#ifdef _WIN32
                            0
#else
                            MSG_NOSIGNAL
#endif
                            );
        check(n > 0, "mock send failed"); pos += static_cast<std::size_t>(n);
    }
}
}
int main() {
    try {
        Listener notification, control;
        auto mock = std::async(std::launch::async, [&] {
            OwnedSocket notify{notification.accept_one()}, command{control.accept_one()};
            const auto query = receive_command(command.value, "36003A11-97A7-4FC8-A01A-254BAF774A74");
            check(query.size() == 3 && query[2].type == V::Type::Array &&
                  query[2].array.size() == 1 && query[2].array[0].string == "GateOnExternalInput",
                  "incorrect settings query");
            send_bytes(notify.value, spor::wire::frame({}), true);
            // Irrelevant broadcasts must not satisfy the pending query.
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("8D28F952-B56D-41D1-8940-EAFB8973E2A4"),
                V::uint_value(0)})), false);
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("36003A11-97A7-4FC8-A01A-254BAF774A74"),
                V::uint_value(0), V::map_value({{"GateOnExternalInput", V::string_value("0")}})})), true);
            // Exercise both compact and full uint32 encodings, without a signed
            // conversion or unit change. These values test the wire, not sensor limits.
            for (const std::uint32_t us : {std::uint32_t(1), std::uint32_t(123456), UINT32_MAX}) {
                const auto exposure = receive_command(command.value, "4E7853AD-DCB5-4798-A9AC-418BFFD799DD");
                check(exposure.size() == 3 && exposure[2].type == V::Type::Unsigned &&
                      exposure[2].unsigned_value == us, "exposure lost microseconds or uint32 precision");
                send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                    V::string_value("2.6.0.2"), V::string_value("4E7853AD-DCB5-4798-A9AC-418BFFD799DD"),
                    V::uint_value(0)})), true);
            }
            const auto area = receive_command(command.value, "842E7DAB-7427-413A-ABBA-885EB35D40D4");
            check(area.size() == 4 && area[2].type == V::Type::Unsigned && area[2].unsigned_value == 3 &&
                  area[3].type == V::Type::Array && area[3].array.size() == 4, "incorrect area apply encoding");
            const double expected_area[] = {40.5, 60.25, -10.75, 12.125};
            for (std::size_t i = 0; i < 4; ++i)
                check(area[3].array[i].type == V::Type::Float64 && area[3].array[i].real == expected_area[i],
                      "sensor area coordinate order or float64 encoding changed");
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("842E7DAB-7427-413A-ABBA-885EB35D40D4"),
                V::uint_value(0)})), false);
            const auto rejected_area = receive_command(command.value, "842E7DAB-7427-413A-ABBA-885EB35D40D4");
            check(rejected_area.size() == 4 && rejected_area[2].unsigned_value == 3,
                  "area apply did not await the second operation result");
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("842E7DAB-7427-413A-ABBA-885EB35D40D4"),
                V::uint_value(9)})), false);
            const auto reset = receive_command(command.value, "842E7DAB-7427-413A-ABBA-885EB35D40D4");
            check(reset.size() == 4 && reset[2].type == V::Type::Unsigned && reset[2].unsigned_value == 4 &&
                  reset[3].type == V::Type::Array && reset[3].array.size() == 4, "incorrect area reset encoding");
            for (const auto& coordinate : reset[3].array)
                check(coordinate.type == V::Type::Float64 && coordinate.real == 0, "area reset array must be four float64 zeros");
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("842E7DAB-7427-413A-ABBA-885EB35D40D4"),
                V::uint_value(0)})), false);
            const auto mode = receive_command(command.value, "75589271-C2EA-4C55-A3C9-08789A0A1080");
            check(mode.size() == 3 && mode[2].unsigned_value == 1, "incorrect scan mode");
            send_bytes(notify.value, spor::wire::frame(spor::wire::encode({
                V::string_value("2.6.0.2"), V::string_value("75589271-C2EA-4C55-A3C9-08789A0A1080"),
                V::uint_value(9)})), false);
            const auto rate = receive_command(command.value, "79E3B2E9-0B22-4579-B875-C64FE8EA5220");
            check(rate.size() == 3 && rate[2].type == V::Type::Float32 && rate[2].real == 99.5, "incorrect rate");
            // No acknowledgment: client must time out and close rather than reuse a stale GUID.
            spor::detail::ready(command.value, false, Clock::now() + std::chrono::seconds(3));
            char byte;
            check(recv(command.value, &byte, 1, 0) == 0, "timeout did not close command channel");
        });
        spor::Options options;
        options.address = "127.0.0.1";
        options.control_port = control.port;
        options.notification_port = notification.port;
        options.timeout = std::chrono::milliseconds(500);
        spor::ControlClient client(options);
        check(!client.connected(), "constructor connected unexpectedly");
        client.connect();
        const auto settings = client.get_settings({"GateOnExternalInput"});
        check(settings.at("GateOnExternalInput") == "0", "fragmented settings reply failed");
        bool rejected_exposure = false;
        try { client.set_exposure_us(0); } catch (const std::invalid_argument&) { rejected_exposure = true; }
        check(rejected_exposure && client.connected(), "zero exposure reached the wire or disconnected the client");
        for (const std::uint32_t us : {std::uint32_t(1), std::uint32_t(123456), UINT32_MAX})
            client.set_exposure_us(us);
        const auto nan = std::numeric_limits<double>::quiet_NaN();
        const auto infinity = std::numeric_limits<double>::infinity();
        for (const spor::SensorArea invalid : {
                 spor::SensorArea{0, 1, 0, 0}, spor::SensorArea{-1, 1, 0, 0},
                 spor::SensorArea{1, 0, 0, 0}, spor::SensorArea{1, -1, 0, 0},
                 spor::SensorArea{nan, 1, 0, 0}, spor::SensorArea{1, nan, 0, 0},
                 spor::SensorArea{infinity, 1, 0, 0}, spor::SensorArea{1, infinity, 0, 0},
                 spor::SensorArea{1, 1, nan, 0}, spor::SensorArea{1, 1, infinity, 0},
                 spor::SensorArea{1, 1, 0, nan}, spor::SensorArea{1, 1, 0, -infinity}}) {
            bool rejected_area = false;
            try { client.set_sensor_area(invalid); } catch (const std::invalid_argument&) { rejected_area = true; }
            check(rejected_area && client.connected(), "invalid area reached the wire or disconnected the client");
        }
        client.set_sensor_area({40.5, 60.25, -10.75, 12.125});
        bool rejected_area = false;
        try { client.set_sensor_area({40000, 60000, -10000, 12000}); }
        catch (const spor::SensorError& e) { rejected_area = e.error_code == 9; }
        check(rejected_area && client.connected(), "sensor area device rejection was lost or disconnected the client");
        client.reset_sensor_area();
        bool rejected = false;
        try { client.set_scan_mode(1); }
        catch (const spor::SensorError& e) { rejected = e.error_code == 9; }
        check(rejected && client.connected(), "device error lost or incorrectly disconnected");
        bool timed_out = false;
        try { client.set_scan_rate(99.5f); }
        catch (const std::runtime_error&) { timed_out = true; }
        check(timed_out && !client.connected(), "timeout did not invalidate connection");
        mock.get();
        std::cout << "Control loopback transport tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
