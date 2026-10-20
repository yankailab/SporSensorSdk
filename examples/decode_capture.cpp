#include "spor/profile.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>

// Input files contain complete ZMQ application messages, with ZMTP framing
// already removed. Pass a header file before a fast-frame file.
int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: decode_capture message.bin [message2.bin ...]\n";
        return 2;
    }
    spor::ProfileDecoder decoder;
    try {
        for (int arg = 1; arg < argc; ++arg) {
            std::ifstream input(argv[arg], std::ios::binary | std::ios::ate);
            if (!input) throw std::runtime_error("Cannot open capture file");
            const auto size = input.tellg();
            if (size < 0 || size > 64 * 1024 * 1024)
                throw std::runtime_error("Capture exceeds 64 MiB limit");
            input.seekg(0);
            std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(input)),
                                         std::istreambuf_iterator<char>());
            const auto frames = decoder.decode(data);
            std::cout << argv[arg] << ": version=" << decoder.protocol_version()
                      << " frames=" << frames.size() << '\n';
            for (const auto& frame : frames) {
                std::cout << "  frame=" << frame.frame_id << " timestamp=" << frame.timestamp
                          << " encoder=" << frame.encoder << " lines=" << frame.lines.size() << '\n';
                for (const auto& line : frame.lines) {
                    std::size_t valid = 0;
                    double xmin = std::numeric_limits<double>::infinity();
                    double xmax = -xmin, zmin = xmin, zmax = -xmin;
                    for (const auto& point : line.points) {
                        if (!point.valid) continue;
                        ++valid;
                        xmin = std::min(xmin, point.x); xmax = std::max(xmax, point.x);
                        zmin = std::min(zmin, point.z); zmax = std::max(zmax, point.z);
                    }
                    std::cout << "    " << (line.side == spor::ProfileSide::top ? "top" : "bottom")
                              << '[' << line.line_index << "] points=" << line.points.size()
                              << " valid=" << valid << " brightness=" << line.has_brightness
                              << " uniform=" << line.metadata.uniform << std::setprecision(12)
                              << " res_x=" << line.metadata.resolution_x
                              << " res_z=" << line.metadata.resolution_z;
                    if (valid)
                        std::cout << " valid_x=[" << xmin << ',' << xmax << "] valid_z=["
                                  << zmin << ',' << zmax << ']';
                    if (!line.points.empty())
                        std::cout << " first_x=" << line.points.front().x
                                  << " last_x=" << line.points.back().x;
                    std::cout << '\n';
                }
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Decode failed: " << e.what() << '\n';
        return 1;
    }
}
