#include "spor/profile.hpp"
#include <stdexcept>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <fstream>
#include <iterator>

namespace {
using Bytes = std::vector<std::uint8_t>;
void check(bool value) { if (!value) throw std::runtime_error("profile test check failed"); }
void integer(Bytes& b, std::uint64_t v, unsigned n, bool little) {
    for (unsigned i = 0; i < n; ++i)
        b.push_back(static_cast<std::uint8_t>(v >> (8 * (little ? i : n - 1 - i))));
}
void text(Bytes& b, const std::string& s) {
    integer(b, s.size(), 4, false);
    b.insert(b.end(), s.begin(), s.end());
}
void real(Bytes& b, double v) {
    std::uint64_t bits;
    std::memcpy(&bits, &v, sizeof bits);
    integer(b, bits, 8, true);
}
Bytes envelope(const char* guid) {
    Bytes b;
    text(b, "fixture-v1");
    text(b, guid);
    return b;
}
void metadata(Bytes& b, bool uniform, bool is_order = true) {
    b.push_back(is_order ? 1 : 0); b.push_back(uniform ? 1 : 0);
    // resX,resZ,xBegin,xEnd,zBegin,zEnd,transX,transZ.
    for (auto v : {0.5, 0.25, -1.0, 2.0, -5.0, 5.0, 10.0, 2.0}) real(b, v);
}
Bytes legacy() {
    auto b = envelope("AB7AB0CB-75CB-47B6-8F5F-842A4F964621");
    integer(b, 1234, 8, false);
    integer(b, 5678, 8, false);
    integer(b, 9876, 8, false);
    b.push_back(1); b.push_back(1); // Both top and bottom groups.
    integer(b, 1, 4, false);
    metadata(b, false);
    integer(b, 3, 4, false);
    for (int z : {4, -8, 32000}) integer(b, static_cast<std::uint16_t>(z), 2, false);
    integer(b, 3, 4, false);
    for (int x : {6, -4, 9}) integer(b, static_cast<std::uint16_t>(x), 2, false);
    b.push_back(1); b.insert(b.end(), {5, 6, 7});
    integer(b, 1, 4, false);
    metadata(b, true);
    integer(b, 2, 4, false);
    integer(b, 30000, 2, false); integer(b, 30001, 2, false);
    b.push_back(0);
    return b;
}
Bytes fast_header(std::uint8_t mode) {
    auto b = envelope("C5225972-FEEB-4E54-B33B-787C12A5451A");
    b.push_back(mode); metadata(b, true); b.push_back(1);
    return b;
}
Bytes fast() {
    auto b = envelope("C86EA1C0-517F-4FF5-8350-5A0D43D01B6A");
    for (auto v : {1, 42, 99, 123, 3}) integer(b, v, 8, true);
    for (int i = 0; i < 3; ++i) {
        integer(b, static_cast<std::uint16_t>(i == 2 ? -30001 : (i + 1) * 4), 2, true);
        b.push_back(static_cast<std::uint8_t>(10 + i));
        b.push_back(0xa5); // Ignored padding need not be zero.
    }
    return b;
}
Bytes uniform_brightness_lines() {
    auto b = envelope("AB7AB0CB-75CB-47B6-8F5F-842A4F964621");
    // Distinct high bits detect byte-order mistakes and 32-bit truncation.
    integer(b, 0xfedcba9876543210ULL, 8, false);
    integer(b, 0x8123456789abcdefULL, 8, false);
    integer(b, 0x1020304050607080ULL, 8, false);
    b.push_back(1); b.push_back(1);
    integer(b, 2, 4, false); // Two top lines.
    metadata(b, true, false); // is_order is metadata; legacy order is unchanged.
    integer(b, 2, 4, false);
    integer(b, 4, 2, false); integer(b, 30001, 2, false);
    b.push_back(1); b.insert(b.end(), {0, 255});
    metadata(b, true);
    integer(b, 1, 4, false); integer(b, static_cast<std::uint16_t>(-4), 2, false);
    b.push_back(1); b.push_back(0); // Present, all-zero brightness is not absent.
    integer(b, 1, 4, false); // Bottom line index starts at zero again.
    metadata(b, true);
    integer(b, 1, 4, false); integer(b, 8, 2, false);
    b.push_back(1); b.push_back(64);
    return b;
}
Bytes fast_two_frames(bool brightness) {
    auto b = envelope("C86EA1C0-517F-4FF5-8350-5A0D43D01B6A");
    integer(b, 2, 8, true);
    integer(b, 0xfedcba9876543210ULL, 8, true);
    integer(b, 0x8123456789abcdefULL, 8, true);
    integer(b, 0x1020304050607080ULL, 8, true);
    integer(b, 3, 8, true);
    const int first_z[] = {-30000, 0, 30001};
    const std::uint8_t first_brightness[] = {0, 128, 255};
    for (std::size_t i = 0; i < 3; ++i) {
        integer(b, static_cast<std::uint16_t>(first_z[i]), 2, true);
        if (brightness) {
            b.push_back(first_brightness[i]);
            b.push_back(0xa5); // Padding is neither intensity nor another sample.
        }
    }
    integer(b, 0xfedcba9876543211ULL, 8, true);
    integer(b, 0x8123456789abcdf0ULL, 8, true);
    integer(b, 0x1020304050607081ULL, 8, true);
    integer(b, 2, 8, true);
    integer(b, 30000, 2, true);
    if (brightness) b.insert(b.end(), {255, 0x5a});
    integer(b, static_cast<std::uint16_t>(-30001), 2, true);
    if (brightness) b.insert(b.end(), {0, 0x5a});
    return b;
}
Bytes measurement(const char* version = "fixture-v1") {
    // Exact 57-byte captured measurement packet with version "2.6.0.2":
    // work/sdk-auto-enable/mixed-capture/001-flags-00.bin. Payload 16 00
    // contains MessagePack frame id22 and zero measurement blocks.
    Bytes b;
    text(b, version);
    text(b, "4612934F-F5D0-44DA-8360-7EE3DB6C2DCB");
    integer(b, 2, 4, false);
    b.insert(b.end(), {0x16, 0x00});
    return b;
}
template<class F> void rejects(F f) {
    bool rejected = false;
    try { f(); } catch (const spor::ProfileDecodeError&) { rejected = true; }
    check(rejected);
}
bool eq(double a, double b) { return std::abs(a - b) < 1e-12; }
void check_metadata(const spor::ProfileMetadata& m, bool uniform, bool is_order = true) {
    check(m.is_order == is_order && m.uniform == uniform);
    check(eq(m.resolution_x, 0.5) && eq(m.resolution_z, 0.25));
    check(eq(m.x_begin, -1) && eq(m.x_end, 2));
    check(eq(m.z_begin, -5) && eq(m.z_end, 5));
    check(eq(m.trans_x, 10) && eq(m.trans_z, 2));
}
}

int main(int argc, char** argv) {
    const auto captured_measurement = measurement("2.6.0.2");
    check(captured_measurement.size() == 57);
    check(spor::ProfileDecoder{{}, "2.6.0.2"}.decode(captured_measurement).empty());
    // Known unrelated messages still require a complete, bounded byte-string
    // envelope; an unknown GUID must remain an error.
    for (std::size_t n = 0; n < captured_measurement.size(); ++n)
        rejects([&] {
            spor::ProfileDecoder{}.decode(Bytes(captured_measurement.begin(), captured_measurement.begin() + n));
        });
    auto bad_measurement = captured_measurement;
    bad_measurement.push_back(0);
    rejects([&] { spor::ProfileDecoder{}.decode(bad_measurement); });
    bad_measurement = captured_measurement;
    bad_measurement[51] = 0xff; // First byte of payload length, after version/GUID.
    rejects([&] { spor::ProfileDecoder{}.decode(bad_measurement); });
    auto unknown = envelope("4612934F-F5D0-44DA-8360-7EE3DB6C2DCC");
    integer(unknown, 2, 4, false);
    unknown.insert(unknown.end(), {0x16, 0x00});
    rejects([&] { spor::ProfileDecoder{}.decode(unknown); });

    spor::ProfileDecoder d;
    check(d.decode(measurement()).empty());
    auto frames = d.decode(legacy());
    check(frames.size() == 1);
    const auto& frame = frames.front();
    check(frame.frame_id == 1234 && frame.timestamp == 5678 && frame.encoder == 9876);
    check(frame.lines.size() == 2);
    const auto& top = frame.lines[0];
    check(top.side == spor::ProfileSide::top && top.line_index == 0);
    check_metadata(top.metadata, false);
    check(top.points.size() == 3 && top.has_brightness);
    check(eq(top.points[0].x, 13) && eq(top.points[0].z, 3));
    check(eq(top.points[1].x, 8) && eq(top.points[1].z, 0));
    check(!top.points[2].valid && top.points[2].x == spor::invalid_coordinate);
    check(top.brightness == Bytes({5, 6, 7}));
    const auto& bottom = frame.lines[1];
    check(bottom.side == spor::ProfileSide::bottom && bottom.line_index == 0 &&
          bottom.points.size() == 2 && !bottom.has_brightness && bottom.brightness.empty());
    check_metadata(bottom.metadata, true);
    check(eq(bottom.points[0].x, -1) && eq(bottom.points[0].z, 7502));
    check(bottom.points[0].valid && !bottom.points[1].valid);
    check(eq(bottom.points[1].x, -0.5)); // Invalid Z preserves uniform X.

    const auto uniform_frames = d.decode(uniform_brightness_lines());
    check(uniform_frames.size() == 1);
    const auto& uniform_frame = uniform_frames[0];
    check(uniform_frame.frame_id == 0xfedcba9876543210ULL);
    check(uniform_frame.timestamp == 0x8123456789abcdefULL);
    check(uniform_frame.encoder == 0x1020304050607080ULL);
    check(uniform_frame.lines.size() == 3);
    check(uniform_frame.lines[0].side == spor::ProfileSide::top &&
          uniform_frame.lines[0].line_index == 0);
    check(uniform_frame.lines[1].side == spor::ProfileSide::top &&
          uniform_frame.lines[1].line_index == 1);
    check(uniform_frame.lines[2].side == spor::ProfileSide::bottom &&
          uniform_frame.lines[2].line_index == 0);
    for (std::size_t i = 0; i < uniform_frame.lines.size(); ++i) {
        const auto& line = uniform_frame.lines[i];
        check_metadata(line.metadata, true, i != 0);
        check(line.has_brightness && line.brightness.size() == line.points.size());
    }
    check(uniform_frame.lines[0].brightness == Bytes({0, 255}));
    check(eq(uniform_frame.lines[0].points[0].x, -1) &&
          eq(uniform_frame.lines[0].points[0].z, 3));
    check(!uniform_frame.lines[0].points[1].valid &&
          eq(uniform_frame.lines[0].points[1].x, -0.5) &&
          uniform_frame.lines[0].points[1].z == spor::invalid_coordinate);
    check(uniform_frame.lines[1].brightness == Bytes({0}) &&
          eq(uniform_frame.lines[1].points[0].x, -1) &&
          eq(uniform_frame.lines[1].points[0].z, 1));
    check(uniform_frame.lines[2].brightness == Bytes({64}) &&
          eq(uniform_frame.lines[2].points[0].x, -1) &&
          eq(uniform_frame.lines[2].points[0].z, 4));

    // Every prefix of a valid packet must be rejected, rather than returning
    // a partially decoded scan.
    const auto packet = legacy();
    for (std::size_t n = 0; n < packet.size(); ++n)
        rejects([&] { spor::ProfileDecoder{}.decode(Bytes(packet.begin(), packet.begin() + n)); });
    auto trailing = packet; trailing.push_back(0);
    rejects([&] { d.decode(trailing); });

    // Fast profiles require their session header.
    rejects([&] { spor::ProfileDecoder{}.decode(fast()); });
    check(d.decode(fast_header(6)).empty());
    check(d.decode(measurement()).empty() && d.has_fast_header() && d.fast_parse_mode() == 6);
    frames = d.decode(fast());
    const auto& reversed = frames[0].lines[0];
    check(frames[0].frame_id == 42 && frames[0].timestamp == 99 &&
          frames[0].encoder == 123 && reversed.points.size() == 3);
    check_metadata(reversed.metadata, true);
    check(!reversed.points[0].valid && eq(reversed.points[0].x, 0));
    check(eq(reversed.points[1].x, -0.5) && eq(reversed.points[1].z, 4));
    check(eq(reversed.points[2].x, -1) && eq(reversed.points[2].z, 3));
    check(reversed.brightness == Bytes({12, 11, 10}));

    // A single application message may contain multiple scans. Brightness must
    // stay paired with its sample, including invalid Z and reversed ordering.
    // These expectations use documented sample values and coordinate units;
    // no packet produced by the decoder is used as a reference.
    for (const auto mode : {0, 1, 5, 6}) {
        const bool has_brightness = mode == 1 || mode == 6;
        const bool reverse = mode == 5 || mode == 6;
        auto header = fast_header(static_cast<std::uint8_t>(mode));
        header.back() = has_brightness ? 1 : 0;
        spor::ProfileDecoder multi;
        check(multi.decode(header).empty());
        const auto bytes = fast_two_frames(has_brightness);
        const auto batch = multi.decode(bytes);
        check(batch.size() == 2);
        check(batch[0].frame_id == 0xfedcba9876543210ULL &&
              batch[0].timestamp == 0x8123456789abcdefULL &&
              batch[0].encoder == 0x1020304050607080ULL);
        check(batch[1].frame_id == 0xfedcba9876543211ULL &&
              batch[1].timestamp == 0x8123456789abcdf0ULL &&
              batch[1].encoder == 0x1020304050607081ULL);
        check(batch[0].lines.size() == 1 && batch[1].lines.size() == 1);
        const auto& first = batch[0].lines[0];
        const auto& second = batch[1].lines[0];
        check_metadata(first.metadata, true); check_metadata(second.metadata, true);
        check(first.side == spor::ProfileSide::top && first.line_index == 0);
        check(second.side == spor::ProfileSide::top && second.line_index == 0);
        check(first.points.size() == 3 && second.points.size() == 2);
        check(first.has_brightness == has_brightness && second.has_brightness == has_brightness);
        const auto& negative = first.points[reverse ? 2 : 0];
        const auto& zero = first.points[1];
        const auto& missing = first.points[reverse ? 0 : 2];
        check(negative.valid && eq(negative.x, -1) && eq(negative.z, -7498));
        check(zero.valid && eq(zero.x, -0.5) && eq(zero.z, 2));
        check(!missing.valid && eq(missing.x, 0) && missing.z == spor::invalid_coordinate);
        const auto& positive = second.points[reverse ? 1 : 0];
        const auto& missing_second = second.points[reverse ? 0 : 1];
        check(positive.valid && eq(positive.x, -1) && eq(positive.z, 7502));
        check(!missing_second.valid && eq(missing_second.x, -0.5) &&
              missing_second.z == spor::invalid_coordinate);
        if (has_brightness) {
            check(first.brightness == (reverse ? Bytes({255, 128, 0}) : Bytes({0, 128, 255})));
            check(second.brightness == (reverse ? Bytes({0, 255}) : Bytes({255, 0})));
        } else {
            check(first.brightness.empty() && second.brightness.empty());
        }
        // No complete first frame may escape from a truncated two-frame batch.
        for (std::size_t n = 0; n < bytes.size(); ++n) {
            spor::ProfileDecoder truncated;
            truncated.decode(header);
            rejects([&] { truncated.decode(Bytes(bytes.begin(), bytes.begin() + n)); });
        }
    }
    auto bad_header = fast_header(0); bad_header.pop_back();
    rejects([&] { d.decode(bad_header); });
    check(!d.has_fast_header());
    d.decode(fast_header(10));
    rejects([&] { d.decode(fast()); }); // Compression is explicitly unsupported.
    spor::ProfileDecoder compressed({}, {}, true);
    compressed.decode(fast_header(10));
    auto compressed_packet = envelope("C86EA1C0-517F-4FF5-8350-5A0D43D01B6A");
    for (auto v : {1, 71, 72, 73, 1}) integer(compressed_packet, v, 8, true);
    // 8 encoded bytes: retained high byte, six reduced samples and padding.
    compressed_packet.insert(compressed_packet.end(), {0, 6, 12, 18, 24, 30, 36, 0});
    auto expanded = compressed.decode(compressed_packet)[0].lines[0];
    check(expanded.points.size() == 6);
    for (std::size_t i = 0; i < 6; ++i) {
        check(eq(expanded.points[i].x, 9.0 + 0.5 * i));
        check(eq(expanded.points[i].z, 3.5 + i));
    }
    compressed.decode(fast_header(16));
    compressed_packet.resize(compressed_packet.size() - 8);
    compressed_packet.insert(compressed_packet.end(), {0, 3, 6, 6, 12, 9, 18, 0});
    expanded = compressed.decode(compressed_packet)[0].lines[0];
    check(!expanded.points[0].valid && !expanded.points[1].valid);
    check(eq(expanded.points[2].z, 6.5) && eq(expanded.points[5].z, 3.5));
    check(expanded.brightness == Bytes({0, 0, 9, 7, 5, 3}));
    d.reset();
    check(!d.has_fast_header() && d.protocol_version().empty());

    spor::ProfileLimits limits;
    limits.max_points_per_line = 2;
    rejects([&] { spor::ProfileDecoder{limits}.decode(packet); });
    limits.max_points_per_line = 100;
    limits.max_points_per_message = 4;
    rejects([&] { spor::ProfileDecoder{limits}.decode(packet); });
    rejects([&] { spor::ProfileDecoder{{}, "different-version"}.decode(packet); });

    // Count mismatch must never silently pair different X and Z arrays.
    auto mismatch = packet;
    // Envelope bytes + stamps/flags + group count + metadata + Z count/data.
    const std::size_t xcount_offset = 4 + std::string("fixture-v1").size() + 4 + 36 +
                                      24 + 2 + 4 + 66 + 4 + 6;
    mismatch[xcount_offset + 3] = 2;
    rejects([&] { spor::ProfileDecoder{}.decode(mismatch); });
    if (argc >= 2) {
        std::ifstream input(argv[1], std::ios::binary);
        check(input.good());
        Bytes captured((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
        spor::ProfileDecoder captured_decoder({}, "2.6.0.2");
        const auto acquired = captured_decoder.decode(captured);
        check(acquired.size() == 1);
        check(acquired[0].frame_id == 1 && acquired[0].timestamp == 210839504);
        check(acquired[0].encoder == 0 && acquired[0].lines.size() == 1);
        const auto& line = acquired[0].lines[0];
        check(line.side == spor::ProfileSide::top && line.metadata.uniform);
        check(line.points.size() == 4286 && !line.has_brightness);
        check(eq(line.metadata.resolution_x, 0.102));
        check(eq(line.metadata.resolution_z, 1.0 / 120.0));
        check(eq(line.points.front().x, -216.5));
        check(eq(line.points.back().x, 220.57));
        for (const auto& point : line.points)
            check(!point.valid && point.z == spor::invalid_coordinate);
        std::cout << "live capture regression passed (4286 invalid samples preserved)\n";
    }
    if (argc >= 3) {
        std::ifstream input(argv[2], std::ios::binary);
        check(input.good());
        Bytes captured((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
        spor::ProfileDecoder captured_decoder({}, "2.6.0.2");
        const auto acquired = captured_decoder.decode(captured);
        check(acquired.size() == 1);
        check(acquired[0].frame_id == 6 && acquired[0].timestamp == 647304192);
        check(acquired[0].encoder == 0 && acquired[0].lines.size() == 1);
        const auto& line = acquired[0].lines[0];
        check(line.points.size() == 4286 && line.metadata.uniform && !line.has_brightness);
        const std::size_t indices[] = {1421, 1422, 1574, 1575, 1912, 1922, 1947, 2046, 2249, 2574};
        const double expected_x[] = {-71.558, -71.456, -55.952, -55.85, -21.476,
                                      -20.456, -17.906, -7.808, 12.898, 46.048};
        // Raw BE int16 samples independently inspected in the captured bytes:
        // 29100,29110,29128,29128,29099,29107,29102,29067,28996,28792.
        const double expected_z[] = {242.5, 242.583333333333333, 242.733333333333333,
                                      242.733333333333333, 242.491666666666667,
                                      242.558333333333333, 242.516666666666667,
                                      242.225, 241.633333333333333, 239.933333333333333};
        std::size_t valid_index = 0;
        for (std::size_t i = 0; i < line.points.size(); ++i) {
            const auto& point = line.points[i];
            if (!point.valid) {
                check(point.z == spor::invalid_coordinate);
                continue;
            }
            check(valid_index < 10 && i == indices[valid_index]);
            check(eq(point.x, expected_x[valid_index]));
            check(eq(point.z, expected_z[valid_index]));
            ++valid_index;
        }
        check(valid_index == 10);
        std::cout << "finite live capture regression passed (10 valid + 4276 invalid points)\n";
    }
    if (argc >= 4) {
        std::ifstream input(argv[3], std::ios::binary);
        check(input.good());
        Bytes captured((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
        check(captured.size() == 13010);
        spor::ProfileDecoder captured_decoder({}, "2.6.0.2");
        const auto acquired = captured_decoder.decode(captured);
        check(acquired.size() == 1);
        const auto& scan = acquired[0];
        check(scan.frame_id == 1 && scan.timestamp == 1522901096 && scan.encoder == 0);
        check(scan.lines.size() == 1);
        const auto& line = scan.lines[0];
        check(line.side == spor::ProfileSide::top && line.line_index == 0);
        check(line.points.size() == 4286 && line.has_brightness && line.brightness.size() == 4286);
        const auto& m = line.metadata;
        check(m.is_order && m.uniform);
        check(eq(m.resolution_x, 0.102) && eq(m.resolution_z, 1.0 / 120.0));
        check(eq(m.x_begin, -216.5) && eq(m.x_end, 220.672));
        check(eq(m.z_begin, -250) && eq(m.z_end, 250));
        check(eq(m.trans_x, 0) && eq(m.trans_z, 0));
        check(eq(line.points.front().x, -216.5) && eq(line.points.back().x, 220.57));
        // Independently inspected raw capture: BE int16 Z array starts at byte
        // 151, brightness bytes at 8724. Seven finite Z samples have nonzero
        // intensity; all other raw Z values are 32000 and intensity is zero.
        const std::size_t indices[] = {1491, 1626, 1653, 1978, 2355, 2356, 2470};
        const double expected_x[] = {-64.418, -50.648, -47.894, -14.744, 23.71, 23.812, 35.44};
        const double expected_z[] = {242.933333333333333, 243.05, 243.075,
                                    242.808333333333333, 241.825,
                                    241.816666666666667, 241.316666666666667};
        const std::uint8_t expected_brightness[] = {18, 19, 19, 19, 20, 22, 20};
        std::size_t valid_index = 0;
        unsigned brightness_sum = 0;
        for (std::size_t i = 0; i < line.points.size(); ++i) {
            const auto& point = line.points[i];
            brightness_sum += line.brightness[i];
            if (!point.valid) {
                check(point.z == spor::invalid_coordinate && line.brightness[i] == 0);
                continue;
            }
            check(valid_index < 7 && i == indices[valid_index]);
            check(eq(point.x, expected_x[valid_index]) && eq(point.z, expected_z[valid_index]));
            check(line.brightness[i] == expected_brightness[valid_index]);
            ++valid_index;
        }
        check(valid_index == 7 && brightness_sum == 137);
        std::cout << "brightness live capture regression passed (7 valid + 4279 invalid points, 4286 intensities)\n";
    }
    std::cout << "profile parser tests passed\n";
}

