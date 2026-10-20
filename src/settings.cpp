#include "spor/settings.hpp"
#include "spor/detail/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace spor {
namespace {
using V = wire::Value;
constexpr const char* project_command = "08AC8F2C-C128-4DB7-B152-A86993B4CCC5";
constexpr const char* laser_command = "415AE51A-96CA-4137-B71E-3F375525C869";
constexpr const char* brightness_command = "D948B2AB-58DD-4A7A-8BE0-B15459793DBC";
constexpr const char* filter_command = "F0E0FE73-E1D1-43BE-91EE-97F6B470E32D";
constexpr const char* trigger_command = "492BC3FC-9212-4772-B811-5313B8DD35A9";
// The supplied firmware constructs ScanTriggerSourceCmd's result using the
// ModifyScanSetting GUID. Keep this narrowly scoped; request GUID stays above.
constexpr const char* trigger_result_alias = "26C146DC-FF2D-46BC-B98D-89F2D42E5EF5";
constexpr const char* transform_command = "D2125F5A-4A3C-4542-88AD-B08F1EDE985B";
constexpr const char* sdk_server_command = "48BD4DD7-A7A2-4466-9F58-E8947E5DF96F";

[[noreturn]] void malformed(const std::string& what) {
    throw std::runtime_error("Sensor settings schema: " + what);
}
const V& member(const V& value, const std::string& key) {
    if (value.type != V::Type::Map) malformed("expected object containing " + key);
    const auto it = value.map.find(key);
    if (it == value.map.end()) malformed("missing " + key);
    return it->second;
}
V& member(V& value, const std::string& key) {
    return const_cast<V&>(member(static_cast<const V&>(value), key));
}
const std::string& text(const V& value) {
    if (value.type != V::Type::String) malformed("expected string");
    return value.string;
}
const std::vector<V>& array(const V& value) {
    if (value.type != V::Type::Array) malformed("expected array");
    return value.array;
}
int integer(const V& value) {
    if (value.type == V::Type::Unsigned && value.unsigned_value <= std::uint64_t(INT32_MAX))
        return static_cast<int>(value.unsigned_value);
    if (value.type == V::Type::Signed && value.signed_value >= INT32_MIN && value.signed_value <= INT32_MAX)
        return static_cast<int>(value.signed_value);
    malformed("expected int32");
}
double number(const V& value) {
    double result = 0;
    switch (value.type) {
    case V::Type::Unsigned: result = static_cast<double>(value.unsigned_value); break;
    case V::Type::Signed: result = static_cast<double>(value.signed_value); break;
    case V::Type::Float32: case V::Type::Float64: result = value.real; break;
    default: malformed("expected number");
    }
    if (!std::isfinite(result)) malformed("non-finite number");
    return result;
}
bool boolean(const V& value) {
    if (value.type != V::Type::Boolean) malformed("expected boolean");
    return value.boolean;
}
std::uint16_t port(const V& value) {
    const int result = integer(value);
    if (result < 1 || result > 65535) malformed("SDK port outside 1..65535");
    return static_cast<std::uint16_t>(result);
}
SdkServerSettings sdk_server(const V& state, bool project_snapshot) {
    const auto& data = project_snapshot ? member(state, "data_opt_setting") : state;
    SdkServerSettings result;
    result.server_enabled = boolean(member(state, project_snapshot ? "enable_sdk_server" : "sdk_server_enable"));
    result.scan_data_enabled = boolean(member(data, project_snapshot ? "enable_scan_data" : "sdk_scan_data_enable"));
    result.measurement_data_enabled =
        boolean(member(data, project_snapshot ? "enable_measure_block_data" : "sdk_measure_data_enable"));
    result.control_port = port(member(data, "sdk_server_ctrl_port"));
    result.data_port = port(member(data, "sdk_server_data_port"));
    result.notification_port = port(member(data, "sdk_server_notify_port"));
    if (result.data_port <= 3) malformed("SDK data port must exceed 3 for the profile PUB port");
    const auto pub_port = static_cast<std::uint16_t>(result.data_port - 3);
    if (result.control_port == result.data_port || result.control_port == result.notification_port ||
        result.data_port == result.notification_port || pub_port == result.control_port ||
        pub_port == result.notification_port)
        malformed("SDK ports, including the derived profile PUB port, must be distinct");
    const auto fast = data.map.find("enable_fast_mode"), compression = data.map.find("fast_compress_mode");
    if ((fast == data.map.end()) != (compression == data.map.end()))
        malformed("SDK fast-mode fields must be published together");
    if (fast != data.map.end()) {
        result.fast_mode = boolean(fast->second);
        result.fast_compress_mode = integer(compression->second);
    }
    return result;
}
void verify_sdk_server(const SdkServerSettings& expected, const SdkServerSettings& actual, const char* phase) {
    if (actual.server_enabled != expected.server_enabled ||
        actual.scan_data_enabled != expected.scan_data_enabled ||
        actual.measurement_data_enabled != expected.measurement_data_enabled ||
        actual.control_port != expected.control_port || actual.data_port != expected.data_port ||
        actual.notification_port != expected.notification_port)
        throw std::runtime_error(std::string("SDK server ") + phase +
                                 " did not match requested enables and preserved ports");
    if (expected.fast_mode) {
        if (actual.fast_mode != expected.fast_mode || actual.fast_compress_mode != expected.fast_compress_mode)
            throw std::runtime_error(std::string("SDK server ") + phase + " did not preserve published fast-mode settings");
    } else if (actual.fast_mode && (*actual.fast_mode || *actual.fast_compress_mode != 0)) {
        throw std::runtime_error(std::string("SDK server ") + phase + " did not match requested legacy false/0 policy");
    }
}
const V& child(const V& parameter, int index) {
    const V* found = nullptr;
    for (const auto& entry : array(member(parameter, "group"))) {
        if (integer(member(entry, "index")) == index) {
            if (found) malformed("duplicate parameter index " + std::to_string(index));
            found = &member(entry, "value");
        }
    }
    if (!found) malformed("missing parameter index " + std::to_string(index));
    return *found;
}
V& child(V& parameter, int index) {
    return const_cast<V&>(child(static_cast<const V&>(parameter), index));
}
const V& scalar(const V& model, int index, int expected_type) {
    const auto& parameter = child(member(model, "value"), index);
    if (integer(member(parameter, "type")) != expected_type)
        malformed("unexpected parameter type at index " + std::to_string(index));
    return member(parameter, "value");
}
V& scalar(V& model, int index, int expected_type) {
    return const_cast<V&>(scalar(static_cast<const V&>(model), index, expected_type));
}
V command(const char* guid, int group, const char* name, const char* description) {
    return V::map_value({{"guid", V::string_value(guid)}, {"group", V::int_value(group)},
                        {"name", V::string_value(name)}, {"description", V::string_value(description)}});
}
void check_result(const V& result, const char* guid) {
    if (text(member(result, "guid")) != guid) malformed("result command GUID mismatch");
    const auto& error = member(result, "error");
    const int code = integer(member(error, "error_code"));
    if (code != 0) {
        const auto it = error.map.find("error_msg");
        const std::string message = it == error.map.end() ? "" : text(it->second);
        throw std::runtime_error("Sensor settings command " + std::string(guid) +
                                 " failed (" + std::to_string(code) + "): " + message);
    }
}
void check_trigger_result(const V& result) {
    const auto& guid = text(member(result, "guid"));
    if (guid == trigger_result_alias) {
        if (integer(member(result, "group")) != 25 || text(member(result, "name")) != "ScanTriggerSourceCmd")
            malformed("trigger result alias has unexpected group/name");
        check_result(result, trigger_result_alias);
    } else check_result(result, trigger_command);
}
const V& scan_settings(const V& project) {
    return member(member(project, "cur_job"), "scan_setting");
}
std::string active_device(const V& project) {
    return text(member(member(scan_settings(project), "sensor_group"), "active_device"));
}
ParameterModel select_model(const V& project, const std::string& guid, const std::string& device) {
    const auto models = SettingsClient::models_from_project(project);
    const std::string selected = device.empty() ? active_device(project) : device;
    const ParameterModel* local = nullptr;
    const ParameterModel* global = nullptr;
    for (const auto& model : models) {
        if (model.guid != guid) continue;
        if (model.device_id == selected && !selected.empty()) {
            if (local) malformed("duplicate sensor model " + guid);
            local = &model;
        } else if (model.device_id.empty()) {
            if (global) malformed("duplicate global model " + guid);
            global = &model;
        }
    }
    if (local) return *local;
    if (device.empty() && global) return *global;
    throw std::runtime_error("Sensor parameter model not found: " + guid +
                             (selected.empty() ? "" : " for device " + selected));
}
V returned_model(const V& result, const char* field, const std::string& guid) {
    const auto decoded = detail::parse_json(text(member(result, field)));
    const V* found = nullptr;
    for (const auto& model : array(member(decoded, "models"))) {
        if (text(member(model, "guid")) == guid) {
            if (found) malformed("duplicate returned model " + guid);
            found = &model;
        }
    }
    if (!found) malformed("operation result omitted model " + guid);
    return *found;
}
bool near(double left, double right) {
    return std::abs(left - right) <= 1e-6 * std::max({1.0, std::abs(left), std::abs(right)});
}
LaserSettings laser(const V& model) {
    if (text(member(model, "guid")) != SettingsClient::laser_model_guid) malformed("not a laser model");
    const int mode = integer(scalar(model, 0, 3));
    if (mode != 0 && mode != 1) malformed("unsupported laser timing mode");
    const double power = number(scalar(model, 2, 4));
    if (power < 0 || power > 100) malformed("laser power outside 0..100");
    return {static_cast<LaserTimingMode>(mode), integer(scalar(model, 1, 3)), power};
}
bool brightness(const V& model) {
    if (text(member(model, "guid")) != SettingsClient::brightness_model_guid)
        malformed("not a brightness model");
    const auto& parameter = member(model, "value");
    if (integer(member(parameter, "type")) != 2) malformed("brightness parameter is not boolean type 2");
    return boolean(member(parameter, "value"));
}
void verify_laser(const LaserSettings& expected, const LaserSettings& actual, const char* phase) {
    if (actual.timing_mode != expected.timing_mode || actual.enable != expected.enable ||
        !near(actual.power, expected.power))
        throw std::runtime_error(std::string("Laser ") + phase +
                                 " did not match requested mode/power and preserved enable value");
}
FilterSettings filter(const V& model) {
    const auto& range = member(child(member(model, "value"), 1), "range");
    if (!boolean(member(range, "use"))) malformed("filter has no validated numeric range");
    FilterSettings result{boolean(scalar(model, 0, 2)), number(scalar(model, 1, 4)),
                          number(member(range, "min")), number(member(range, "max"))};
    if (result.minimum > result.maximum || result.amount < result.minimum || result.amount > result.maximum)
        malformed("filter amount/range is invalid");
    return result;
}
void verify_filter(const FilterSettings& expected, const FilterSettings& actual, const char* phase) {
    if (actual.enabled != expected.enabled || !near(actual.amount, expected.amount))
        throw std::runtime_error(std::string("Filter ") + phase + " did not match requested settings");
}
TriggerSettings trigger(const V& model) {
    const auto& value = member(model, "value");
    const auto& time = child(value, 2);
    if (integer(member(child(value, 0), "type")) != 14 ||
        integer(member(child(time, 0), "type")) != 4 ||
        integer(member(child(time, 1), "type")) != 2)
        malformed("unsupported trigger model types");
    TriggerSettings result{integer(member(child(value, 0), "active_index")),
        number(member(child(time, 0), "value")), number(scalar(model, 1, 4)),
        boolean(member(child(time, 1), "value"))};
    if (result.source < 0 || result.source > 3 || result.frame_rate <= 0 || result.maximum_frame_rate <= 0)
        malformed("invalid trigger source or rate");
    return result;
}
void verify_trigger(const TriggerSettings& expected, const TriggerSettings& actual, const char* phase) {
    if (actual.source != expected.source || !near(actual.frame_rate, expected.frame_rate) ||
        actual.gate_on_external_input != expected.gate_on_external_input)
        throw std::runtime_error(std::string("Trigger ") + phase + " did not match requested source/rate and preserved gate");
}
std::array<double, 6> coordinates(const Transformation& value) {
    return {value.x_mm, value.y_mm, value.z_mm, value.x_degrees, value.y_degrees, value.z_degrees};
}
Transformation transform(const V& model) {
    return {number(scalar(model, 0, 4)), number(scalar(model, 1, 4)), number(scalar(model, 2, 4)),
            number(scalar(model, 3, 4)), number(scalar(model, 4, 4)), number(scalar(model, 5, 4))};
}
void verify_transform(const Transformation& expected, const Transformation& actual, const char* phase) {
    const auto a = coordinates(expected), b = coordinates(actual);
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!near(a[i], b[i]))
            throw std::runtime_error(std::string("Transformation ") + phase + " did not match requested values");
}
} // namespace

SettingsClient::SettingsClient(UiClient& client)
    : SettingsClient([&client](V request) { return client.invoke(std::move(request)); }) {}
SettingsClient::SettingsClient(Invoke invoke) : invoke_(std::move(invoke)) {
    if (!invoke_) throw std::invalid_argument("SettingsClient requires an invocation transport");
}
V SettingsClient::read_project(int language_info) {
    auto request = command(project_command, 2, "GetProjectInfo", "Get Project Info");
    request.map.emplace("language_info", V::int_value(language_info));
    auto result = invoke_(std::move(request));
    check_result(result, project_command);
    auto project = detail::parse_json(text(member(result, "project_info")));
    // Validate the path used for every settings operation before returning.
    (void)scan_settings(project);
    return project;
}
SdkServerSettings SettingsClient::sdk_server_settings() {
    return sdk_server(member(read_project(), "sdk_server_state"), true);
}
SdkServerEnableResult SettingsClient::ensure_sdk_server_enabled() {
    auto expected = sdk_server_settings();
    if (expected.server_enabled && expected.scan_data_enabled) return {expected, false};
    expected.server_enabled = true;
    expected.scan_data_enabled = true;
    return write_sdk_server(expected);
}
SdkServerEnableResult SettingsClient::set_measurement_output(bool enabled) {
    auto expected = sdk_server_settings();
    if (expected.scan_data_enabled && expected.measurement_data_enabled == enabled) return {expected, false};
    expected.scan_data_enabled = true;
    expected.measurement_data_enabled = enabled;
    return write_sdk_server(expected);
}
SdkServerEnableResult SettingsClient::write_sdk_server(const SdkServerSettings& expected) {
    auto request = command(sdk_server_command, 2, "SdkServerSettingCmd", "SdkServerSettingCmd");
    request.map.emplace("sdk_server_enable", V::boolean_value(expected.server_enabled));
    request.map.emplace("sdk_scan_data_enable", V::boolean_value(expected.scan_data_enabled));
    request.map.emplace("sdk_measure_data_enable", V::boolean_value(expected.measurement_data_enabled));
    request.map.emplace("sdk_server_ctrl_port", V::int_value(expected.control_port));
    request.map.emplace("sdk_server_data_port", V::int_value(expected.data_port));
    request.map.emplace("sdk_server_notify_port", V::int_value(expected.notification_port));
    request.map.emplace("enable_fast_mode", V::boolean_value(expected.fast_mode.value_or(false)));
    request.map.emplace("fast_compress_mode", V::int_value(expected.fast_compress_mode.value_or(0)));
    const auto result = invoke_(std::move(request));
    check_result(result, sdk_server_command);
    if (integer(member(result, "group")) != 2 || text(member(result, "name")) != "SdkServerSettingCmd")
        malformed("SDK server result has unexpected group/name");
    verify_sdk_server(expected, sdk_server(result, false), "result");
    const auto actual = sdk_server_settings();
    verify_sdk_server(expected, actual, "readback");
    return {actual, true};
}
std::vector<ParameterModel> SettingsClient::models_from_project(const V& project) {
    std::vector<ParameterModel> result;
    const auto& scan = scan_settings(project);
    const auto add = [&result](const V& models, const std::string& device) {
        for (const auto& model : array(models)) {
            const auto guid = text(member(model, "guid"));
            (void)member(model, "value");
            result.push_back({guid, device, model});
        }
    };
    add(member(scan, "list"), "");
    for (const auto& sensor : array(member(member(scan, "sensor_group"), "sensors")))
        add(member(sensor, "models"), text(member(sensor, "device_id")));
    return result;
}
std::vector<ParameterModel> SettingsClient::models() { return models_from_project(read_project()); }
ParameterModel SettingsClient::read_model(const std::string& guid, const std::string& device_id) {
    return select_model(read_project(), guid, device_id);
}
LaserSettings SettingsClient::laser_settings() { return laser(read_model(laser_model_guid).json); }
bool SettingsClient::brightness_enabled() { return brightness(read_model(brightness_model_guid).json); }
bool SettingsClient::set_brightness_enabled(bool enabled) {
    const auto model = read_model(brightness_model_guid);
    if (brightness(model.json) == enabled) return enabled;
    auto request = command(brightness_command, 17, "ScanCollectIntensityCmd", "ScanCollectIntensityCmd!");
    request.map.emplace("collect_intensity", V::boolean_value(enabled));
    const auto result = invoke_(std::move(request));
    check_result(result, brightness_command);
    if (integer(member(result, "group")) != 17 || text(member(result, "name")) != "ScanCollectIntensityCmd")
        malformed("brightness result has unexpected group/name");
    if (brightness(returned_model(result, "parameter_serialize_string", brightness_model_guid)) != enabled)
        throw std::runtime_error("Brightness result did not match requested capture setting");
    const bool actual = brightness(read_model(brightness_model_guid, model.device_id).json);
    if (actual != enabled) throw std::runtime_error("Brightness readback did not match requested capture setting");
    return actual;
}
LaserSettings SettingsClient::set_laser_timing_mode(LaserTimingMode mode) {
    if (mode != LaserTimingMode::Normally && mode != LaserTimingMode::Strobe)
        throw std::invalid_argument("Laser timing mode must be Normally (0) or Strobe (1)");
    return write_laser(true, mode, 0);
}
LaserSettings SettingsClient::set_laser_power(double power) {
    if (!std::isfinite(power) || power < 0 || power > 100)
        throw std::invalid_argument("Laser power must be finite and within 0..100");
    return write_laser(false, LaserTimingMode::Normally, power);
}
LaserSettings SettingsClient::write_laser(bool change_mode, LaserTimingMode mode, double power) {
    auto model = read_model(laser_model_guid);
    auto expected = laser(model.json);
    if (change_mode) {
        expected.timing_mode = mode;
        scalar(model.json, 0, 3) = V::int_value(static_cast<int>(mode));
    } else {
        expected.power = static_cast<float>(power);
        const auto& range = member(child(member(model.json, "value"), 2), "range");
        if (boolean(member(range, "use")) &&
            (power < number(member(range, "min")) || power > number(member(range, "max"))))
            throw std::invalid_argument("Laser power exceeds the current sensor's range");
        scalar(model.json, 2, 4) = V::float_value(static_cast<float>(power));
    }
    auto request = command(laser_command, 46, "LaserSetupCmd", "LaserSetupCmd!");
    request.map.emplace("laser_param_serialize_string", V::string_value(detail::to_json(model.json)));
    const auto result = invoke_(std::move(request));
    check_result(result, laser_command);
    verify_laser(expected, laser(returned_model(result, "ret_param_serialize_string", laser_model_guid)), "result");
    const auto actual = laser(read_model(laser_model_guid, model.device_id).json);
    verify_laser(expected, actual, "readback");
    return actual;
}
const char* SettingsClient::filter_model_guid(FilterKind kind, FilterAxis axis) {
    if (axis != FilterAxis::X && axis != FilterAxis::Y) throw std::invalid_argument("Invalid filter axis");
    const bool x = axis == FilterAxis::X;
    switch (kind) {
    case FilterKind::GapFilling: return x ? "9D32A30A-E19F-4DFE-9B5C-505D36E9E23A" : "93BDDA88-2104-4322-A334-8BD43B885A37";
    case FilterKind::Median: return x ? "48210C8C-5FB4-43A0-85BB-C0925E0A953B" : "9E1DFE0C-601B-4997-B418-B0CF0EFDE3AC";
    case FilterKind::Smoothing: return x ? "9BF6A40A-4761-4838-85D3-FB1C5B07AC60" : "D1CB6937-4E36-4B0C-BFBB-D5B1FC35BBB7";
    case FilterKind::Decimation: return x ? "118E6103-D55D-43A1-9717-A37D763A0E9E" : "AD341307-A598-49EC-A2ED-DABDC8AA396C";
    }
    throw std::invalid_argument("Invalid filter kind");
}
FilterSettings SettingsClient::filter_settings(FilterKind kind, FilterAxis axis) {
    return filter(read_model(filter_model_guid(kind, axis)).json);
}
FilterSettings SettingsClient::set_filter(FilterKind kind, FilterAxis axis, bool enabled, double amount) {
    if (!std::isfinite(amount)) throw std::invalid_argument("Filter amount must be finite");
    const std::string guid = filter_model_guid(kind, axis);
    auto model = read_model(guid);
    auto expected = filter(model.json);
    if (amount < expected.minimum || amount > expected.maximum)
        throw std::invalid_argument("Filter amount exceeds the current sensor's range");
    expected.enabled = enabled;
    expected.amount = static_cast<float>(amount);
    scalar(model.json, 0, 2) = V::boolean_value(enabled);
    scalar(model.json, 1, 4) = V::float_value(static_cast<float>(amount));
    auto request = command(filter_command, 14, "FilterDataCmd", "FilterDataCmd!");
    request.map.emplace("parameter_serialize_string", V::string_value(detail::to_json(model.json)));
    const auto result = invoke_(std::move(request));
    check_result(result, filter_command);
    verify_filter(expected, filter(returned_model(result, "parameter_serialize_string", guid)), "result");
    const auto actual = filter(read_model(guid, model.device_id).json);
    verify_filter(expected, actual, "readback");
    return actual;
}
TriggerSettings SettingsClient::trigger_settings() {
    return trigger(read_model(trigger_model_guid).json);
}
TriggerSettings SettingsClient::set_trigger_mode(TriggerMode source) {
    const int value = static_cast<int>(source);
    if (value < 0 || value > 3) throw std::invalid_argument("Invalid trigger source");
    return write_trigger(value, -1, false);
}
TriggerSettings SettingsClient::set_frame_rate(double hz) {
    if (!std::isfinite(hz) || hz <= 0) throw std::invalid_argument("Frame rate must be finite and positive");
    return write_trigger(-1, hz, false);
}
TriggerSettings SettingsClient::set_maximum_frame_rate() { return write_trigger(-1, -1, true); }
TriggerSettings SettingsClient::write_trigger(int source, double rate, bool maximum) {
    auto model = read_model(trigger_model_guid);
    auto expected = trigger(model.json);
    if (source >= 0) {
        expected.source = source;
        member(child(member(model.json, "value"), 0), "active_index") = V::int_value(source);
    }
    if (maximum || rate > 0) {
        const double selected = maximum ? expected.maximum_frame_rate : rate;
        auto& parameter = child(child(member(model.json, "value"), 2), 0);
        const auto& range = member(parameter, "range");
        if (!boolean(member(range, "use"))) malformed("frame rate has no validated numeric range");
        if (selected < number(member(range, "min")) || selected > number(member(range, "max")) ||
            selected > expected.maximum_frame_rate)
            throw std::invalid_argument("Frame rate exceeds the current sensor's range");
        expected.frame_rate = static_cast<float>(selected);
        member(parameter, "value") = V::float_value(static_cast<float>(selected));
    }
    auto request = command(trigger_command, 25, "ScanTriggerSourceCmd", "modify scan trigger source!");
    request.map.emplace("parameter_serialize_string", V::string_value(detail::to_json(model.json)));
    const auto result = invoke_(std::move(request));
    check_trigger_result(result);
    verify_trigger(expected, trigger(returned_model(result, "ret_param_serialize_string", trigger_model_guid)), "result");
    const auto actual = trigger(read_model(trigger_model_guid, model.device_id).json);
    verify_trigger(expected, actual, "readback");
    return actual;
}
Transformation SettingsClient::transformation() { return transform(read_model(transformation_model_guid).json); }
Transformation SettingsClient::set_transformation(const Transformation& value) {
    const auto requested = coordinates(value);
    for (const auto number : requested)
        if (!std::isfinite(number) || !std::isfinite(static_cast<float>(number)))
            throw std::invalid_argument("Transformation values must be finite floats");
    const auto model = read_model(transformation_model_guid);
    (void)transform(model.json);
    std::vector<V> values;
    std::array<double, 6> rounded{};
    for (std::size_t i = 0; i < requested.size(); ++i) {
        const auto& range = member(child(member(model.json, "value"), static_cast<int>(i)), "range");
        if (boolean(member(range, "use")) &&
            (requested[i] < number(member(range, "min")) || requested[i] > number(member(range, "max"))))
            throw std::invalid_argument("Transformation exceeds the current sensor's range");
        rounded[i] = static_cast<float>(requested[i]);
        values.push_back(V::double_value(rounded[i]));
    }
    const Transformation expected{rounded[0], rounded[1], rounded[2], rounded[3], rounded[4], rounded[5]};
    auto request = command(transform_command, 27, "ScanTransformCmd", "ScanTransformCmd!");
    request.map.emplace("transform", V::array_value(std::move(values)));
    const auto result = invoke_(std::move(request));
    check_result(result, transform_command);
    verify_transform(expected, transform(returned_model(result, "ret_param_serialize_string", transformation_model_guid)), "result");
    const auto actual = transform(read_model(transformation_model_guid, model.device_id).json);
    verify_transform(expected, actual, "readback");
    return actual;
}
} // namespace spor
