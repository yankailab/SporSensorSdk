#include "spor/settings.hpp"
#include "spor/detail/json.hpp"
#include <cmath>
#include <fstream>
#include <iostream>
#include <string>

namespace {
double number(const char* text) {
    std::size_t end = 0; const double value = std::stod(text, &end);
    if (text[end] != '\0' || !std::isfinite(value)) throw std::invalid_argument("Expected a finite number");
    return value;
}
bool on_off(const std::string& text) {
    if (text == "on") return true;
    if (text == "off") return false;
    throw std::invalid_argument("Expected on or off");
}
spor::FilterKind filter_kind(const std::string& name) {
    if (name == "gap") return spor::FilterKind::GapFilling;
    if (name == "median") return spor::FilterKind::Median;
    if (name == "smoothing") return spor::FilterKind::Smoothing;
    if (name == "decimation") return spor::FilterKind::Decimation;
    throw std::invalid_argument("Filter must be gap, median, smoothing or decimation");
}
spor::FilterAxis axis(const std::string& name) {
    if (name == "x") return spor::FilterAxis::X;
    if (name == "y") return spor::FilterAxis::Y;
    throw std::invalid_argument("Axis must be x or y");
}
void show(const spor::LaserSettings& s) {
    std::cout << "laser_mode=" << (s.timing_mode == spor::LaserTimingMode::Normally ? "normally" : "strobe")
              << " power=" << s.power << " enable=" << s.enable << '\n';
}
void show(const spor::TriggerSettings& s) {
    std::cout << "trigger_source=" << s.source << " frame_rate=" << s.frame_rate
              << " maximum_frame_rate=" << s.maximum_frame_rate
              << " gate_on_external_input=" << s.gate_on_external_input << '\n';
}
void show(const spor::Transformation& s) {
    std::cout << "translation_mm=" << s.x_mm << ',' << s.y_mm << ',' << s.z_mm
              << " rotation_degrees=" << s.x_degrees << ',' << s.y_degrees << ',' << s.z_degrees << '\n';
}
void show(const spor::SdkServerSettings& s) {
    std::cout << "sdk_server=" << s.server_enabled << " scan_source=" << s.scan_data_enabled
              << " measurement_output=" << s.measurement_data_enabled
              << " control_port=" << s.control_port << " data_port=" << s.data_port
              << " notification_port=" << s.notification_port;
    if (s.fast_mode) std::cout << " fast_mode=" << *s.fast_mode;
    if (s.fast_compress_mode) std::cout << " fast_compress_mode=" << *s.fast_compress_mode;
    std::cout << '\n';
}
spor::TriggerMode trigger_mode(const std::string& mode) {
    if (mode == "continuous") return spor::TriggerMode::Continuous;
    if (mode == "software") return spor::TriggerMode::Software;
    if (mode == "external") return spor::TriggerMode::External;
    if (mode == "encoder") return spor::TriggerMode::Encoder;
    throw std::invalid_argument("Expected continuous, software, external or encoder");
}
void usage() {
    std::cerr <<
        "Close SLK before using this configuration client.\n"
        "Usage: sensor_settings IP [--sensor-id SERIAL] command [arguments]\n"
        "  show                           Read laser and trigger settings\n"
        "  sdk-status                     Read SDK server/output flags and ports\n"
        "  sdk-enable                     Ensure server and scan source are enabled\n"
        "  measurement-output on|off      Set measurement output; keep scan source on\n"
        "  brightness [on|off]            Read/set per-point intensity collection\n"
        "  laser-mode normally|strobe      Set timing mode; preserve power/enable\n"
        "  laser-power PERCENT             Set 0..100 power; preserve mode/enable\n"
        "  trigger continuous|software|external|encoder\n"
        "  rate HZ                        Set time-trigger frame rate\n"
        "  maximum-rate                   Set rate to current reported maximum\n"
        "  transform                      Read manual alignment transform\n"
        "  transform X Y Z RX RY RZ        Set translations (mm), rotations (degrees)\n"
        "  area | alignment               Print current area or alignment model\n"
        "  filter TYPE x|y                 Read filter (gap/median/smoothing/decimation)\n"
        "  filter TYPE x|y on|off AMOUNT    Set filter and verify readback\n"
        "  models                         List available parameter model IDs\n"
        "  model GUID                     Print one complete parameter model\n"
        "  dump FILE.json                 Save the complete current configuration\n";
}
}
int main(int argc, char** argv) {
    if (argc < 3) { usage(); return 2; }
    try {
        spor::UiOptions options; options.address = argv[1];
        if (std::string(argv[2]) == "--sensor-id") {
            if (argc < 5) { usage(); return 2; }
            options.sensor_id = argv[3];
            // Keep subsequent command/argument indexes identical.
            for (int i = 2; i + 2 < argc; ++i) argv[i] = argv[i + 2];
            argc -= 2;
        }
        const std::string action = argv[2];
        const bool valid = ((action == "show" || action == "models" || action == "area" ||
                            action == "alignment" || action == "maximum-rate" ||
                            action == "sdk-status" || action == "sdk-enable") && argc == 3) ||
            ((action == "laser-mode" || action == "laser-power" || action == "model" || action == "dump" ||
              action == "trigger" || action == "rate" || action == "measurement-output") && argc == 4) ||
            (action == "transform" && (argc == 3 || argc == 9)) ||
            (action == "brightness" && (argc == 3 || argc == 4)) ||
            (action == "filter" && (argc == 5 || argc == 7));
        if (!valid) { usage(); return 2; }
        spor::UiClient ui(options); ui.connect();
        spor::SettingsClient settings(ui);
        if (action == "show") {
            show(settings.laser_settings()); show(settings.trigger_settings());
        } else if (action == "sdk-status") {
            show(settings.sdk_server_settings());
        } else if (action == "sdk-enable") {
            const auto result = settings.ensure_sdk_server_enabled();
            std::cout << (result.changed ? "SDK settings enabled and verified.\n"
                                        : "Already enabled; no SDK restart requested.\n");
            show(result.settings);
        } else if (action == "measurement-output") {
            const auto result = settings.set_measurement_output(on_off(argv[3]));
            std::cout << (result.changed ? "Output settings changed and verified; reconnect SDK clients.\n"
                                        : "Output settings already match; no SDK restart requested.\n");
            show(result.settings);
        } else if (action == "brightness") {
            const bool enabled = argc == 3 ? settings.brightness_enabled()
                : settings.set_brightness_enabled(on_off(argv[3]));
            std::cout << "brightness=" << enabled << '\n';
        } else if (action == "laser-mode") {
            const std::string mode = argv[3];
            if (mode != "normally" && mode != "strobe") throw std::invalid_argument("Expected normally or strobe");
            show(settings.set_laser_timing_mode(mode == "normally" ? spor::LaserTimingMode::Normally : spor::LaserTimingMode::Strobe));
        } else if (action == "laser-power") {
            show(settings.set_laser_power(number(argv[3])));
        } else if (action == "trigger") {
            show(settings.set_trigger_mode(trigger_mode(argv[3])));
        } else if (action == "rate") {
            show(settings.set_frame_rate(number(argv[3])));
        } else if (action == "maximum-rate") {
            show(settings.set_maximum_frame_rate());
        } else if (action == "transform") {
            if (argc == 3) show(settings.transformation());
            else show(settings.set_transformation({number(argv[3]), number(argv[4]), number(argv[5]),
                                                   number(argv[6]), number(argv[7]), number(argv[8])}));
        } else if (action == "area" || action == "alignment") {
            std::cout << spor::detail::to_json(settings.read_model(action == "area" ?
                spor::SettingsClient::active_area_model_guid : spor::SettingsClient::alignment_model_guid).json) << '\n';
        } else if (action == "filter") {
            const auto kind = filter_kind(argv[3]);
            const auto direction = axis(argv[4]);
            const auto value = argc == 5 ? settings.filter_settings(kind, direction)
                : settings.set_filter(kind, direction, on_off(argv[5]), number(argv[6]));
            std::cout << "enabled=" << value.enabled << " amount=" << value.amount
                      << " min=" << value.minimum << " max=" << value.maximum << '\n';
        } else if (action == "models") {
            for (const auto& model : settings.models()) {
                std::cout << model.guid << " device=" << model.device_id;
                const auto value = model.json.map.find("value");
                if (value != model.json.map.end()) {
                    const auto name = value->second.map.find("name");
                    if (name != value->second.map.end()) std::cout << " name=" << name->second.string;
                }
                std::cout << '\n';
            }
        } else if (action == "model") {
            std::cout << spor::detail::to_json(settings.read_model(argv[3]).json) << '\n';
        } else if (action == "dump") {
            const auto project = settings.read_project();
            std::ofstream file(argv[3]);
            if (!file) throw std::runtime_error("Cannot open output file");
            file << spor::detail::to_json(project) << '\n';
            if (!file) throw std::runtime_error("Could not write configuration");
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

