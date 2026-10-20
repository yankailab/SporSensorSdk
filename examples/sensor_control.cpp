#include "spor/control.hpp"
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
void usage() {
    std::cerr <<
        "Usage: sensor_control IP command [argument...]\n"
        "  status                  Query GateOnExternalInput (not scan/play status)\n"
        "  get KEY [KEY...]        Query named settings; unsupported names may be omitted\n"
        "  start | stop            Change acquisition state\n"
        "  mode 0|1|2              Image/profile/point cloud\n"
        "  rate HZ                 Set requested scan rate\n"
        "  exposure MICROSECONDS   Set camera exposure\n"
        "  laser 0|1|2             Triggered/always on/off\n"
        "  trigger 0|1|2|3         Time/encoder/external/software\n"
        "  external on|off         Enable/disable external trigger gating\n"
        "  software-trigger        Issue one software trigger\n"
        "  area XRANGE ZRANGE XSTART ZSTART   Apply profile sensor area (mm)\n"
        "  area-reset              Reset profile sensor area\n"
        "One controlling application at a time. Commands require sensor SDK Server enabled.\n";
}
long long integer(const char* s) {
    std::size_t end = 0; const auto result = std::stoll(s, &end);
    if (s[end] != '\0') throw std::invalid_argument("Invalid integer argument");
    return result;
}
int bounded_integer(const char* s, long long min, long long max) {
    const auto result = integer(s);
    if (result < min || result > max) throw std::invalid_argument("Argument out of range");
    return static_cast<int>(result);
}
double number(const char* s) {
    std::size_t end = 0; const double result = std::stod(s, &end);
    if (s[end] != '\0' || !std::isfinite(result)) throw std::invalid_argument("Expected finite number");
    return result;
}
}
int main(int argc, char** argv) {
    if (argc < 3) { usage(); return 2; }
    try {
        const std::string action = argv[2];
        spor::Options options; options.address = argv[1];
        spor::ControlClient sensor(options);
        // Validate command syntax before any connection or hardware change.
        const bool getter = action == "get";
        const bool single = action == "status" || action == "start" || action == "stop" ||
                            action == "software-trigger" || action == "area-reset";
        const bool area = action == "area";
        const bool setter = action == "mode" || action == "rate" || action == "exposure" ||
                            action == "trigger" || action == "external" || action == "laser";
        if ((!getter && !single && !setter && !area) || (getter && argc < 4) ||
            (single && argc != 3) || (setter && argc != 4) || (area && argc != 7)) { usage(); return 2; }
        sensor.connect();
        if (action == "status" || getter) {
            std::vector<std::string> keys;
            if (action == "status") keys.push_back("GateOnExternalInput");
            else for (int i = 3; i < argc; ++i) keys.emplace_back(argv[i]);
            const auto settings = sensor.get_settings(keys);
            if (settings.empty()) std::cout << "Acknowledged; no recognized settings returned.\n";
            for (const auto& entry : settings) std::cout << entry.first << "=" << entry.second << "\n";
        } else {
            if (action == "start") sensor.start();
            else if (action == "stop") sensor.stop();
            else if (action == "mode") sensor.set_scan_mode(bounded_integer(argv[3], 0, 2));
            else if (action == "trigger") sensor.set_trigger_source(bounded_integer(argv[3], 0, 3));
            else if (action == "laser") sensor.set_laser_state(bounded_integer(argv[3], 0, 2));
            else if (action == "rate") {
                std::size_t end = 0; const float hz = std::stof(argv[3], &end);
                if (argv[3][end] != '\0') throw std::invalid_argument("Invalid rate");
                sensor.set_scan_rate(hz);
            } else if (action == "exposure") {
                const auto us = integer(argv[3]);
                if (us <= 0 || static_cast<unsigned long long>(us) > UINT32_MAX)
                    throw std::invalid_argument("Exposure out of range");
                sensor.set_exposure_us(static_cast<std::uint32_t>(us));
            } else if (action == "external") {
                const std::string flag = argv[3];
                if (flag != "on" && flag != "off") throw std::invalid_argument("Expected on or off");
                sensor.set_external_trigger(flag == "on");
            } else if (action == "software-trigger") sensor.software_trigger();
            else if (action == "area-reset") sensor.reset_sensor_area();
            else if (area) sensor.set_sensor_area({number(argv[3]), number(argv[4]), number(argv[5]), number(argv[6])});
            std::cout << "Sensor acknowledged " << action << ".\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
