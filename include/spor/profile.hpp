#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace spor {

// Matches the invalid coordinate returned by SDK v2.6.0.2.
inline constexpr double invalid_coordinate = 1.0e9;

enum class ProfileSide { top, bottom };

struct PointXZ {
    double x = invalid_coordinate;
    double z = invalid_coordinate;
    bool valid = false;
};

struct ProfileMetadata {
    bool is_order = true;
    bool uniform = false;
    double resolution_x = 0;
    double resolution_z = 0;
    double x_begin = 0;
    double x_end = 0;
    double z_begin = 0;
    double z_end = 0;
    double trans_x = 0;
    double trans_z = 0;
};

struct ProfileLine {
    ProfileSide side = ProfileSide::top;
    std::size_t line_index = 0; // Index within top or bottom group.
    ProfileMetadata metadata;
    std::vector<PointXZ> points; // Includes invalid samples, without filtering.
    bool has_brightness = false;
    std::vector<std::uint8_t> brightness;
};

struct ProfileFrame {
    std::uint64_t frame_id = 0;
    std::uint64_t timestamp = 0; // Raw sensor stamp; time unit not assumed.
    std::uint64_t encoder = 0;   // Raw sensor encoder count.
    std::vector<ProfileLine> lines;
};

class ProfileDecodeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class UnsupportedProfileFormat : public ProfileDecodeError {
public:
    using ProfileDecodeError::ProfileDecodeError;
};

struct ProfileLimits {
    std::size_t max_message_bytes = 64 * 1024 * 1024;
    std::size_t max_frames_per_message = 4096;
    std::size_t max_lines_per_group = 64;
    std::size_t max_points_per_line = 1024 * 1024;
    std::size_t max_points_per_message = 4 * 1024 * 1024;
};

// Feed complete ZeroMQ application messages, AFTER ZMTP framing is removed.
// A decoder belongs to one stream. Call reset() after reconnecting.
// Not thread-safe; call from the receiving thread.
class ProfileDecoder {
public:
    explicit ProfileDecoder(ProfileLimits limits = {},
                            std::string expected_version = {},
                            bool allow_unverified_compression = false);

    std::vector<ProfileFrame> decode(const std::vector<std::uint8_t>& message);
    void reset();
    const std::string& protocol_version() const noexcept { return version_; }
    bool has_fast_header() const noexcept { return has_fast_header_; }
    std::uint8_t fast_parse_mode() const noexcept { return parse_mode_; }

private:
    ProfileLimits limits_;
    std::string expected_version_;
    bool allow_unverified_compression_;
    std::string version_;
    bool has_fast_header_ = false;
    std::uint8_t parse_mode_ = 0;
    ProfileMetadata fast_metadata_;
    bool fast_brightness_ = false;
};

} // namespace spor
