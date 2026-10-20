#include "spor/profile.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace spor {
namespace {

constexpr const char* legacy_guid = "AB7AB0CB-75CB-47B6-8F5F-842A4F964621";
constexpr const char* fast_header_guid = "C5225972-FEEB-4E54-B33B-787C12A5451A";
constexpr const char* fast_frame_guid = "C86EA1C0-517F-4FF5-8350-5A0D43D01B6A";
constexpr const char* init_guid = "7658469B-D59F-4EB6-B8B1-FFB934C81D55";
constexpr const char* measurement_guid = "4612934F-F5D0-44DA-8360-7EE3DB6C2DCB";

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& data) : data_(data) {}
    std::size_t remaining() const { return data_.size() - pos_; }
    void require(std::size_t n) const {
        if (n > remaining()) throw ProfileDecodeError("Truncated profile message");
    }
    std::uint8_t u8() { require(1); return data_[pos_++]; }
    bool boolean() {
        const auto v = u8();
        if (v > 1) throw ProfileDecodeError("Invalid boolean in profile message");
        return v != 0;
    }
    std::uint64_t integer(std::size_t n, bool little) {
        require(n);
        std::uint64_t v = 0;
        if (little) {
            for (std::size_t i = 0; i < n; ++i)
                v |= std::uint64_t(data_[pos_++]) << (i * 8);
        } else {
            for (std::size_t i = 0; i < n; ++i)
                v = (v << 8) | data_[pos_++];
        }
        return v;
    }
    std::uint32_t be32() { return static_cast<std::uint32_t>(integer(4, false)); }
    std::uint64_t be64() { return integer(8, false); }
    std::uint64_t le64() { return integer(8, true); }
    int signed16(bool little) {
        const auto v = static_cast<unsigned>(integer(2, little));
        return v < 32768 ? static_cast<int>(v) : static_cast<int>(v) - 65536;
    }
    double le_double() {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559,
                      "IEEE-754 binary64 is required");
        const auto bits = le64();
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        if (!std::isfinite(value))
            throw ProfileDecodeError("Non-finite profile metadata");
        return value;
    }
    std::string string(std::size_t maximum = 1024 * 1024) {
        const auto n = be32();
        if (n > maximum) throw ProfileDecodeError("Profile string exceeds limit");
        require(n);
        std::string value(reinterpret_cast<const char*>(data_.data() + pos_), n);
        pos_ += n;
        return value;
    }
    void skip_string(std::size_t maximum) {
        const auto n = be32();
        if (n > maximum) throw ProfileDecodeError("Profile string exceeds limit");
        require(n);
        pos_ += n;
    }
    void end() const {
        if (remaining()) throw ProfileDecodeError("Unexpected trailing profile bytes");
    }
private:
    const std::vector<std::uint8_t>& data_;
    std::size_t pos_ = 0;
};

ProfileMetadata metadata(Reader& r) {
    ProfileMetadata m;
    m.is_order = r.boolean();
    m.uniform = r.boolean();
    m.resolution_x = r.le_double();
    m.resolution_z = r.le_double();
    m.x_begin = r.le_double();
    m.x_end = r.le_double();
    m.z_begin = r.le_double();
    m.z_end = r.le_double();
    m.trans_x = r.le_double();
    m.trans_z = r.le_double();
    return m;
}

std::size_t limited(std::uint64_t n, std::size_t maximum, const char* field) {
    if (n > maximum) throw ProfileDecodeError(std::string(field) + " exceeds limit");
    return static_cast<std::size_t>(n);
}

void budget_points(std::size_t n, std::size_t& used, const ProfileLimits& limits) {
    if (used > limits.max_points_per_message ||
        n > limits.max_points_per_message - used)
        throw ProfileDecodeError("Total profile point count exceeds limit");
    used += n;
}

bool raw_valid(int v) { return v >= -30000 && v <= 30000; }

void legacy_group(Reader& r, ProfileFrame& frame, ProfileSide side,
                  const ProfileLimits& limits, std::size_t& used) {
    const auto line_count = limited(r.be32(), limits.max_lines_per_group, "Line count");
    for (std::size_t index = 0; index < line_count; ++index) {
        ProfileLine line;
        line.side = side;
        line.line_index = index;
        line.metadata = metadata(r);
        const auto& m = line.metadata;
        const auto n = limited(r.be32(), limits.max_points_per_line, "Point count");
        budget_points(n, used, limits);
        // Verify available bytes before allocation. This also avoids overflow
        // from untrusted counts, since division is used for the size check.
        if (n > r.remaining() / 2) throw ProfileDecodeError("Truncated Z array");
        std::vector<int> z(n);
        for (auto& v : z) v = r.signed16(false);
        std::vector<int> x;
        if (!m.uniform) {
            const auto nx = limited(r.be32(), limits.max_points_per_line, "X count");
            if (nx != n) throw ProfileDecodeError("Profile X/Z lengths differ");
            if (nx > r.remaining() / 2) throw ProfileDecodeError("Truncated X array");
            x.resize(nx);
            for (auto& v : x) v = r.signed16(false);
        }
        line.points.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            auto& point = line.points[i];
            point.valid = raw_valid(z[i]) && (m.uniform || raw_valid(x[i]));
            if (m.uniform) point.x = static_cast<double>(i) * m.resolution_x + m.x_begin;
            if (point.valid) {
                if (!m.uniform) point.x = x[i] * m.resolution_x + m.trans_x;
                point.z = z[i] * m.resolution_z + m.trans_z;
            }
        }
        line.has_brightness = r.boolean();
        if (line.has_brightness) {
            r.require(n);
            line.brightness.resize(n);
            for (auto& value : line.brightness) value = r.u8();
        }
        frame.lines.push_back(std::move(line));
    }
}

void compressed_line(Reader& r, ProfileLine& line, std::uint64_t blocks,
                     bool brightness, bool reverse, const ProfileLimits& limits,
                     std::size_t& used) {
    // The SDK's length field counts 8-byte blocks, not profile points.
    if (blocks > r.remaining() / 8)
        throw ProfileDecodeError("Truncated compressed profile block");
    const auto bytes = static_cast<std::size_t>(blocks) * 8;
    const auto& m = line.metadata;
    if (!(m.resolution_x > 0))
        throw ProfileDecodeError("Compressed profile needs positive X resolution");
    const double rounded = std::round((m.x_end - m.x_begin) / m.resolution_x);
    if (!std::isfinite(rounded) || rounded < 0 ||
        rounded > static_cast<double>(limits.max_points_per_line))
        throw ProfileDecodeError("Invalid compressed profile output count");
    const auto count = static_cast<std::size_t>(rounded);
    budget_points(count, used, limits);
    line.points.resize(count);
    line.has_brightness = brightness;
    if (brightness) line.brightness.resize(count);
    // Compressed data omits sampled points; vendor InsertLine interpolates
    // them. This path is opt-in until checked against a vendor stream.
    std::size_t output = 0;
    auto emit = [&](int z, int intensity) {
        if (output >= count) return;
        const auto dst = reverse ? count - 1 - output : output;
        auto& point = line.points[dst];
        point.x = static_cast<double>(output) * m.resolution_x + m.x_begin + m.trans_x;
        point.valid = raw_valid(z);
        point.z = point.valid ? z * m.resolution_z + m.trans_z : invalid_coordinate;
        if (brightness)
            line.brightness[dst] = point.valid ? static_cast<std::uint8_t>(intensity) : 0;
        ++output;
    };
    auto interpolate = [&](int a, int b, int ia, int ib) {
        if (!raw_valid(a) || !raw_valid(b)) {
            emit(32222, 0);
        } else {
            // Preserve separate floating operations and truncation used
            // in SDK v2.6.0.2's InsertLine.
            emit(static_cast<int>((2.0 * a) / 3.0 + b / 3.0),
                 static_cast<int>((2.0 * ia) / 3.0 + ib / 3.0));
        }
    };
    std::size_t consumed = 0;
    std::size_t reduced = 0;
    bool need_high = true;
    unsigned high = 0;
    int previous = 0, previous_intensity = 0;
    while (consumed < bytes) {
        if (need_high) {
            high = r.u8();
            if (++consumed == bytes) break;
        }
        int intensity = 0;
        if (brightness) {
            intensity = r.u8();
            if (++consumed == bytes) break;
        }
        const auto low = r.u8();
        if (++consumed == bytes) break;
        const auto word = (high << 8) | (low & 0xfe);
        const int z = word < 32768 ? static_cast<int>(word) : static_cast<int>(word) - 65536;
        if (reduced == 0) {
            emit(z, intensity);
        } else if (reduced % 2 == 1) {
            interpolate(z, previous, intensity, previous_intensity);
        } else {
            interpolate(previous, z, previous_intensity, intensity);
            emit(z, intensity);
        }
        previous = z;
        previous_intensity = intensity;
        ++reduced;
        need_high = (low & 1) != 0;
    }
    while (output < count) emit(32222, 0);
}

} // namespace

ProfileDecoder::ProfileDecoder(ProfileLimits limits, std::string expected_version,
                               bool allow_unverified_compression)
    : limits_(limits), expected_version_(std::move(expected_version)),
      allow_unverified_compression_(allow_unverified_compression) {}

void ProfileDecoder::reset() {
    version_.clear();
    has_fast_header_ = false;
    parse_mode_ = 0;
    fast_metadata_ = {};
    fast_brightness_ = false;
}

std::vector<ProfileFrame> ProfileDecoder::decode(const std::vector<std::uint8_t>& message) {
    if (message.size() > limits_.max_message_bytes)
        throw ProfileDecodeError("Profile message exceeds size limit");
    Reader r(message);
    const auto version = r.string(128);
    const auto guid = r.string(128);
    if (!expected_version_.empty() && version != expected_version_)
        throw UnsupportedProfileFormat("Unexpected profile protocol version: " + version);
    if (!version_.empty() && version != version_) {
        reset();
        throw ProfileDecodeError("Protocol version changed; reconnect and reset decoder");
    }
    version_ = version;
    std::vector<ProfileFrame> frames;
    std::size_t used = 0;

    if (guid == init_guid) {
        // Configuration JSON is not needed for either supported profile format.
        r.string(limits_.max_message_bytes);
        r.end();
        return frames;
    }
    if (guid == measurement_guid) {
        // The vendor multiplexes measurement blocks with profiles on this PUB
        // channel. BoardMessage's BlockDataTraits branch writes one BE32-length
        // byte string. Validate that envelope without decoding its MessagePack
        // measurement contents; this profile-only API produces no frame for it.
        // Recognize only this proven GUID, leaving unknown message types errors.
        r.skip_string(limits_.max_message_bytes);
        r.end();
        return frames;
    }
    if (guid == fast_header_guid) {
        // A malformed replacement must invalidate the old header.
        has_fast_header_ = false;
        const auto mode = r.u8();
        const auto m = metadata(r);
        const auto brightness = r.boolean();
        r.end();
        parse_mode_ = mode;
        fast_metadata_ = m;
        fast_brightness_ = brightness;
        has_fast_header_ = true;
        return frames;
    }
    if (guid == legacy_guid) {
        ProfileFrame frame;
        frame.frame_id = r.be64();
        frame.timestamp = r.be64();
        frame.encoder = r.be64();
        const auto top = r.boolean();
        const auto bottom = r.boolean();
        if (top) legacy_group(r, frame, ProfileSide::top, limits_, used);
        if (bottom) legacy_group(r, frame, ProfileSide::bottom, limits_, used);
        r.end();
        frames.push_back(std::move(frame));
        return frames;
    }
    if (guid != fast_frame_guid)
        throw UnsupportedProfileFormat("Unsupported data message GUID: " + guid);
    if (!has_fast_header_)
        throw ProfileDecodeError("Fast profile received before its header");
    if (!fast_metadata_.uniform)
        throw UnsupportedProfileFormat("Nonuniform fast profiles are unsupported by vendor parser");
    const auto mode = parse_mode_;
    const bool compressed = mode == 10 || mode == 11 || mode == 15 || mode == 16;
    if ((mode != 0 && mode != 1 && mode != 5 && mode != 6 && !compressed) ||
        (compressed && !allow_unverified_compression_))
        throw UnsupportedProfileFormat(
            "Fast profile parse mode " + std::to_string(mode) +
            " is not enabled; disable sensor compression or explicitly opt in to its unverified decoder");
    const bool brightness = mode == 1 || mode == 6 || mode == 11 || mode == 16;
    const bool reverse = mode == 5 || mode == 6 || mode == 15 || mode == 16;
    const auto count = limited(r.le64(), limits_.max_frames_per_message, "Frame count");
    if (count > r.remaining() / 32)
        throw ProfileDecodeError("Truncated fast frame headers");
    frames.reserve(count);
    for (std::size_t f = 0; f < count; ++f) {
        ProfileFrame frame;
        frame.frame_id = r.le64();
        frame.timestamp = r.le64();
        frame.encoder = r.le64();
        const auto wire_count = r.le64();
        if (compressed) {
            ProfileLine line;
            line.metadata = fast_metadata_;
            compressed_line(r, line, wire_count, brightness, reverse, limits_, used);
            frame.lines.push_back(std::move(line));
            frames.push_back(std::move(frame));
            continue;
        }
        const auto n = limited(wire_count, limits_.max_points_per_line, "Point count");
        budget_points(n, used, limits_);
        if (n > r.remaining() / (brightness ? 4 : 2))
            throw ProfileDecodeError("Truncated fast profile samples");
        ProfileLine line;
        line.metadata = fast_metadata_;
        line.points.resize(n);
        line.has_brightness = brightness;
        if (brightness) line.brightness.resize(n);
        const auto& m = line.metadata;
        for (std::size_t i = 0; i < n; ++i) {
            const auto z = r.signed16(true);
            const auto destination = reverse ? n - 1 - i : i;
            auto& point = line.points[destination];
            point.x = static_cast<double>(i) * m.resolution_x + m.x_begin;
            point.valid = raw_valid(z);
            point.z = point.valid ? z * m.resolution_z + m.trans_z : invalid_coordinate;
            if (brightness) {
                line.brightness[destination] = r.u8();
                r.u8(); // Padding byte in the vendor's 4-byte sample.
            }
        }
        frame.lines.push_back(std::move(line));
        frames.push_back(std::move(frame));
    }
    r.end();
    return frames;
}

} // namespace spor
