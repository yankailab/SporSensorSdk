#pragma once
#include "spor/profile.hpp"
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace spor {
struct StreamOptions {
    std::string address;
    std::uint16_t data_port = 10062;
    // Zero means data_port - 3, matching the vendor SDK.
    std::uint16_t publish_port = 0;
    std::string protocol_version = "2.6.0.2";
    std::chrono::milliseconds timeout{3000};
    ProfileLimits limits;
    bool allow_unverified_compression = false;
};

// Single receiving thread. Connect before starting acquisition.
// Uses TCP + the ZMTP 3.0 NULL/SUB protocol, implemented without libzmq.
// No background queue and no intentional dropping: receive promptly to avoid
// TCP backlog. Move frames to your own bounded processing queue if needed.
class ProfileStream {
public:
    explicit ProfileStream(StreamOptions);
    ~ProfileStream();
    ProfileStream(const ProfileStream&) = delete;
    ProfileStream& operator=(const ProfileStream&) = delete;
    void connect();
    void disconnect() noexcept;
    bool connected() const noexcept;
    // Returns every frame in one application message. Skips metadata packets.
    // A timeout, disconnect or malformed packet closes the stream. Reconnect
    // explicitly; a fast stream then needs its metadata header again.
    std::vector<ProfileFrame> receive();
    const ProfileDecoder& decoder() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace spor
