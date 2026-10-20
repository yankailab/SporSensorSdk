#include "spor/ui.hpp"
#include "spor/detail/json.hpp"
#include "spor/detail/tcp.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>
#include <utility>

namespace spor {
namespace {
using V = wire::Value;
using Bytes = std::vector<std::uint8_t>;
using Handle = detail::SocketHandle;
using Clock = detail::Clock;
constexpr std::size_t max_message = 4 * 1024 * 1024;
constexpr std::size_t max_parts = 16;
constexpr const char* discovery_group = "239.255.0.7";

std::string uuid() {
    static std::atomic<std::uint64_t> counter{0};
    std::random_device random;
    std::array<std::uint8_t, 16> bytes{};
    for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
    const auto count = ++counter;
    for (unsigned i = 0; i < 8; ++i) bytes[8 + i] ^= static_cast<std::uint8_t>(count >> (8 * i));
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    std::string result;
    constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) result.push_back('-');
        result.push_back(digits[bytes[i] >> 4]); result.push_back(digits[bytes[i] & 15]);
    }
    return result;
}
const V* field(const V& value, const std::string& key) {
    if (value.type != V::Type::Map) return nullptr;
    const auto found = value.map.find(key);
    return found == value.map.end() ? nullptr : &found->second;
}
std::string string_field(const V& value, const std::string& key) {
    const auto* found = field(value, key);
    return found && found->type == V::Type::String ? found->string : std::string{};
}
bool ends_with(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}
void nonblocking(Handle s) {
#ifdef _WIN32
    u_long one = 1;
    if (ioctlsocket(s, FIONBIO, &one) != 0) detail::fail_socket("UI nonblocking", detail::socket_error());
#else
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0)
        detail::fail_socket("UI nonblocking", detail::socket_error());
#endif
}
struct NativeSocket {
    Handle value = detail::invalid_socket;
    NativeSocket() = default;
    NativeSocket(const NativeSocket&) = delete;
    NativeSocket& operator=(const NativeSocket&) = delete;
    ~NativeSocket() { close(); }
    void close() noexcept {
        if (value != detail::invalid_socket) detail::close_socket(value);
        value = detail::invalid_socket;
    }
    void create(int type) {
        close(); detail::ensure_network();
        value = socket(AF_INET, type, 0);
        if (value == detail::invalid_socket) detail::fail_socket("UI socket", detail::socket_error());
#ifndef _WIN32
        if (value >= FD_SETSIZE) { close(); throw std::runtime_error("UI socket exceeds select limit"); }
#endif
    }
};
sockaddr_in ipv4(const std::string& address, std::uint16_t port) {
    sockaddr_in result{}; result.sin_family = AF_INET; result.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &result.sin_addr) != 1)
        throw std::invalid_argument("UI requires numeric IPv4 addresses");
    return result;
}
sockaddr_in socket_address(Handle s) {
    sockaddr_in address{};
#ifdef _WIN32
    int size = sizeof(address);
#else
    socklen_t size = sizeof(address);
#endif
    if (getsockname(s, reinterpret_cast<sockaddr*>(&address), &size) != 0)
        detail::fail_socket("UI getsockname", detail::socket_error());
    return address;
}
std::string route_address(const std::string& remote) {
    NativeSocket route; route.create(SOCK_DGRAM);
    const auto peer = ipv4(remote, 10318);
    if (::connect(route.value, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0)
        detail::fail_socket("UI route lookup", detail::socket_error());
    const auto local = socket_address(route.value);
    std::array<char, INET_ADDRSTRLEN> text{};
    if (!inet_ntop(AF_INET, &local.sin_addr, text.data(), text.size()))
        detail::fail_socket("UI local address", detail::socket_error());
    return text.data();
}

class Channel {
public:
    void close() noexcept { client_.reset(); accepted_.close(); }
    void open(const std::string& address, std::uint16_t port, Clock::time_point deadline) {
        close(); client_.reset(new detail::TcpSocket); client_->open(address, port, deadline);
    }
    void accept_from(Handle listener, const std::string& remote, Clock::time_point deadline) {
        close();
        const auto wanted = ipv4(remote, 0).sin_addr.s_addr;
        for (;;) {
            detail::ready(listener, false, deadline);
            sockaddr_in peer{};
#ifdef _WIN32
            int size = sizeof(peer);
#else
            socklen_t size = sizeof(peer);
#endif
            accepted_.value = accept(listener, reinterpret_cast<sockaddr*>(&peer), &size);
            if (accepted_.value == detail::invalid_socket) {
                const auto e = detail::socket_error();
                if (detail::would_block(e) || detail::interrupted(e)) continue;
                detail::fail_socket("UI callback accept", e);
            }
            if (peer.sin_addr.s_addr != wanted) { accepted_.close(); continue; }
#ifndef _WIN32
            if (accepted_.value >= FD_SETSIZE) { close(); throw std::runtime_error("UI callback exceeds select limit"); }
#endif
            nonblocking(accepted_.value);
            int one = 1;
            if (setsockopt(accepted_.value, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one)) != 0)
                detail::fail_socket("UI callback TCP_NODELAY", detail::socket_error());
            return;
        }
    }
    bool open() const noexcept { return client_ || accepted_.value != detail::invalid_socket; }
    bool available() const {
        return client_ ? client_->available() : detail::ready(accepted_.value, false, Clock::now(), true);
    }
    std::size_t read(std::uint8_t* data, std::size_t size, Clock::time_point deadline) {
        if (client_) return client_->read(data, size, deadline);
        for (;;) {
            detail::ready(accepted_.value, false, deadline);
            const auto n = recv(accepted_.value, reinterpret_cast<char*>(data), static_cast<int>(size), 0);
            if (n > 0) return static_cast<std::size_t>(n);
            if (n == 0) throw std::runtime_error("UI callback connection closed");
            const auto e = detail::socket_error();
            if (!detail::would_block(e) && !detail::interrupted(e)) detail::fail_socket("UI callback recv", e);
        }
    }
    void write(const Bytes& bytes, Clock::time_point deadline) {
        if (client_) { client_->write_all(bytes, deadline); return; }
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            detail::ready(accepted_.value, true, deadline);
            const auto n = send(accepted_.value, reinterpret_cast<const char*>(bytes.data() + offset),
                                static_cast<int>(bytes.size() - offset),
#ifdef _WIN32
                                0
#else
                                MSG_NOSIGNAL
#endif
                                );
            if (n > 0) offset += static_cast<std::size_t>(n);
            else if (n == 0) throw std::runtime_error("UI callback connection closed");
            else {
                const auto e = detail::socket_error();
                if (!detail::would_block(e) && !detail::interrupted(e)) detail::fail_socket("UI callback send", e);
            }
        }
    }
private:
    std::unique_ptr<detail::TcpSocket> client_;
    NativeSocket accepted_;
};
void exact(Channel& channel, std::uint8_t* bytes, std::size_t size, Clock::time_point deadline) {
    std::size_t offset = 0;
    while (offset < size) offset += channel.read(bytes + offset, size - offset, deadline);
}
void big_endian(Bytes& bytes, std::uint64_t value, unsigned width) {
    for (unsigned i = width; i != 0; --i) bytes.push_back(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
}
void send_frame(Channel& channel, const std::string& body, std::uint8_t flags, Clock::time_point deadline) {
    if (body.size() > max_message) throw std::runtime_error("UI ZMTP frame exceeds limit");
    Bytes bytes;
    bytes.push_back(static_cast<std::uint8_t>(flags | (body.size() > 255 ? 2 : 0)));
    big_endian(bytes, body.size(), body.size() > 255 ? 8 : 1);
    bytes.insert(bytes.end(), body.begin(), body.end()); channel.write(bytes, deadline);
}
struct Frame { std::uint8_t flags; std::string body; };
Frame read_frame(Channel& channel, Clock::time_point deadline) {
    std::uint8_t flags = 0; exact(channel, &flags, 1, deadline);
    if ((flags & ~7) || ((flags & 4) && (flags & 1))) throw std::runtime_error("Invalid UI ZMTP flags");
    std::array<std::uint8_t, 8> length{};
    const auto width = (flags & 2) ? 8u : 1u;
    exact(channel, length.data(), width, deadline);
    std::uint64_t size = 0;
    for (unsigned i = 0; i < width; ++i) size = (size << 8) | length[i];
    if (size > max_message) throw std::runtime_error("UI ZMTP frame exceeds limit");
    std::string body(static_cast<std::size_t>(size), '\0');
    exact(channel, reinterpret_cast<std::uint8_t*>(body.data()), body.size(), deadline);
    return {flags, std::move(body)};
}
std::string command_name(const std::string& command) {
    if (command.empty()) throw std::runtime_error("Empty UI ZMTP command");
    const auto count = static_cast<unsigned char>(command[0]);
    if (!count || count > command.size() - 1) throw std::runtime_error("Invalid UI ZMTP command");
    return command.substr(1, count);
}
void property(std::string& body, const std::string& key, const std::string& value) {
    body.push_back(static_cast<char>(key.size())); body += key;
    for (unsigned i = 4; i != 0; --i) body.push_back(static_cast<char>(value.size() >> ((i - 1) * 8)));
    body += value;
}
void handshake(Channel& channel, const std::string& type, const std::string& identity,
               Clock::time_point deadline) {
    Bytes greeting(64); greeting[0] = 0xff; greeting[9] = 0x7f; greeting[10] = 3;
    std::copy_n("NULL", 4, greeting.begin() + 12); channel.write(greeting, deadline);
    std::array<std::uint8_t, 64> peer{}; exact(channel, peer.data(), peer.size(), deadline);
    if (peer[0] != 0xff || peer[9] != 0x7f || peer[10] != 3 ||
        !std::equal(peer.begin() + 12, peer.begin() + 16, "NULL") ||
        std::any_of(peer.begin() + 16, peer.begin() + 32, [](auto b) { return b != 0; }) || peer[32] != 0)
        throw std::runtime_error("UI peer is not ZMTP 3.x NULL");
    std::string ready("\5READY", 6); property(ready, "Socket-Type", type);
    if (!identity.empty()) property(ready, "Identity", identity);
    send_frame(channel, ready, 4, deadline);
    auto reply = read_frame(channel, deadline);
    if (!(reply.flags & 4) || command_name(reply.body) != "READY")
        throw std::runtime_error("UI peer did not send READY");
    std::map<std::string, std::string> properties;
    std::size_t pos = 6;
    while (pos < reply.body.size()) {
        const auto key_size = static_cast<unsigned char>(reply.body[pos++]);
        if (!key_size || key_size > reply.body.size() - pos) throw std::runtime_error("Malformed UI READY");
        auto key = reply.body.substr(pos, key_size); pos += key_size;
        if (reply.body.size() - pos < 4) throw std::runtime_error("Truncated UI READY");
        std::uint64_t size = 0;
        for (int i = 0; i < 4; ++i) size = (size << 8) | static_cast<unsigned char>(reply.body[pos++]);
        if (size > reply.body.size() - pos) throw std::runtime_error("Truncated UI READY value");
        if (!properties.emplace(std::move(key), reply.body.substr(pos, static_cast<std::size_t>(size))).second)
            throw std::runtime_error("Duplicate UI READY property");
        pos += static_cast<std::size_t>(size);
    }
    const auto found = properties.find("Socket-Type");
    if (found == properties.end() ||
        (type == "SUB" ? (found->second != "PUB" && found->second != "XPUB") :
         type == "ROUTER" ? (found->second != "ROUTER" && found->second != "DEALER") :
         found->second != "ROUTER"))
        throw std::runtime_error("Unexpected UI peer socket type");
}
std::vector<std::string> read_message(Channel& channel, Clock::time_point deadline) {
    std::vector<std::string> parts; std::size_t total = 0;
    for (;;) {
        auto frame = read_frame(channel, deadline);
        if (frame.flags & 4) {
            const auto name = command_name(frame.body);
            if (name == "PING") {
                const auto prefix = std::size_t(1) + static_cast<unsigned char>(frame.body[0]);
                if (frame.body.size() < prefix + 2 || frame.body.size() - prefix - 2 > 16)
                    throw std::runtime_error("Malformed UI PING");
                send_frame(channel, std::string("\4PONG", 5) + frame.body.substr(prefix + 2), 4, deadline);
            } else if (name != "PONG") throw std::runtime_error("Unexpected UI ZMTP command: " + name);
            continue;
        }
        if (parts.size() == max_parts || frame.body.size() > max_message - total)
            throw std::runtime_error("UI multipart message exceeds limit");
        total += frame.body.size(); parts.push_back(std::move(frame.body));
        if (!(frame.flags & 1)) return parts;
    }
}
void send_message(Channel& channel, const std::vector<std::string>& parts, Clock::time_point deadline) {
    std::size_t total = 0;
    if (parts.empty() || parts.size() > max_parts) throw std::runtime_error("Invalid UI multipart count");
    for (const auto& part : parts) {
        if (part.size() > max_message - total) throw std::runtime_error("UI message exceeds limit");
        total += part.size();
    }
    for (std::size_t i = 0; i < parts.size(); ++i)
        send_frame(channel, parts[i], i + 1 < parts.size() ? 1 : 0, deadline);
}

void discovery_socket(NativeSocket& socket, const std::string& local, std::uint16_t port) {
    socket.create(SOCK_DGRAM);
    int one = 1;
    if (setsockopt(socket.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one)) != 0)
        detail::fail_socket("UI discovery reuse", detail::socket_error());
    const auto bind_address = ipv4("0.0.0.0", port);
    if (bind(socket.value, reinterpret_cast<const sockaddr*>(&bind_address), sizeof(bind_address)) != 0)
        detail::fail_socket("UI discovery bind", detail::socket_error());
    ip_mreq membership{};
    membership.imr_multiaddr = ipv4(discovery_group, port).sin_addr;
    membership.imr_interface = ipv4(local, port).sin_addr;
    if (setsockopt(socket.value, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&membership), sizeof(membership)) != 0 ||
        setsockopt(socket.value, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&membership.imr_interface), sizeof(membership.imr_interface)) != 0)
        detail::fail_socket("UI discovery multicast", detail::socket_error());
    nonblocking(socket.value);
}
void send_query(Handle socket, const std::string& sensor, std::uint16_t port,
                const std::string& process_id, const std::string& topic) {
    const auto query = V::map_value({
        {"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
        {"process_uuid", V::string_value(process_id)}, {"type", V::uint_value(2)},
        {"flag", V::map_value({{"relay", V::boolean_value(false)}, {"no_relay", V::boolean_value(true)}})},
        {"sub", V::map_value({{"topic", V::string_value(topic)}})}});
    const auto json = detail::to_json(query);
    if (json.size() > 65533) throw std::runtime_error("UI discovery query too large");
    Bytes bytes{static_cast<std::uint8_t>(json.size()), static_cast<std::uint8_t>(json.size() >> 8)};
    bytes.insert(bytes.end(), json.begin(), json.end());
    const auto peer = ipv4(sensor, port);
    if (sendto(socket, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), 0,
               reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != static_cast<int>(bytes.size()))
        detail::fail_socket("UI discovery send", detail::socket_error());
}
std::uint16_t endpoint_port(const std::string& endpoint, const std::string& sensor) {
    const std::string prefix = "tcp://" + sensor + ":";
    if (endpoint.compare(0, prefix.size(), prefix) != 0)
        throw std::runtime_error("Discovered UI endpoint does not match sensor address");
    const auto port_text = endpoint.substr(prefix.size());
    if (port_text.empty() || port_text.size() > 5) throw std::runtime_error("Invalid UI endpoint port");
    unsigned port = 0;
    for (char c : port_text) {
        if (c < '0' || c > '9') throw std::runtime_error("Invalid UI endpoint port");
        port = port * 10 + static_cast<unsigned>(c - '0');
    }
    if (!port || port > 65535) throw std::runtime_error("Invalid UI endpoint port");
    return static_cast<std::uint16_t>(port);
}
struct Discovery {
    std::string pub_topic, service_topic;
    std::uint16_t pub_port = 0, service_port = 0;
    V publication;
};
Discovery discover(const UiOptions& options, const std::string& local, const std::string& process,
                   Clock::time_point deadline) {
    NativeSocket messages, services;
    discovery_socket(messages, local, 10317); discovery_socket(services, local, 10318);
    Discovery result;
    if (!options.sensor_id.empty()) {
        result.pub_topic = "@/" + options.sensor_id + "@/Profilomete/frontend/json";
        result.service_topic = result.pub_topic + "_req_rep";
    }
    const auto wanted_ip = ipv4(options.address, 0).sin_addr.s_addr;
    auto next_query = Clock::now();
    auto next_heartbeat = Clock::now();
    std::size_t target_datagrams = 0;
    const auto heartbeat_json = detail::to_json(V::map_value({
        {"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
        {"process_uuid", V::string_value(process)}, {"type", V::uint_value(4)}}));
    Bytes heartbeat{static_cast<std::uint8_t>(heartbeat_json.size()),
                    static_cast<std::uint8_t>(heartbeat_json.size() >> 8)};
    heartbeat.insert(heartbeat.end(), heartbeat_json.begin(), heartbeat_json.end());
    while (!result.pub_port || !result.service_port) {
        const auto now = Clock::now();
        if (now >= deadline) {
            const std::string missing = !result.pub_port && !result.service_port ? "publisher and service" :
                                        !result.pub_port ? "publisher" : "service";
            throw std::runtime_error("UI discovery timed out on interface " + local +
                " (sensor UDP datagrams=" + std::to_string(target_datagrams) + "; missing " + missing + "). " +
                (options.sensor_id.empty()
                    ? "Set UiOptions.sensor_id to the sensor serial/topic ID to query exact topics."
                    : "Check UDP 10317/10318 multicast reception and sensor_id=" + options.sensor_id + "."));
        }
        if (now >= next_heartbeat) {
            // Unicast from each bound receive socket also establishes the
            // firewall's UDP return path before periodic multicast arrives.
            for (const auto endpoint : {std::make_pair(messages.value, std::uint16_t(10317)),
                                        std::make_pair(services.value, std::uint16_t(10318))}) {
                const auto peer = ipv4(options.address, endpoint.second);
                if (sendto(endpoint.first, reinterpret_cast<const char*>(heartbeat.data()), static_cast<int>(heartbeat.size()),
                           0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != static_cast<int>(heartbeat.size()))
                    detail::fail_socket("UI discovery heartbeat", detail::socket_error());
            }
            next_heartbeat = now + std::chrono::seconds(1);
        }
        if (now >= next_query && !result.service_topic.empty()) {
            send_query(services.value, options.address, 10318, process, result.service_topic);
            if (!result.pub_port && !result.pub_topic.empty())
                send_query(messages.value, options.address, 10317, process, result.pub_topic);
            next_query = now + std::chrono::milliseconds(250);
        }
        fd_set ready; FD_ZERO(&ready); FD_SET(messages.value, &ready); FD_SET(services.value, &ready);
        timeval wait{}; wait.tv_usec = 100000;
        const int selected = select(
#ifdef _WIN32
            0,
#else
            std::max(messages.value, services.value) + 1,
#endif
            &ready, nullptr, nullptr, &wait);
        if (selected < 0) {
            const auto e = detail::socket_error();
            if (detail::interrupted(e)) continue;
            detail::fail_socket("UI discovery select", e);
        }
        for (const auto s : {messages.value, services.value}) {
            if (!FD_ISSET(s, &ready)) continue;
            std::array<char, 65536> bytes{};
            sockaddr_in sender{};
#ifdef _WIN32
            int size = sizeof(sender);
#else
            socklen_t size = sizeof(sender);
#endif
            const auto n = recvfrom(s, bytes.data(), static_cast<int>(bytes.size()), 0,
                                   reinterpret_cast<sockaddr*>(&sender), &size);
            if (n < 0) {
                const auto e = detail::socket_error();
                if (detail::would_block(e) || detail::interrupted(e)) continue;
                detail::fail_socket("UI discovery receive", e);
            }
            if (n < 2 || sender.sin_addr.s_addr != wanted_ip) continue;
            ++target_datagrams;
            const auto count = static_cast<unsigned char>(bytes[0]) |
                               (static_cast<unsigned>(static_cast<unsigned char>(bytes[1])) << 8);
            if (count != static_cast<unsigned>(n - 2)) continue;
            const auto response = detail::parse_json(std::string(bytes.data() + 2, count));
            if (string_field(response, "type_name") != "DiscoveryMsg") continue;
            const auto* type = field(response, "type");
            if (!type || type->type != V::Type::Unsigned || type->unsigned_value != 1) continue;
            const auto* publication = field(response, "pub");
            if (!publication) continue;
            const auto topic = string_field(*publication, "topic");
            const auto address = string_field(*publication, "address");
            if (ends_with(topic, "/Profilomete/frontend/json")) {
                if (!options.sensor_id.empty() && topic != result.pub_topic) continue;
                const auto* message_pub = field(*publication, "msg_pub");
                if (!message_pub || string_field(*message_pub, "msg_type") != "Transport.Message") continue;
                result.pub_topic = topic; result.service_topic = topic + "_req_rep";
                result.pub_port = endpoint_port(address, options.address);
                result.publication = *publication;
            } else if (ends_with(topic, "/Profilomete/frontend/json_req_rep")) {
                const auto* service_pub = field(*publication, "srv_pub");
                if (!service_pub || string_field(*service_pub, "request_type") != "Transport.Message" ||
                    string_field(*service_pub, "response_type") != "Transport.Message") continue;
                if (!result.service_topic.empty() && result.service_topic != topic) continue;
                result.service_topic = topic;
                // A service advertisement also proves the frontend namespace.
                // Bootstrap its publisher query even when no message ad arrived.
                if (result.pub_topic.empty())
                    result.pub_topic = topic.substr(0, topic.size() - std::string("_req_rep").size());
                result.service_port = endpoint_port(address, options.address);
            }
        }
    }
    return result;
}
const V* find_reply(const V& value, const std::string& runtime) {
    if (value.type != V::Type::Map) return nullptr;
    if (string_field(value, "run_time_guid") == runtime) return &value;
    const auto* commands = field(value, "cmds");
    if (commands && commands->type == V::Type::Array)
        for (const auto& command : commands->array)
            if (const auto* found = find_reply(command, runtime)) return found;
    return nullptr;
}
void validate_command(const V& command, unsigned depth = 0) {
    if (depth > 64 || command.type != V::Type::Map)
        throw std::invalid_argument("UI command must be an object within the nesting limit");
    for (const auto* key : {"guid", "name", "description"}) {
        const auto* value = field(command, key);
        if (!value || value->type != V::Type::String)
            throw std::invalid_argument(std::string("UI command requires a string ") + key);
    }
    if (string_field(command, "guid").empty()) throw std::invalid_argument("UI command GUID is empty");
    if (depth != 0) {
        const auto* runtime = field(command, "run_time_guid");
        if (!runtime || runtime->type != V::Type::String)
            throw std::invalid_argument("Nested UI command requires a string run_time_guid");
    }
    const auto* group = field(command, "group");
    if (!group || !((group->type == V::Type::Unsigned && group->unsigned_value <= INT32_MAX) ||
                    (group->type == V::Type::Signed && group->signed_value >= INT32_MIN && group->signed_value <= INT32_MAX)))
        throw std::invalid_argument("UI command requires an int32 group");
    const auto* children = field(command, "cmds");
    if (children) {
        if (children->type != V::Type::Array) throw std::invalid_argument("UI command cmds must be an array");
        for (const auto& child : children->array) validate_command(child, depth + 1);
    }
}
Bytes discovery_packet(const V& value) {
    const auto json = detail::to_json(value);
    if (json.size() > 65533) throw std::runtime_error("UI announcement exceeds UDP limit");
    Bytes packet{static_cast<std::uint8_t>(json.size()), static_cast<std::uint8_t>(json.size() >> 8)};
    packet.insert(packet.end(), json.begin(), json.end()); return packet;
}
void send_discovery_packet(Handle socket, const std::string& host, std::uint16_t port, const Bytes& bytes) {
    const auto remote = ipv4(host, port);
    if (sendto(socket, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()),
               0, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) != static_cast<int>(bytes.size()))
        detail::fail_socket("UI announcement send", detail::socket_error());
}
} // namespace

struct UiClient::Impl {
    explicit Impl(UiOptions value) : options(std::move(value)) {
        if (options.address.empty() || options.timeout.count() <= 0 || options.timeout > std::chrono::hours(1))
            throw std::invalid_argument("Invalid UI client options");
        if (options.sensor_id.size() > 128 ||
            std::any_of(options.sensor_id.begin(), options.sensor_id.end(), [](unsigned char c) {
                return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                         (c >= 'A' && c <= 'Z') || c == '-' || c == '_');
            }))
            throw std::invalid_argument("Invalid UI sensor ID");
    }
    ~Impl() { close(); }
    UiOptions options;
    std::string local, process_id, node_id, response_id, callback_address;
    std::string result_identity, result_topic, result_address;
    Discovery discovery;
    NativeSocket listener, result_listener, registration_socket;
    Channel requester, subscriber, callback, result_service;
    bool is_connected = false, registered = false;
    bool service_advertised = false;
    Bytes advertise_packet, remove_packet, heartbeat_packet;
    std::thread heartbeat;
    std::mutex heartbeat_mutex;
    std::condition_variable heartbeat_condition;
    bool heartbeat_stop = true;
    std::atomic<bool> heartbeat_failed{false};
    void begin_advertising() {
        const auto publication = V::map_value({
            {"topic", V::string_value(result_topic)}, {"address", V::string_value(result_address)},
            {"process_uuid", V::string_value(process_id)}, {"node_uuid", V::string_value(node_id)},
            {"scope", V::uint_value(2)},
            {"srv_pub", V::map_value({
                {"socket_id", V::string_value(result_identity)}, {"request_type", V::string_value("Transport.Message")},
                {"response_type", V::string_value("Transport.Message")}})}});
        auto message = V::map_value({
            {"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
            {"process_uuid", V::string_value(process_id)}, {"type", V::uint_value(1)},
            {"flag", V::map_value({{"relay", V::boolean_value(false)}, {"no_relay", V::boolean_value(true)}})},
            {"pub", publication}});
        advertise_packet = discovery_packet(message);
        message.map["type"] = V::uint_value(3); remove_packet = discovery_packet(message);
        heartbeat_packet = discovery_packet(V::map_value({
            {"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
            {"process_uuid", V::string_value(process_id)}, {"type", V::uint_value(4)}}));
        send_discovery_packet(registration_socket.value, options.address, 10318, advertise_packet);
        service_advertised = true; heartbeat_stop = false; heartbeat_failed = false;
        heartbeat = std::thread([this] {
            try {
                std::unique_lock<std::mutex> lock(heartbeat_mutex);
                while (!heartbeat_condition.wait_for(lock, std::chrono::seconds(1), [this] { return heartbeat_stop; })) {
                    lock.unlock();
                    send_discovery_packet(registration_socket.value, options.address, 10318, advertise_packet);
                    send_discovery_packet(registration_socket.value, options.address, 10318, heartbeat_packet);
                    send_discovery_packet(registration_socket.value, options.address, 10317, heartbeat_packet);
                    lock.lock();
                }
            } catch (...) { heartbeat_failed = true; }
        });
    }
    void stop_advertising() noexcept {
        { std::lock_guard<std::mutex> lock(heartbeat_mutex); heartbeat_stop = true; }
        heartbeat_condition.notify_all();
        if (heartbeat.joinable()) heartbeat.join();
        if (service_advertised) {
            try { send_discovery_packet(registration_socket.value, options.address, 10318, remove_packet); } catch (...) {}
        }
        service_advertised = false;
    }
    void registration(unsigned type) {
        auto publication = discovery.publication;
        if (publication.type != V::Type::Map) throw std::runtime_error("Missing UI publication registration");
        const auto sensor_process = string_field(publication, "process_uuid");
        auto message_pub = publication.map.find("msg_pub");
        if (sensor_process.empty() || message_pub == publication.map.end() || message_pub->second.type != V::Type::Map)
            throw std::runtime_error("Malformed UI publication registration");
        publication.map["process_uuid"] = V::string_value(process_id);
        publication.map["node_uuid"] = V::string_value(node_id);
        message_pub->second.map["ctrl"] = V::string_value(sensor_process);
        const auto json = detail::to_json(V::map_value({
            {"version", V::uint_value(0)}, {"type_name", V::string_value("DiscoveryMsg")},
            {"process_uuid", V::string_value(process_id)}, {"type", V::uint_value(type)},
            {"flag", V::map_value({{"relay", V::boolean_value(false)}, {"no_relay", V::boolean_value(true)}})},
            {"pub", std::move(publication)}}));
        if (json.size() > 65533) throw std::runtime_error("UI registration exceeds UDP limit");
        Bytes bytes{static_cast<std::uint8_t>(json.size()), static_cast<std::uint8_t>(json.size() >> 8)};
        bytes.insert(bytes.end(), json.begin(), json.end());
        const auto remote = ipv4(options.address, 10317);
        if (sendto(registration_socket.value, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()),
                   0, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) != static_cast<int>(bytes.size()))
            detail::fail_socket("UI registration send", detail::socket_error());
        registered = type == 6;
    }
    void close() noexcept {
        stop_advertising();
        if (registered) { try { registration(7); } catch (...) {} }
        registered = false;
        callback.close(); requester.close(); subscriber.close(); listener.close();
        result_service.close(); result_listener.close();
        registration_socket.close();
        is_connected = false;
    }
};
UiClient::UiClient(UiOptions options) : impl_(new Impl(std::move(options))) {}
UiClient::~UiClient() = default;
void UiClient::connect() {
    impl_->close();
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        impl_->local = impl_->options.local_address.empty() ? route_address(impl_->options.address)
                                                          : impl_->options.local_address;
        impl_->process_id = uuid(); impl_->node_id = uuid(); impl_->response_id = uuid();
        impl_->discovery = discover(impl_->options, impl_->local, impl_->process_id, deadline);
        impl_->listener.create(SOCK_STREAM);
        const auto address = ipv4(impl_->local, 0);
        if (bind(impl_->listener.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(impl_->listener.value, 4) != 0)
            detail::fail_socket("UI callback listen", detail::socket_error());
        nonblocking(impl_->listener.value);
        impl_->callback_address = "tcp://" + impl_->local + ":" +
                                  std::to_string(ntohs(socket_address(impl_->listener.value).sin_port));
        impl_->result_listener.create(SOCK_STREAM);
        if (bind(impl_->result_listener.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(impl_->result_listener.value, 4) != 0)
            detail::fail_socket("UI result service listen", detail::socket_error());
        nonblocking(impl_->result_listener.value);
        impl_->result_address = "tcp://" + impl_->local + ":" +
                                 std::to_string(ntohs(socket_address(impl_->result_listener.value).sin_port));
        impl_->result_identity = uuid();
        impl_->result_topic = impl_->discovery.pub_topic + "_frontend_response_to_backend";
        impl_->subscriber.open(impl_->options.address, impl_->discovery.pub_port, deadline);
        handshake(impl_->subscriber, "SUB", {}, deadline);
        send_frame(impl_->subscriber, std::string(1, '\1') + impl_->discovery.pub_topic, 0, deadline);
        impl_->registration_socket.create(SOCK_DGRAM);
        const auto registration_address = ipv4(impl_->local, 0);
        if (bind(impl_->registration_socket.value, reinterpret_cast<const sockaddr*>(&registration_address),
                 sizeof(registration_address)) != 0)
            detail::fail_socket("UI registration bind", detail::socket_error());
        nonblocking(impl_->registration_socket.value);
        impl_->registration(6);
        impl_->requester.open(impl_->options.address, impl_->discovery.service_port, deadline);
        handshake(impl_->requester, "DEALER", uuid(), deadline);
        impl_->begin_advertising();
        impl_->is_connected = true;
    } catch (...) { impl_->close(); throw; }
}
void UiClient::disconnect() noexcept { impl_->close(); }
bool UiClient::connected() const noexcept { return impl_->is_connected; }
const std::string& UiClient::local_address() const noexcept { return impl_->local; }
const std::string& UiClient::frontend_topic() const noexcept { return impl_->discovery.pub_topic; }
wire::Value UiClient::invoke(wire::Value command) {
    if (!impl_->is_connected) throw std::runtime_error("UI client is not connected");
    validate_command(command);
    const auto guid = string_field(command, "guid");
    const auto runtime = uuid(), request_id = uuid();
    command.map["run_time_guid"] = V::string_value(runtime);
    const auto payload = detail::to_json(command);
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        // Refresh our own registration, including after an idle interval.
        impl_->registration(6);
        send_message(impl_->requester, {impl_->discovery.service_topic, impl_->callback_address,
                     impl_->response_id, impl_->node_id, request_id, payload,
                     "Transport.Message", "Transport.Message"}, deadline);
        bool dispatch_acknowledged = false;
        for (;;) {
            if (Clock::now() >= deadline)
                throw std::runtime_error(dispatch_acknowledged
                    ? "UI command result timed out; dispatch succeeded but execution outcome is unknown"
                    : "UI command result timed out; execution outcome is unknown");
            if (impl_->heartbeat_failed) throw std::runtime_error("UI discovery heartbeat failed");
            // Results and dispatch ACKs are independent asynchronous channels.
            // A matching command result is sufficient even if its dispatch ACK
            // has not arrived yet. Retain channels and discard late ACKs by ID.
            if (!impl_->callback.open() &&
                detail::ready(impl_->listener.value, false, Clock::now(), true)) {
                impl_->callback.accept_from(impl_->listener.value, impl_->options.address, deadline);
                handshake(impl_->callback, "ROUTER", impl_->response_id, deadline);
            }
            if (impl_->callback.open() && impl_->callback.available()) {
                const auto acknowledgment = read_message(impl_->callback, deadline);
                if (acknowledgment.size() != 5) throw std::runtime_error("Expected five-part UI dispatch acknowledgment");
                if (acknowledgment[0] == impl_->discovery.service_topic &&
                    acknowledgment[1] == impl_->node_id && acknowledgment[2] == request_id) {
                    if (acknowledgment[4] != "1") throw std::runtime_error("UI service rejected request dispatch");
                    const auto dispatched = detail::parse_json(acknowledgment[3]);
                    if (string_field(dispatched, "guid") != guid || string_field(dispatched, "run_time_guid") != runtime)
                        throw std::runtime_error("UI dispatch acknowledgment identifiers do not match request");
                    const auto* code = field(dispatched, "err_code");
                    const bool success = code && ((code->type == V::Type::Unsigned && code->unsigned_value == 0) ||
                                                 (code->type == V::Type::Signed && code->signed_value == 0));
                    if (!success) throw std::runtime_error("UI dispatch failed: " + string_field(dispatched, "err_msg"));
                    dispatch_acknowledged = true;
                }
            }
            if (!impl_->result_service.open() &&
                detail::ready(impl_->result_listener.value, false, Clock::now(), true)) {
                impl_->result_service.accept_from(impl_->result_listener.value, impl_->options.address, deadline);
                handshake(impl_->result_service, "ROUTER", impl_->result_identity, deadline);
            }
            if (impl_->result_service.open() && impl_->result_service.available()) {
                const auto incoming = read_message(impl_->result_service, deadline);
                if (incoming.size() != 8 || incoming[0] != impl_->result_topic ||
                    incoming[6] != "Transport.Message" || incoming[7] != "Transport.Message")
                    throw std::runtime_error("Invalid reverse UI service request");
                const auto result = detail::parse_json(incoming[5]);
                Channel acknowledgment;
                acknowledgment.open(impl_->options.address, endpoint_port(incoming[1], impl_->options.address), deadline);
                handshake(acknowledgment, "DEALER", uuid(), deadline);
                send_message(acknowledgment, {incoming[0], incoming[3], incoming[4], "{}", "1"}, deadline);
                if (const auto* matched = find_reply(result, runtime)) return *matched;
            }
            if (impl_->subscriber.available()) {
                const auto publication = read_message(impl_->subscriber, deadline);
                if (publication.size() != 4) throw std::runtime_error("Expected four-part UI publication");
                if (publication[0] != impl_->discovery.pub_topic || publication[3] != "Transport.Message") continue;
                if (endpoint_port(publication[1], impl_->options.address) != impl_->discovery.pub_port)
                    throw std::runtime_error("UI publication sender does not match discovered endpoint");
                const auto result = detail::parse_json(publication[2]);
                if (const auto* matched = find_reply(result, runtime)) return *matched;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    } catch (...) { impl_->close(); throw; }
}
} // namespace spor
