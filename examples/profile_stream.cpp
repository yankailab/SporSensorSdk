#include "spor/control.hpp"
#include "spor/stream.hpp"
#include "spor/settings.hpp"
#include <chrono>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>

namespace {
volatile std::sig_atomic_t interrupted = 0;
void signal_handler(int) { interrupted = 1; }
void save_csv(const std::string& path, const spor::ProfileFrame& frame) {
    std::ofstream file(path);
    if (!file) throw std::runtime_error("Cannot open CSV: " + path);
    file << "frame_id,timestamp,encoder,side,line,index,x,z,valid,brightness\n" << std::setprecision(17);
    for (const auto& line : frame.lines)
        for (std::size_t i = 0; i < line.points.size(); ++i) {
            const auto& p = line.points[i];
            file << frame.frame_id << ',' << frame.timestamp << ',' << frame.encoder << ','
                 << (line.side == spor::ProfileSide::top ? "top" : "bottom") << ','
                 << line.line_index << ',' << i << ',' << p.x << ',' << p.z << ',' << p.valid << ',';
            if (line.has_brightness) file << static_cast<unsigned>(line.brightness[i]);
            file << '\n';
        }
    if (!file) throw std::runtime_error("Failed to write CSV");
}
}
int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: profile_stream IP [--start] [--seconds N] [--snapshot FILE.csv]\n"
                     "       [--auto-enable-sdk [--sensor-id SERIAL]]\n"
                     "Default: receive existing acquisition. --start starts and stops on exit.\n";
        return 2;
    }
    bool start = false;
    bool auto_enable_sdk = false;
    double seconds = 0;
    std::string snapshot;
    std::string sensor_id;
    spor::Options control_options; control_options.address = argv[1];
    std::unique_ptr<spor::ControlClient> control;
    bool attempted_start = false;
    try {
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--start") start = true;
            else if (arg == "--auto-enable-sdk") auto_enable_sdk = true;
            else if (arg == "--sensor-id" && i + 1 < argc) sensor_id = argv[++i];
            else if (arg == "--snapshot" && i + 1 < argc) snapshot = argv[++i];
            else if (arg == "--seconds" && i + 1 < argc) {
                const std::string value = argv[++i];
                std::size_t end = 0;
                seconds = std::stod(value, &end);
                if (end != value.size() || !(seconds > 0) || seconds > 86400)
                    throw std::invalid_argument("--seconds must be in (0,86400]");
            } else throw std::invalid_argument("Unknown/incomplete option: " + arg);
        }
        if (!sensor_id.empty() && !auto_enable_sdk)
            throw std::invalid_argument("--sensor-id requires --auto-enable-sdk");
        std::signal(SIGINT, signal_handler); std::signal(SIGTERM, signal_handler);
        spor::StreamOptions options; options.address = argv[1];
        if (auto_enable_sdk) {
            spor::UiOptions ui_options; ui_options.address = argv[1]; ui_options.sensor_id = sensor_id;
            spor::UiClient ui(ui_options); ui.connect();
            spor::SettingsClient settings(ui);
            const auto ready = settings.ensure_sdk_server_enabled();
            control_options.control_port = ready.settings.control_port;
            control_options.notification_port = ready.settings.notification_port;
            options.data_port = ready.settings.data_port;
            std::cout << (ready.changed ? "SDK server and scan source enabled and verified.\n"
                                       : "SDK server and scan source already enabled; no restart requested.\n");
        }
        // Only open native channels after configuration readback confirms readiness.
        control = std::make_unique<spor::ControlClient>(control_options);
        spor::ProfileStream stream(options);
        if (start) control->connect();
        stream.connect();
        if (start) { attempted_start = true; control->start(); }
        const auto begin = std::chrono::steady_clock::now();
        auto report = begin;
        std::uint64_t count = 0, gaps = 0, previous = 0, resets = 0;
        std::uint64_t timestamp = 0, encoder = 0;
        std::size_t points = 0, valid = 0, brightness_samples = 0;
        spor::ProfileFrame last;
        while (!interrupted) {
            auto frames = stream.receive();
            for (auto& frame : frames) {
                if (count) {
                    if (frame.frame_id > previous && frame.frame_id - previous > 1)
                        gaps += frame.frame_id - previous - 1;
                    else if (frame.frame_id <= previous) ++resets;
                }
                previous = frame.frame_id; timestamp = frame.timestamp; encoder = frame.encoder;
                ++count; points = 0; valid = 0; brightness_samples = 0;
                // Replace this loop with fast processing or move the whole frame
                // into a bounded worker queue. Avoid logging each point here.
                for (const auto& line : frame.lines) {
                    if (line.has_brightness) brightness_samples += line.brightness.size();
                    for (const auto& point : line.points) { ++points; if (point.valid) ++valid; }
                }
                if (!snapshot.empty()) last = std::move(frame);
            }
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - begin).count();
            if (now - report >= std::chrono::seconds(1)) {
                std::cout << "frames=" << count << " average_hz=" << count / elapsed
                          << " last_id=" << previous << " points=" << points << " valid=" << valid
                          << " timestamp=" << timestamp << " encoder=" << encoder
                          << " brightness_samples=" << brightness_samples
                          << " gaps=" << gaps << " resets=" << resets << '\n';
                report = now;
            }
            if (seconds && elapsed >= seconds) break;
        }
        if (attempted_start) { control->stop(); attempted_start = false; }
        stream.disconnect();
        std::cout << "Received " << count << " profiles; frame-ID gaps=" << gaps
                  << ", resets/duplicates=" << resets << ".\n";
        if (!snapshot.empty() && count) save_csv(snapshot, last);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        if (attempted_start) {
            try {
                if (!control->connected()) control->connect();
                control->stop();
            } catch (const std::exception& stop_error) {
                std::cerr << "Stop could not be confirmed: " << stop_error.what() << '\n';
            }
        }
        return 1;
    }
}
