#include "spor/ui.hpp"
#include "spor/detail/json.hpp"
#include "spor/detail/tcp.hpp"
#include <array>
#include <atomic>
#include <future>
#include <iostream>
#include <thread>

namespace {
using V = spor::wire::Value;
using Bytes = std::vector<std::uint8_t>;
using Handle = spor::detail::SocketHandle;
using Clock = std::chrono::steady_clock;
constexpr const char* server_ip = "127.0.0.2";
constexpr const char* client_ip = "127.0.0.1";
const std::string topic = "@/mock@/Profilomete/frontend/json";
void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
sockaddr_in address(const char* ip, std::uint16_t port) {
    sockaddr_in result{}; result.sin_family = AF_INET; result.sin_port = htons(port);
    check(inet_pton(AF_INET, ip, &result.sin_addr) == 1, "mock bad address"); return result;
}
struct Socket {
    Handle value = spor::detail::invalid_socket;
    Socket() = default;
    explicit Socket(int type) {
        spor::detail::ensure_network(); value = socket(AF_INET, type, 0);
        check(value != spor::detail::invalid_socket, "mock socket failed");
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (value != spor::detail::invalid_socket) spor::detail::close_socket(value); }
};
void bind_socket(Socket& s, const char* ip, std::uint16_t port) {
    const auto endpoint = address(ip, port);
    check(bind(s.value, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) == 0, "mock bind failed");
}
std::uint16_t port(Handle s) {
    sockaddr_in local{};
#ifdef _WIN32
    int size = sizeof(local);
#else
    socklen_t size = sizeof(local);
#endif
    check(getsockname(s, reinterpret_cast<sockaddr*>(&local), &size) == 0, "mock getsockname failed");
    return ntohs(local.sin_port);
}
struct Listener : Socket {
    Listener() : Socket(SOCK_STREAM) {
        bind_socket(*this, server_ip, 0); check(listen(value, 2) == 0, "mock listen failed");
    }
    void accept_into(Socket& other) {
        spor::detail::ready(value, false, Clock::now() + std::chrono::seconds(5));
        other.value = accept(value, nullptr, nullptr);
        check(other.value != spor::detail::invalid_socket, "mock accept failed");
    }
};
Bytes read(Handle s, std::size_t n) {
    Bytes result(n); std::size_t offset = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (offset < n) {
        spor::detail::ready(s, false, deadline);
        const auto count = recv(s, reinterpret_cast<char*>(result.data() + offset), static_cast<int>(n - offset), 0);
        check(count > 0, "mock stream closed"); offset += static_cast<std::size_t>(count);
    }
    return result;
}
void write(Handle s, const Bytes& bytes) {
    std::size_t offset = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (offset < bytes.size()) {
        spor::detail::ready(s, true, deadline);
        const auto count = send(s, reinterpret_cast<const char*>(bytes.data() + offset),
                                static_cast<int>(bytes.size() - offset),
#ifdef _WIN32
                                0
#else
                                MSG_NOSIGNAL
#endif
                                );
        check(count > 0, "mock stream write failed"); offset += static_cast<std::size_t>(count);
    }
}
void send_part(Handle s, const std::string& part, std::uint8_t flags) {
    Bytes bytes{static_cast<std::uint8_t>(flags | (part.size() > 255 ? 2 : 0))};
    for (unsigned i = part.size() > 255 ? 8 : 1; i; --i)
        bytes.push_back(static_cast<std::uint8_t>(part.size() >> (8 * (i - 1))));
    bytes.insert(bytes.end(), part.begin(), part.end()); write(s, bytes);
}
std::pair<std::uint8_t, std::string> read_part(Handle s) {
    const auto flags = read(s, 1)[0]; const auto length = read(s, flags & 2 ? 8 : 1);
    std::size_t n = 0; for (auto byte : length) n = (n << 8) | byte;
    check(n <= 65536, "mock oversized frame");
    const auto bytes = read(s, n); return {flags, std::string(bytes.begin(), bytes.end())};
}
std::vector<std::string> read_message(Handle s) {
    std::vector<std::string> parts;
    do {
        auto part = read_part(s); check(!(part.first & 4), "mock unexpected command");
        parts.push_back(std::move(part.second)); check(parts.size() <= 16, "mock too many parts");
        if (!(part.first & 1)) return parts;
    } while (true);
}
void send_message(Handle s, const std::vector<std::string>& parts) {
    for (std::size_t i = 0; i < parts.size(); ++i) send_part(s, parts[i], i + 1 < parts.size() ? 1 : 0);
}
void handshake(Handle s, const std::string& type) {
    Bytes greeting(64); greeting[0] = 0xff; greeting[9] = 0x7f; greeting[10] = 3;
    std::copy_n("NULL", 4, greeting.begin() + 12); write(s, greeting);
    const auto peer = read(s, 64); check(peer[0] == 0xff && peer[10] == 3, "mock wrong greeting");
    std::string ready("\5READY\13Socket-Type", 18);
    ready.append(3, '\0'); ready.push_back(static_cast<char>(type.size())); ready += type;
    send_part(s, ready, 4);
    const auto peer_ready = read_part(s);
    check((peer_ready.first & 4) && peer_ready.second.substr(0, 6) == std::string("\5READY", 6),
          "mock missing READY");
}
void udp_send(Handle s, const V& json, std::uint16_t destination) {
    const auto text = spor::detail::to_json(json);
    Bytes packet{static_cast<std::uint8_t>(text.size()), static_cast<std::uint8_t>(text.size() >> 8)};
    packet.insert(packet.end(), text.begin(), text.end());
    const auto target = address(client_ip, destination);
    const auto sent = sendto(s, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()), 0,
                             reinterpret_cast<const sockaddr*>(&target), sizeof(target));
#ifdef _WIN32
    // Initial advertisements can precede the client's bind; Windows reports the
    // resulting loopback ICMP port-unreachable on a later UDP operation.
    if (sent < 0 && spor::detail::socket_error() == WSAECONNRESET) return;
#endif
    check(sent == static_cast<int>(packet.size()), "mock announcement failed");
}
V advertisement(const std::string& topic_name, std::uint16_t tcp_port, bool service) {
    std::map<std::string, V> publication{
        {"topic", V::string_value(topic_name)}, {"address", V::string_value("tcp://" + std::string(server_ip) + ":" + std::to_string(tcp_port))},
        {"process_uuid", V::string_value("mock-process")}, {"node_uuid", V::string_value("mock-node")},
        {"scope", V::uint_value(2)}};
    publication[service ? "srv_pub" : "msg_pub"] = service
        ? V::map_value({{"socket_id", V::string_value("mock-service")},
                        {"request_type", V::string_value("Transport.Message")}, {"response_type", V::string_value("Transport.Message")}})
        : V::map_value({{"ctrl", V::string_value("unused")}, {"msg_type", V::string_value("Transport.Message")}});
    return V::map_value({{"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
                         {"process_uuid", V::string_value("mock-process")}, {"type", V::uint_value(1)},
                         {"pub", V::map_value(std::move(publication))}});
}
} // namespace

int main() {
    try {
        Listener pub_listener, request_listener, result_ack_listener;
        Socket announcements(SOCK_DGRAM), service_discovery(SOCK_DGRAM);
        int one = 1;
        check(setsockopt(announcements.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one)) == 0,
              "mock UDP reuse failed");
        bind_socket(announcements, server_ip, 10317);
        check(setsockopt(service_discovery.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one)) == 0,
              "mock UDP reuse failed");
        bind_socket(service_discovery, server_ip, 10318);
        const auto pub_ad = advertisement(topic, port(pub_listener.value), false);
        const auto request_ad = advertisement(topic + "_req_rep", port(request_listener.value), true);
        std::promise<V> service_advertisement;
        auto service_ad = service_advertisement.get_future();
        std::atomic<bool> finished{false};
        auto discovery = std::async(std::launch::async, [&] {
            bool supplied = false;
            const auto deadline = Clock::now() + std::chrono::seconds(6);
            while (!finished && Clock::now() < deadline) {
                udp_send(announcements.value, pub_ad, 10317); udp_send(service_discovery.value, request_ad, 10318);
                if (spor::detail::ready(service_discovery.value, false, Clock::now(), true)) {
                    std::array<char, 65536> data{};
                    const auto size = recvfrom(service_discovery.value, data.data(), static_cast<int>(data.size()), 0, nullptr, nullptr);
#ifdef _WIN32
                    if (size < 0 && spor::detail::socket_error() == WSAECONNRESET) continue;
#endif
                    check(size >= 2, "mock invalid discovery datagram");
                    const auto doc = spor::detail::parse_json(std::string(data.data() + 2, static_cast<std::size_t>(size - 2)));
                    const auto publication = doc.map.find("pub");
                    if (!supplied && publication != doc.map.end() &&
                        publication->second.map.at("topic").string == topic + "_frontend_response_to_backend") {
                        service_advertisement.set_value(publication->second); supplied = true;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            check(supplied, "mock did not receive reverse-service advertisement");
        });
        auto server = std::async(std::launch::async, [&] {
            Socket pub, request;
            pub_listener.accept_into(pub); handshake(pub.value, "PUB");
            check(read_message(pub.value)[0] == std::string(1, '\1') + topic, "mock wrong subscription");
            request_listener.accept_into(request); handshake(request.value, "ROUTER");
            const auto command = read_message(request.value);
            check(command.size() == 8 && command[0] == topic + "_req_rep", "mock wrong request");
            const auto json = spor::detail::parse_json(command[5]);
            const auto runtime = json.map.at("run_time_guid").string;
            check(service_ad.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "mock missing result service");
            const auto advertised = service_ad.get();
            const auto target = advertised.map.at("address").string;
            const auto separator = target.rfind(':');
            const auto client_port = static_cast<std::uint16_t>(std::stoul(target.substr(separator + 1)));
            Socket reverse(SOCK_STREAM);
            bind_socket(reverse, server_ip, 0);
            const auto client_endpoint = address(client_ip, client_port);
            check(::connect(reverse.value, reinterpret_cast<const sockaddr*>(&client_endpoint), sizeof(client_endpoint)) == 0,
                  "mock reverse connect failed");
            handshake(reverse.value, "ROUTER"); // No Identity property, as observed on the sensor.
            const auto result = V::map_value({
                {"guid", V::string_value("different-result-guid")}, {"run_time_guid", V::string_value(runtime)},
                {"error", V::map_value({{"error_code", V::uint_value(0)}})}, {"result", V::string_value("verified")}});
            const auto batch = V::map_value({{"guid", V::string_value("batch-guid")},
                {"run_time_guid", V::string_value("unrelated")}, {"cmds", V::array_value({result})}});
            // Deliberately never connect to command[1], the dispatch-ACK endpoint.
            send_message(reverse.value, {topic + "_frontend_response_to_backend",
                "tcp://" + std::string(server_ip) + ":" + std::to_string(port(result_ack_listener.value)),
                "mock-response-id", "mock-node", "mock-request-id", spor::detail::to_json(batch),
                "Transport.Message", "Transport.Message"});
            Socket acknowledgment;
            result_ack_listener.accept_into(acknowledgment); handshake(acknowledgment.value, "ROUTER");
            const auto ack = read_message(acknowledgment.value);
            check(ack.size() == 5 && ack[0] == topic + "_frontend_response_to_backend" &&
                  ack[1] == "mock-node" && ack[2] == "mock-request-id" && ack[3] == "{}" && ack[4] == "1",
                  "mock wrong reverse-result acknowledgment");
        });
        spor::UiOptions options;
        options.address = server_ip; options.local_address = client_ip; options.timeout = std::chrono::milliseconds(3000);
        spor::UiClient client(options);
        client.connect();
        bool rejected = false;
        try { client.invoke(V::map_value({{"guid", V::string_value("unsafe-missing-common-fields")}})); }
        catch (const std::invalid_argument&) { rejected = true; }
        check(rejected && client.connected(), "unsafe command schema was not rejected before sending");
        const auto result = client.invoke(V::map_value({
            {"guid", V::string_value("request-guid")}, {"name", V::string_value("MockGet")},
            {"description", V::string_value("")}, {"group", V::uint_value(0)}}));
        check(result.map.at("result").string == "verified" && result.map.at("guid").string == "different-result-guid",
              "reverse result without dispatch ACK did not complete");
        client.disconnect(); finished = true;
        server.get(); discovery.get();
        std::cout << "UI reverse-result-before-dispatch-ACK test passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
