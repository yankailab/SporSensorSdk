#include "spor/stream.hpp"
#include "spor/detail/tcp.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <utility>

namespace spor {
namespace {
using Bytes = std::vector<std::uint8_t>;
using Clock = detail::Clock;
void exact(detail::TcpSocket& socket, std::uint8_t* bytes, std::size_t size,
           Clock::time_point deadline) {
    std::size_t offset = 0;
    while (offset < size)
        offset += socket.read(bytes + offset, size - offset, deadline);
}
struct ZmtpFrame { std::uint8_t flags; Bytes bytes; };
ZmtpFrame read_frame(detail::TcpSocket& socket, std::size_t limit,
                     Clock::time_point deadline) {
    std::uint8_t flags = 0;
    exact(socket, &flags, 1, deadline);
    if ((flags & ~7) != 0 || ((flags & 4) && (flags & 1)))
        throw std::runtime_error("Invalid ZMTP flags");
    std::array<std::uint8_t, 8> length{};
    const std::size_t width = (flags & 2) ? 8 : 1;
    exact(socket, length.data(), width, deadline);
    std::uint64_t size = 0;
    for (std::size_t i = 0; i < width; ++i) size = (size << 8) | length[i];
    if (size > limit) throw std::runtime_error("ZMTP frame exceeds configured limit");
    Bytes bytes(static_cast<std::size_t>(size));
    exact(socket, bytes.data(), bytes.size(), deadline);
    return {flags, std::move(bytes)};
}
std::string command_name(const Bytes& bytes) {
    if (bytes.empty() || bytes[0] == 0 || bytes[0] > bytes.size() - 1)
        throw std::runtime_error("Malformed ZMTP command");
    return std::string(bytes.begin() + 1, bytes.begin() + 1 + bytes[0]);
}
void send_command(detail::TcpSocket& socket, const Bytes& bytes,
                  Clock::time_point deadline) {
    if (bytes.size() > 255) throw std::runtime_error("ZMTP command too large");
    Bytes frame{4, static_cast<std::uint8_t>(bytes.size())};
    frame.insert(frame.end(), bytes.begin(), bytes.end());
    socket.write_all(frame, deadline);
}
void handshake(detail::TcpSocket& socket, Clock::time_point deadline) {
    // Announce 3.0: this selects 3.0 subscription messages even for 3.1 peers.
    Bytes greeting(64);
    greeting[0] = 0xff; greeting[9] = 0x7f; greeting[10] = 3;
    std::copy_n("NULL", 4, greeting.begin() + 12);
    socket.write_all(greeting, deadline);
    std::array<std::uint8_t, 64> peer{};
    exact(socket, peer.data(), peer.size(), deadline);
    if (peer[0] != 0xff || peer[9] != 0x7f || peer[10] != 3 ||
        !std::equal(peer.begin() + 12, peer.begin() + 16, "NULL") ||
        std::any_of(peer.begin() + 16, peer.begin() + 32, [](auto b) { return b != 0; }) ||
        peer[32] != 0)
        throw std::runtime_error("Expected ZMTP 3.x NULL publisher");
    const Bytes ready{5,'R','E','A','D','Y',11,'S','o','c','k','e','t','-','T','y','p','e',
                      0,0,0,3,'S','U','B'};
    send_command(socket, ready, deadline);
    const auto response = read_frame(socket, 65536, deadline);
    if (!(response.flags & 4) || command_name(response.bytes) != "READY")
        throw std::runtime_error("Publisher did not send ZMTP READY");
    std::map<std::string, std::string> properties;
    std::size_t pos = 6;
    const auto& b = response.bytes;
    while (pos < b.size()) {
        const std::size_t n = b[pos++];
        if (n == 0 || n > b.size() - pos) throw std::runtime_error("Malformed READY property");
        const std::string key(b.begin() + pos, b.begin() + pos + n); pos += n;
        if (b.size() - pos < 4) throw std::runtime_error("Truncated READY property");
        std::size_t len = 0;
        for (int i = 0; i < 4; ++i) len = (len << 8) | b[pos++];
        if (len > b.size() - pos) throw std::runtime_error("Truncated READY value");
        if (!properties.emplace(key, std::string(b.begin() + pos, b.begin() + pos + len)).second)
            throw std::runtime_error("Duplicate READY property");
        pos += len;
    }
    const auto type = properties.find("Socket-Type");
    if (type == properties.end() || (type->second != "PUB" && type->second != "XPUB"))
        throw std::runtime_error("Peer is not a PUB/XPUB socket");
    socket.write_all(Bytes{0, 1, 1}, deadline); // Empty topic = all messages.
}
} // namespace

struct ProfileStream::Impl {
    explicit Impl(StreamOptions o)
        : options(std::move(o)),
          decoder(options.limits, options.protocol_version, options.allow_unverified_compression) {
        if (options.address.empty() || options.data_port < 4 ||
            options.timeout.count() <= 0 || options.timeout > std::chrono::hours(1) ||
            options.limits.max_message_bytes == 0)
            throw std::invalid_argument("Invalid stream options");
    }
    StreamOptions options;
    ProfileDecoder decoder;
    detail::TcpSocket service, subscriber;
    bool is_connected = false;
    void close() noexcept { subscriber.close(); service.close(); is_connected = false; }
    void drain_service(Clock::time_point deadline) {
        // Vendor SDK keeps this connection open and discards any received bytes.
        // Bound each drain so a noisy channel cannot starve profiles.
        std::array<std::uint8_t, 8192> discard;
        for (int i = 0; i < 8 && service.available(); ++i)
            (void)service.read(discard.data(), discard.size(), deadline);
    }
    Bytes message(Clock::time_point deadline) {
        Bytes message;
        std::size_t parts = 0;
        for (;;) {
            auto frame = read_frame(subscriber, options.limits.max_message_bytes, deadline);
            if (frame.flags & 4) {
                const auto name = command_name(frame.bytes);
                if (name == "PING") {
                    const auto offset = std::size_t(1) + frame.bytes[0];
                    if (frame.bytes.size() < offset + 2 || frame.bytes.size() - offset - 2 > 16)
                        throw std::runtime_error("Malformed ZMTP PING");
                    Bytes pong{4,'P','O','N','G'};
                    pong.insert(pong.end(), frame.bytes.begin() + offset + 2, frame.bytes.end());
                    send_command(subscriber, pong, deadline);
                } else if (name == "ERROR") {
                    throw std::runtime_error("Publisher returned ZMTP ERROR");
                } else if (name != "PONG") {
                    throw std::runtime_error("Unsupported ZMTP command: " + name);
                }
                continue;
            }
            if (++parts > 64 || frame.bytes.size() > options.limits.max_message_bytes - message.size())
                throw std::runtime_error("ZMTP message exceeds configured limits");
            // Sensor's SDK publishes one part. Reject multipart rather than
            // silently combining topic/envelope bytes with the profile packet.
            if (parts != 1 || (frame.flags & 1))
                throw std::runtime_error("Unexpected multipart SDK profile message");
            return std::move(frame.bytes);
        }
    }
};
ProfileStream::ProfileStream(StreamOptions options) : impl_(new Impl(std::move(options))) {}
ProfileStream::~ProfileStream() = default;
void ProfileStream::connect() {
    impl_->close(); impl_->decoder.reset();
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        impl_->service.open(impl_->options.address, impl_->options.data_port, deadline);
        const auto port = impl_->options.publish_port ? impl_->options.publish_port
            : static_cast<std::uint16_t>(impl_->options.data_port - 3);
        impl_->subscriber.open(impl_->options.address, port, deadline);
        handshake(impl_->subscriber, deadline);
        impl_->is_connected = true;
    } catch (...) { impl_->close(); throw; }
}
void ProfileStream::disconnect() noexcept { impl_->close(); }
bool ProfileStream::connected() const noexcept { return impl_->is_connected; }
const ProfileDecoder& ProfileStream::decoder() const noexcept { return impl_->decoder; }
std::vector<ProfileFrame> ProfileStream::receive() {
    if (!impl_->is_connected) throw std::runtime_error("ProfileStream is not connected");
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        for (;;) {
            impl_->drain_service(deadline);
            auto frames = impl_->decoder.decode(impl_->message(deadline));
            if (!frames.empty()) return frames;
        }
    } catch (...) { impl_->close(); throw; }
}
} // namespace spor
