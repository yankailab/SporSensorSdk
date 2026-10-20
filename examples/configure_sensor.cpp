#include "spor/control.hpp"
#include "spor/settings.hpp"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
struct FilterChange {
    spor::FilterKind kind;
    spor::FilterAxis axis;
    bool enabled;
    double amount;
    std::string name;
};
struct Request {
    std::string address;
    std::string sensor_id;
    std::optional<std::uint32_t> exposure_us;
    std::optional<double> laser_power;
    std::optional<spor::SensorArea> area;
    bool area_reset = false;
    std::vector<FilterChange> filters;
};

void usage(std::ostream& out) {
    out <<
        "Usage: configure_sensor IP [--sensor-id SERIAL] CHANGE...\n"
        "  --exposure-us N                 Positive integer microseconds; selects single\n"
        "                                  exposure mode. Sensor limits apply.\n"
        "  --laser-power PERCENT           Vendor power scale 0..100\n"
        "  --area XRANGE ZRANGE XSTART ZSTART   Positive ranges, coordinates in mm\n"
        "  --area-reset                    Reset sensor area; exclusive with --area\n"
        "  --filter TYPE x|y on|off AMOUNT  Repeatable; TYPE is gap, median,\n"
        "                                  smoothing or decimation\n"
        "  --help                          Show this help without connecting\n"
        "\n"
        "Close SLK before running; use one configuration client at a time.\n"
        "At least one change is required. SDK server/scan output are ensured first;\n"
        "the measurement-output flag is preserved. Acquisition is then stopped.\n"
        "Apply order: area, exposure, laser power, then filters in argument order.\n"
        "The program leaves acquisition stopped and does not save the job.\n"
        "Power/filters require matching results and readback; exposure/area require\n"
        "native acknowledgments and have no readback verification here.\n"
        "Filter amounts use the sensor's reported units/ranges. Filters require\n"
        "profile/point-cloud mode with uniform spacing; this example does not set it.\n"
        "\n"
        "Examples:\n"
        "  configure_sensor 192.168.80.8 --sensor-id 10000845 --exposure-us 500 --laser-power 80\n"
        "  configure_sensor 192.168.80.8 --area 100 100 -50 -50 --filter median x on 1\n"
        "  configure_sensor 192.168.80.8 --area-reset --filter smoothing x off 1 --filter gap y off 1\n"
        "\n"
        "Exit codes: 0 all requested changes succeeded; 2 invalid arguments;\n"
        "1 connection/sensor/readback failure (earlier changes may have succeeded).\n";
}

void require_ipv4(const std::string& address) {
    std::size_t begin = 0;
    for (unsigned part = 0; part < 4; ++part) {
        const auto end = address.find('.', begin);
        const auto count = (end == std::string::npos ? address.size() : end) - begin;
        if (count == 0 || count > 3 || (count > 1 && address[begin] == '0') ||
            (part < 3) != (end != std::string::npos))
            throw std::invalid_argument("IP must be a numeric IPv4 address");
        unsigned value = 0;
        for (std::size_t i = begin; i < begin + count; ++i) {
            const char c = address[i];
            if (c < '0' || c > '9') throw std::invalid_argument("IP must be a numeric IPv4 address");
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        if (value > 255) throw std::invalid_argument("IPv4 octets must be in 0..255");
        if (part < 3) begin = end + 1;
    }
}

void require_sensor_id(const std::string& id) {
    if (id.empty() || id.size() > 128)
        throw std::invalid_argument("--sensor-id requires 1..128 letters, digits, underscores or hyphens");
    for (const unsigned char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            throw std::invalid_argument("Invalid --sensor-id");
    }
}

double finite_number(const std::string& text, const char* name) {
    std::size_t end = 0;
    double value = 0;
    try {
        if (text.empty() || std::isspace(static_cast<unsigned char>(text.front())))
            throw std::invalid_argument("");
        value = std::stod(text, &end);
    } catch (const std::exception&) {
        throw std::invalid_argument(std::string(name) + " requires a finite number");
    }
    if (end != text.size() || !std::isfinite(value))
        throw std::invalid_argument(std::string(name) + " requires a finite number");
    return value;
}

std::uint32_t exposure_number(const std::string& text) {
    std::uint64_t value = 0;
    if (text.empty()) throw std::invalid_argument("--exposure-us requires a positive integer");
    for (const char c : text) {
        if (c < '0' || c > '9') throw std::invalid_argument("--exposure-us requires a positive integer");
        value = value * 10 + static_cast<unsigned>(c - '0');
        if (value > std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument("--exposure-us exceeds uint32 range");
    }
    if (value == 0) throw std::invalid_argument("--exposure-us must be greater than zero");
    return static_cast<std::uint32_t>(value);
}

spor::FilterKind filter_kind(const std::string& text) {
    if (text == "gap") return spor::FilterKind::GapFilling;
    if (text == "median") return spor::FilterKind::Median;
    if (text == "smoothing") return spor::FilterKind::Smoothing;
    if (text == "decimation") return spor::FilterKind::Decimation;
    throw std::invalid_argument("--filter type must be gap, median, smoothing or decimation");
}

Request parse(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument("IP and at least one change are required");
    Request request;
    request.address = argv[1];
    require_ipv4(request.address);
    for (int i = 2; i < argc; ++i) {
        const std::string option = argv[i];
        const auto need = [&](int count) {
            if (count >= argc - i) throw std::invalid_argument("Incomplete option: " + option);
        };
        if (option == "--sensor-id") {
            need(1);
            if (!request.sensor_id.empty()) throw std::invalid_argument("Duplicate --sensor-id");
            request.sensor_id = argv[++i];
            require_sensor_id(request.sensor_id);
        } else if (option == "--exposure-us") {
            need(1);
            if (request.exposure_us) throw std::invalid_argument("Duplicate --exposure-us");
            request.exposure_us = exposure_number(argv[++i]);
        } else if (option == "--laser-power") {
            need(1);
            if (request.laser_power) throw std::invalid_argument("Duplicate --laser-power");
            const double value = finite_number(argv[++i], "--laser-power");
            if (value < 0 || value > 100) throw std::invalid_argument("--laser-power must be in 0..100");
            request.laser_power = value;
        } else if (option == "--area") {
            need(4);
            if (request.area || request.area_reset)
                throw std::invalid_argument("Specify --area or --area-reset only once");
            spor::SensorArea area{};
            area.x_range = finite_number(argv[++i], "--area XRANGE");
            area.z_range = finite_number(argv[++i], "--area ZRANGE");
            area.x_start = finite_number(argv[++i], "--area XSTART");
            area.z_start = finite_number(argv[++i], "--area ZSTART");
            if (area.x_range <= 0 || area.z_range <= 0)
                throw std::invalid_argument("--area ranges must be positive");
            if (!std::isfinite(area.x_start + area.x_range) ||
                !std::isfinite(area.z_start + area.z_range))
                throw std::invalid_argument("--area endpoints exceed finite range");
            request.area = area;
        } else if (option == "--area-reset") {
            if (request.area || request.area_reset)
                throw std::invalid_argument("Specify --area or --area-reset only once");
            request.area_reset = true;
        } else if (option == "--filter") {
            need(4);
            FilterChange filter{};
            filter.name = argv[++i]; filter.kind = filter_kind(filter.name);
            const std::string axis = argv[++i], enabled = argv[++i];
            if (axis != "x" && axis != "y") throw std::invalid_argument("--filter axis must be x or y");
            if (enabled != "on" && enabled != "off") throw std::invalid_argument("--filter state must be on or off");
            filter.axis = axis == "x" ? spor::FilterAxis::X : spor::FilterAxis::Y;
            filter.enabled = enabled == "on";
            filter.amount = finite_number(argv[++i], "--filter AMOUNT");
            if (filter.amount < 0 || filter.amount > std::numeric_limits<float>::max())
                throw std::invalid_argument("--filter amount must be nonnegative and fit float32");
            request.filters.push_back(filter);
        } else {
            throw std::invalid_argument("Unknown option: " + option);
        }
    }
    if (!request.exposure_us && !request.laser_power && !request.area &&
        !request.area_reset && request.filters.empty())
        throw std::invalid_argument("At least one setting change is required");
    return request;
}
} // namespace

int main(int argc, char** argv) {
    if ((argc == 2 && std::string(argv[1]) == "--help") ||
        (argc == 3 && std::string(argv[2]) == "--help")) {
        usage(std::cout);
        return 0;
    }
    Request request;
    try {
        // Every argument is parsed before constructing a network client.
        request = parse(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "Argument error: " << error.what() << "\n\n";
        usage(std::cerr);
        return 2;
    }

    bool stop_acknowledged = false;
    try {
        spor::UiOptions ui_options;
        ui_options.address = request.address;
        ui_options.sensor_id = request.sensor_id;
        spor::UiClient ui(ui_options);
        ui.connect();
        spor::SettingsClient settings(ui);

        // Check sensor-dependent filter limits before any setting is changed.
        // Each setter also rereads its model and validates again when applied.
        for (const auto& filter : request.filters) {
            const auto limits = settings.filter_settings(filter.kind, filter.axis);
            if (filter.amount < limits.minimum || filter.amount > limits.maximum)
                throw std::invalid_argument(filter.name + " amount is outside the sensor's current range [" +
                    std::to_string(limits.minimum) + ", " + std::to_string(limits.maximum) + "]");
        }
        const auto ready = settings.ensure_sdk_server_enabled();
        std::cout << "SDK server/scan output verified; measurement_output="
                  << ready.settings.measurement_data_enabled << " preserved.\n";
        spor::Options native_options;
        native_options.address = request.address;
        native_options.control_port = ready.settings.control_port;
        native_options.notification_port = ready.settings.notification_port;
        spor::ControlClient sensor(native_options);
        sensor.connect();
        sensor.stop();
        stop_acknowledged = true;
        std::cout << "Acquisition stop acknowledged.\n";

        if (request.area) {
            sensor.set_sensor_area(*request.area);
            std::cout << "ACK only: sensor area applied (no readback verification).\n";
        } else if (request.area_reset) {
            sensor.reset_sensor_area();
            std::cout << "ACK only: sensor area reset (no readback verification).\n";
        }
        if (request.exposure_us) {
            sensor.set_exposure_us(*request.exposure_us);
            std::cout << "ACK only: single_exposure_us=" << *request.exposure_us
                      << " (single exposure mode; no readback verification).\n";
        }
        if (request.laser_power) {
            const auto result = settings.set_laser_power(*request.laser_power);
            std::cout << "Verified readback: laser_power=" << result.power << '\n';
        }
        for (const auto& filter : request.filters) {
            const auto result = settings.set_filter(filter.kind, filter.axis, filter.enabled, filter.amount);
            std::cout << "Verified readback: filter=" << filter.name
                      << " axis=" << (filter.axis == spor::FilterAxis::X ? "x" : "y")
                      << " enabled=" << result.enabled << " amount=" << result.amount << '\n';
        }
        std::cout << "All requested changes succeeded. Acquisition remains stopped; job not saved.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Configuration failed: " << error.what() << '\n';
        if (stop_acknowledged)
            std::cerr << "Acquisition stop was acknowledged. Earlier changes may have succeeded; no rollback was attempted.\n";
        else
            std::cerr << "Acquisition stop was not acknowledged; acquisition state is unknown.\n";
        return 1;
    }
}
