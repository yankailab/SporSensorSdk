#include "spor/settings.hpp"
#include "spor/detail/json.hpp"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using V = spor::wire::Value;
using S = spor::SettingsClient;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F operation) {
    bool rejected = false;
    try { operation(); } catch (const std::exception&) { rejected = true; }
    check(rejected, "Invalid settings operation was accepted");
}
V parameter(int type, V value, bool ranged = false, double low = 0, double high = 0) {
    return V::map_value({{"type", V::int_value(type)}, {"value", std::move(value)},
        {"id", V::uint_value(UINT64_MAX)}, {"active", V::boolean_value(true)},
        {"vendor_future_field", V::string_value("preserve this")},
        {"range", V::map_value({{"use", V::boolean_value(ranged)}, {"min", V::double_value(low)},
                               {"max", V::double_value(high)}, {"slider", V::boolean_value(true)}})}});
}
V entry(int index, V value) {
    return V::map_value({{"index", V::int_value(index)}, {"value", std::move(value)}});
}
V model(const std::string& guid, std::vector<V> children) {
    return V::map_value({{"guid", V::string_value(guid)}, {"extra", V::string_value("root preserved")},
        {"value", V::map_value({{"type", V::int_value(1)}, {"group", V::array_value(std::move(children))},
                               {"id", V::uint_value(UINT64_MAX)}})}});
}
V& scalar(V& model, std::size_t array_index) {
    return model.map.at("value").map.at("group").array.at(array_index).map.at("value").map.at("value");
}
V project(V laser, V filter) {
    return V::map_value({{"cur_job", V::map_value({{"scan_setting", V::map_value({
        {"list", V::array_value({filter})},
        {"sensor_group", V::map_value({{"active_device", V::string_value("10000845")},
            {"sensors", V::array_value({V::map_value({{"device_id", V::string_value("10000845")},
                {"models", V::array_value({laser})}})})}})}})}})}});
}
struct FakeSensor {
    // Intentionally reordered group entries verify lookup uses index, not position.
    V laser = model(S::laser_model_guid, {entry(2, parameter(4, V::double_value(80), true, 0, 100)),
        entry(0, parameter(3, V::int_value(1))), entry(1, parameter(3, V::int_value(0)))});
    V filter = model(S::filter_model_guid(spor::FilterKind::Median, spor::FilterAxis::X),
        {entry(1, parameter(4, V::double_value(0), true, 0, 30)), entry(0, parameter(2, V::boolean_value(false)))});
    V trigger = model(S::trigger_model_guid, {
        entry(0, V::map_value({{"type", V::int_value(14)}, {"active_index", V::int_value(0)}})),
        entry(1, parameter(4, V::double_value(310))),
        entry(2, V::map_value({{"type", V::int_value(1)}, {"group", V::array_value({
            entry(0, parameter(4, V::double_value(100), true, .001, 310)),
            entry(1, parameter(2, V::boolean_value(false)))})}}))});
    V transformation = model(S::transformation_model_guid, {
        entry(0, parameter(4, V::double_value(0), true, -1000, 1000)),
        entry(1, parameter(4, V::double_value(0))), entry(2, parameter(4, V::double_value(0), true, -1000, 1000)),
        entry(3, parameter(4, V::double_value(0), true, -360, 360)),
        entry(4, parameter(4, V::double_value(0), true, -360, 360)),
        entry(5, parameter(4, V::double_value(0), true, -360, 360))});
    int queries = 0, writes = 0;
    bool command_error = false, omit_model = false, stale_readback = false, wrong_result = false;
    bool trigger_alias = true, bad_trigger_alias = false;
    V last_written;
    V invoke(V request) {
        const auto guid = request.map.at("guid").string;
        V result = V::map_value({{"guid", V::string_value(guid)}, {"error",
            V::map_value({{"error_code", V::int_value(command_error ? 7 : 0)},
                          {"error_msg", V::string_value(command_error ? "test failure" : "")}})}});
        if (guid == "08AC8F2C-C128-4DB7-B152-A86993B4CCC5") {
            ++queries;
            check(request.map.at("language_info").signed_value == 1, "Project language missing");
            auto snapshot = project(laser, filter);
            auto& scan = snapshot.map.at("cur_job").map.at("scan_setting");
            scan.map.at("list").array.push_back(trigger);
            scan.map.at("sensor_group").map.at("sensors").array[0].map.at("models").array.push_back(transformation);
            result.map["project_info"] = V::string_value(spor::detail::to_json(snapshot));
        } else {
            ++writes;
            const bool is_laser = guid == "415AE51A-96CA-4137-B71E-3F375525C869";
            const bool is_trigger = guid == "492BC3FC-9212-4772-B811-5313B8DD35A9";
            const bool is_transform = guid == "D2125F5A-4A3C-4542-88AD-B08F1EDE985B";
            check(is_laser || is_trigger || is_transform || guid == "F0E0FE73-E1D1-43BE-91EE-97F6B470E32D",
                  "Unexpected write command");
            check(request.map.at("group").signed_value == (is_laser ? 46 : is_trigger ? 25 : is_transform ? 27 : 14),
                  "Wrong command group");
            if (is_trigger && trigger_alias) {
                result.map["guid"] = V::string_value("26C146DC-FF2D-46BC-B98D-89F2D42E5EF5");
                result.map["group"] = V::int_value(bad_trigger_alias ? 6 : 25);
                result.map["name"] = V::string_value("ScanTriggerSourceCmd");
            }
            const auto field = is_laser ? "laser_param_serialize_string" : "parameter_serialize_string";
            V changed;
            if (is_transform) {
                changed = transformation;
                const auto& values = request.map.at("transform").array;
                check(values.size() == 6, "Transformation array must contain exactly six values");
                for (std::size_t i = 0; i < values.size(); ++i) scalar(changed, i) = values[i];
            } else changed = spor::detail::parse_json(request.map.at(field).string);
            last_written = changed;
            if (!stale_readback && !command_error)
                (is_laser ? laser : is_trigger ? trigger : is_transform ? transformation : filter) = changed;
            if (wrong_result) scalar(changed, 0) = V::double_value(99);
            auto models = V::array_value(omit_model ? std::vector<V>{} : std::vector<V>{changed});
            result.map[is_laser || is_trigger || is_transform ? "ret_param_serialize_string" : "parameter_serialize_string"] =
                V::string_value(spor::detail::to_json(V::map_value({{"models", std::move(models)}})));
        }
        return result;
    }
};

void all_filter_tests() {
    using Kind = spor::FilterKind;
    using Axis = spor::FilterAxis;
    // Independently recorded model IDs from the sensor snapshot/static schema.
    // Each fake exposes only the intended model, so a kind/axis mix-up fails lookup.
    struct Case { Kind kind; Axis axis; const char* guid; };
    const Case cases[] = {
        {Kind::GapFilling, Axis::X, "9D32A30A-E19F-4DFE-9B5C-505D36E9E23A"},
        {Kind::GapFilling, Axis::Y, "93BDDA88-2104-4322-A334-8BD43B885A37"},
        {Kind::Median, Axis::X, "48210C8C-5FB4-43A0-85BB-C0925E0A953B"},
        {Kind::Median, Axis::Y, "9E1DFE0C-601B-4997-B418-B0CF0EFDE3AC"},
        {Kind::Smoothing, Axis::X, "9BF6A40A-4761-4838-85D3-FB1C5B07AC60"},
        {Kind::Smoothing, Axis::Y, "D1CB6937-4E36-4B0C-BFBB-D5B1FC35BBB7"},
        {Kind::Decimation, Axis::X, "118E6103-D55D-43A1-9717-A37D763A0E9E"},
        {Kind::Decimation, Axis::Y, "AD341307-A598-49EC-A2ED-DABDC8AA396C"}
    };
    int index = 0;
    for (const auto& test : cases) {
        FakeSensor sensor;
        const double minimum = .25 + index++, maximum = minimum + 1.5;
        sensor.filter = model(test.guid, {
            entry(1, parameter(4, V::double_value(minimum), true, minimum, maximum)),
            entry(0, parameter(2, V::boolean_value(false)))});
        const auto original = sensor.filter;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto before = settings.filter_settings(test.kind, test.axis);
        check(!before.enabled && before.amount == minimum && before.minimum == minimum && before.maximum == maximum,
              "Filter getter selected the wrong model or ignored its reported range");
        check(sensor.queries == 1 && sensor.writes == 0, "Filter getter wrote settings");
        const auto applied = settings.set_filter(test.kind, test.axis, true, maximum);
        check(applied.enabled && applied.amount == maximum && applied.minimum == minimum &&
              applied.maximum == maximum && sensor.queries == 3 && sensor.writes == 1,
              "Filter boundary update omitted fresh readback or changed the reported range");
        check(sensor.last_written.map.at("guid").string == test.guid,
              "Filter update targeted the wrong kind or axis");
        auto normalized = sensor.last_written;
        scalar(normalized, 0) = V::double_value(minimum);
        scalar(normalized, 1) = V::boolean_value(false);
        check(spor::detail::to_json(normalized) == spor::detail::to_json(original),
              "Filter update changed range, unknown metadata, or uint64 identifiers");
        // These limits intentionally differ from the common device range 0..30.
        // The setter must use a fresh model range rather than a fixed limit.
        rejects([&] { settings.set_filter(test.kind, test.axis, true, minimum - .125); });
        rejects([&] { settings.set_filter(test.kind, test.axis, true, maximum + .125); });
        rejects([&] { settings.set_filter(test.kind, test.axis, true, std::numeric_limits<double>::infinity()); });
        rejects([&] { settings.set_filter(test.kind, test.axis, true, std::numeric_limits<double>::quiet_NaN()); });
        check(sensor.writes == 1, "Out-of-range or non-finite filter amount reached a write");
        const auto disabled = settings.set_filter(test.kind, test.axis, false, minimum);
        check(!disabled.enabled && disabled.amount == minimum && disabled.minimum == minimum &&
              disabled.maximum == maximum && sensor.writes == 2,
              "Filter disable failed to preserve the lower boundary and range");
    }
    for (int failure = 0; failure < 3; ++failure) {
        FakeSensor sensor;
        if (failure == 0) sensor.stale_readback = true;
        if (failure == 1) sensor.wrong_result = true;
        if (failure == 2) sensor.omit_model = true;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_filter(Kind::Median, Axis::X, true, 2.5); });
        check(sensor.writes == 1, "Filter result failure caused a retry");
    }
    {
        FakeSensor sensor;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_filter(static_cast<Kind>(99), Axis::X, true, 2.5); });
        rejects([&] { settings.set_filter(Kind::Median, static_cast<Axis>(99), true, 2.5); });
        check(sensor.queries == 0 && sensor.writes == 0, "Invalid filter enum reached the transport");
    }
}

struct FakeBrightness {
    V intensity = V::map_value({{"guid", V::string_value(S::brightness_model_guid)},
        {"value", parameter(2, V::boolean_value(false))}, {"future", V::string_value("preserve")}});
    int queries = 0, writes = 0;
    bool query_error = false, write_error = false, stale_readback = false;
    bool wrong_result_guid = false, wrong_result_group = false, wrong_result_name = false;
    bool wrong_result_value = false, missing_model = false, duplicate_model = false, wrong_result_type = false;
    V last_request;
    V invoke(V request) {
        const auto guid = request.map.at("guid").string;
        auto result = request;
        if (guid == "08AC8F2C-C128-4DB7-B152-A86993B4CCC5") {
            ++queries;
            const auto snapshot = V::map_value({{"cur_job", V::map_value({
                {"scan_setting", V::map_value({{"list", V::array_value({intensity})},
                    {"sensor_group", V::map_value({{"active_device", V::string_value("10000845")},
                        {"sensors", V::array_value({})}})}})}})}});
            result.map["error"] = V::map_value({{"error_code", V::int_value(query_error ? 9 : 0)}});
            result.map["project_info"] = V::string_value(spor::detail::to_json(snapshot));
            return result;
        }
        ++writes;
        check(guid == "D948B2AB-58DD-4A7A-8BE0-B15459793DBC" &&
              request.map.at("group").signed_value == 17 &&
              request.map.at("name").string == "ScanCollectIntensityCmd" &&
              request.map.at("description").string == "ScanCollectIntensityCmd!",
              "Unexpected brightness command metadata");
        check(request.map.size() == 5 && request.map.at("collect_intensity").type == V::Type::Boolean,
              "Brightness command did not contain only base fields and the dedicated bool");
        last_request = request;
        auto changed = intensity;
        changed.map.at("value").map.at("value") = request.map.at("collect_intensity");
        if (!write_error && !stale_readback) intensity = changed;
        if (wrong_result_value)
            changed.map.at("value").map.at("value") = V::boolean_value(!request.map.at("collect_intensity").boolean);
        if (wrong_result_type) changed.map.at("value").map.at("type") = V::int_value(3);
        std::vector<V> models;
        if (!missing_model) models.push_back(changed);
        if (duplicate_model) models.push_back(changed);
        result.map.erase("collect_intensity");
        result.map["error"] = V::map_value({{"error_code", V::int_value(write_error ? 7 : 0)}});
        result.map["parameter_serialize_string"] =
            V::string_value(spor::detail::to_json(V::map_value({{"models", V::array_value(std::move(models))}})));
        if (wrong_result_guid) result.map["guid"] = V::string_value("unexpected");
        if (wrong_result_group) result.map["group"] = V::int_value(18);
        if (wrong_result_name) result.map["name"] = V::string_value("unexpected");
        return result;
    }
};

void brightness_tests() {
    {
        FakeBrightness sensor;
        const auto original = spor::detail::to_json(sensor.intensity);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        check(!settings.brightness_enabled() && sensor.queries == 1 && sensor.writes == 0,
              "Brightness getter did not read state without writing");
        check(!settings.set_brightness_enabled(false) && sensor.queries == 2 && sensor.writes == 0,
              "Matching disabled brightness state caused a write");
        check(settings.set_brightness_enabled(true) && sensor.queries == 4 && sensor.writes == 1,
              "Brightness enable omitted fresh read/result readback");
        check(sensor.last_request.map.at("collect_intensity").boolean, "Brightness enable sent false");
        check(settings.set_brightness_enabled(true) && sensor.queries == 5 && sensor.writes == 1,
              "Matching enabled brightness state caused a write");
        check(!settings.set_brightness_enabled(false) && sensor.queries == 7 && sensor.writes == 2,
              "Brightness disable did not verify readback");
        check(spor::detail::to_json(sensor.intensity) == original, "Brightness toggles changed unrelated metadata");
    }
    for (int failure = 0; failure < 10; ++failure) {
        FakeBrightness sensor;
        if (failure == 0) sensor.query_error = true;
        if (failure == 1) sensor.write_error = true;
        if (failure == 2) sensor.stale_readback = true;
        if (failure == 3) sensor.wrong_result_guid = true;
        if (failure == 4) sensor.wrong_result_group = true;
        if (failure == 5) sensor.wrong_result_name = true;
        if (failure == 6) sensor.wrong_result_value = true;
        if (failure == 7) sensor.missing_model = true;
        if (failure == 8) sensor.duplicate_model = true;
        if (failure == 9) sensor.wrong_result_type = true;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_brightness_enabled(true); });
        check(sensor.writes == (failure == 0 ? 0 : 1), "Brightness failure caused an unexpected retry/write");
    }
    for (int malformed = 0; malformed < 3; ++malformed) {
        FakeBrightness sensor;
        if (malformed == 0) sensor.intensity.map.at("value").map.at("type") = V::int_value(3);
        if (malformed == 1) sensor.intensity.map.at("value").map.at("value") = V::int_value(1);
        if (malformed == 2) sensor.intensity.map.at("value").map.erase("value");
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_brightness_enabled(true); });
        check(sensor.writes == 0, "Malformed brightness snapshot reached a write");
    }
}

struct FakeSdkServer {
    V state = V::map_value({
        {"enable_sdk_server", V::boolean_value(false)},
        {"data_opt_setting", V::map_value({
            {"enable_scan_data", V::boolean_value(false)},
            {"enable_measure_block_data", V::boolean_value(true)},
            {"sdk_server_ctrl_port", V::uint_value(21061)},
            {"sdk_server_data_port", V::uint_value(21062)},
            {"sdk_server_notify_port", V::uint_value(21063)}})}});
    int queries = 0, writes = 0;
    bool query_error = false, write_error = false, stale_readback = false;
    bool missing_result_port = false, wrong_result_guid = false, wrong_result_enable = false;
    bool drop_result_fast = false, alter_readback_port = false, wrong_result_measurement = false;
    V last_request;
    V& data() { return state.map.at("data_opt_setting"); }
    V invoke(V request) {
        const auto guid = request.map.at("guid").string;
        if (guid == "08AC8F2C-C128-4DB7-B152-A86993B4CCC5") {
            ++queries;
            auto snapshot_state = state;
            if (writes && alter_readback_port)
                snapshot_state.map.at("data_opt_setting").map["sdk_server_ctrl_port"] = V::uint_value(22061);
            const auto snapshot = V::map_value({
                {"cur_job", V::map_value({{"scan_setting", V::map_value({})}})},
                {"sdk_server_state", snapshot_state}});
            return V::map_value({{"guid", V::string_value(guid)},
                {"error", V::map_value({{"error_code", V::int_value(query_error ? 9 : 0)}})},
                {"project_info", V::string_value(spor::detail::to_json(snapshot))}});
        }
        ++writes;
        check(guid == "48BD4DD7-A7A2-4466-9F58-E8947E5DF96F", "SDK helper sent an unexpected command");
        check(request.map.at("group").signed_value == 2 &&
              request.map.at("name").string == "SdkServerSettingCmd" &&
              request.map.at("description").string == "SdkServerSettingCmd", "SDK command metadata mismatch");
        check(request.map.at("sdk_server_enable").type == V::Type::Boolean &&
              request.map.at("sdk_scan_data_enable").boolean, "SDK helper did not preserve a boolean server state and enable scan output");
        check(request.map.at("enable_fast_mode").type == V::Type::Boolean &&
              request.map.at("fast_compress_mode").type == V::Type::Signed, "Fast-mode policy was not explicit");
        last_request = request;
        V result = request;
        result.map["error"] = V::map_value({{"error_code", V::int_value(write_error ? 7 : 0)},
                                           {"error_msg", V::string_value("test error")}});
        const bool published_fast = data().map.count("enable_fast_mode") != 0;
        if (!published_fast || drop_result_fast) {
            result.map.erase("enable_fast_mode");
            result.map.erase("fast_compress_mode");
        }
        if (!stale_readback && !write_error) {
            state.map["enable_sdk_server"] = request.map.at("sdk_server_enable");
            data().map["enable_scan_data"] = request.map.at("sdk_scan_data_enable");
            data().map["enable_measure_block_data"] = request.map.at("sdk_measure_data_enable");
            for (const char* key : {"sdk_server_ctrl_port", "sdk_server_data_port", "sdk_server_notify_port"})
                data().map[key] = request.map.at(key);
            if (published_fast) {
                data().map["enable_fast_mode"] = request.map.at("enable_fast_mode");
                data().map["fast_compress_mode"] = request.map.at("fast_compress_mode");
            }
        }
        if (missing_result_port) result.map.erase("sdk_server_data_port");
        if (wrong_result_guid) result.map["guid"] = V::string_value("unexpected");
        if (wrong_result_enable) result.map["sdk_scan_data_enable"] = V::boolean_value(false);
        if (wrong_result_measurement)
            result.map["sdk_measure_data_enable"] = V::boolean_value(!request.map.at("sdk_measure_data_enable").boolean);
        return result;
    }
};

void sdk_server_tests() {
    {
        FakeSdkServer sensor;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto result = settings.ensure_sdk_server_enabled();
        check(result.changed && result.settings.server_enabled && result.settings.scan_data_enabled,
              "Disabled SDK server was not enabled");
        check(result.settings.measurement_data_enabled && result.settings.control_port == 21061 &&
              result.settings.data_port == 21062 && result.settings.notification_port == 21063,
              "SDK helper changed measurement output or custom ports");
        check(!result.settings.fast_mode && !result.settings.fast_compress_mode &&
              !sensor.last_request.map.at("enable_fast_mode").boolean &&
              sensor.last_request.map.at("fast_compress_mode").signed_value == 0,
              "Unpublished fast-mode settings did not use explicit legacy policy");
        check(sensor.queries == 2 && sensor.writes == 1, "SDK helper omitted fresh query/result readback");
        const auto again = settings.ensure_sdk_server_enabled();
        check(!again.changed && sensor.queries == 3 && sensor.writes == 1,
              "Already-enabled SDK server was needlessly reconfigured");
        const auto state = settings.sdk_server_settings();
        check(state.server_enabled && sensor.writes == 1, "SDK getter performed a write");
    }
    {
        FakeSdkServer sensor;
        sensor.state.map["enable_sdk_server"] = V::boolean_value(true);
        sensor.data().map["enable_fast_mode"] = V::boolean_value(true);
        sensor.data().map["fast_compress_mode"] = V::int_value(2);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto result = settings.ensure_sdk_server_enabled();
        check(result.changed && result.settings.scan_data_enabled && result.settings.fast_mode == true &&
              result.settings.fast_compress_mode == 2, "Scan-output enable did not preserve published fast settings");
        check(sensor.last_request.map.at("enable_fast_mode").boolean &&
              sensor.last_request.map.at("fast_compress_mode").signed_value == 2, "Fast settings changed in request");
    }
    {
        FakeSdkServer sensor;
        sensor.state.map["enable_sdk_server"] = V::boolean_value(true);
        sensor.data().map["enable_scan_data"] = V::boolean_value(true);
        sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
        sensor.data().map["fast_compress_mode"] = V::int_value(3);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto result = settings.ensure_sdk_server_enabled();
        check(!result.changed && result.settings.fast_mode == false && result.settings.fast_compress_mode == 3 &&
              sensor.queries == 1 && sensor.writes == 0, "Ready state or false-valued optional was mishandled");
    }
    for (int failure = 0; failure < 8; ++failure) {
        FakeSdkServer sensor;
        if (failure == 0) sensor.query_error = true;
        if (failure == 1) sensor.write_error = true;
        if (failure == 2) sensor.stale_readback = true;
        if (failure == 3) sensor.missing_result_port = true;
        if (failure == 4) sensor.wrong_result_guid = true;
        if (failure == 5) sensor.wrong_result_enable = true;
        if (failure == 6) sensor.alter_readback_port = true;
        if (failure == 7) {
            sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
            sensor.data().map["fast_compress_mode"] = V::int_value(1);
            sensor.drop_result_fast = true;
        }
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.ensure_sdk_server_enabled(); });
        check(sensor.writes == (failure == 0 ? 0 : 1), "SDK failure caused an unexpected retry/write");
    }
    for (int malformed = 0; malformed < 10; ++malformed) {
        FakeSdkServer sensor;
        if (malformed == 0) sensor.data().map.erase("sdk_server_ctrl_port");
        if (malformed == 1) sensor.data().map["sdk_server_ctrl_port"] = V::uint_value(0);
        if (malformed == 2) sensor.data().map["sdk_server_ctrl_port"] = V::uint_value(65536);
        if (malformed == 3) sensor.data().map["sdk_server_data_port"] = V::uint_value(3);
        if (malformed == 4) sensor.data().map["sdk_server_ctrl_port"] = V::uint_value(21062);
        if (malformed == 5) sensor.data().map["sdk_server_ctrl_port"] = V::uint_value(21059);
        if (malformed == 6) sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
        if (malformed == 7) sensor.data().map["fast_compress_mode"] = V::int_value(0);
        if (malformed == 8) sensor.state.map["enable_sdk_server"] = V::int_value(1);
        if (malformed == 9) {
            sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
            sensor.data().map["fast_compress_mode"] = V::double_value(1.5);
        }
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.ensure_sdk_server_enabled(); });
        check(sensor.writes == 0, "Malformed SDK snapshot reached a write");
    }
}

void measurement_output_tests() {
    for (const bool server_enabled : {false, true}) {
        FakeSdkServer sensor;
        sensor.state.map["enable_sdk_server"] = V::boolean_value(server_enabled);
        sensor.data().map["enable_scan_data"] = V::boolean_value(true);
        sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
        sensor.data().map["fast_compress_mode"] = V::int_value(3);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto disabled = settings.set_measurement_output(false);
        check(disabled.changed && disabled.settings.server_enabled == server_enabled &&
              disabled.settings.scan_data_enabled && !disabled.settings.measurement_data_enabled,
              "Measurement disable changed the server state or scan output");
        check(disabled.settings.control_port == 21061 && disabled.settings.data_port == 21062 &&
              disabled.settings.notification_port == 21063 && disabled.settings.fast_mode == false &&
              disabled.settings.fast_compress_mode == 3,
              "Measurement disable failed to preserve ports and published fast settings");
        check(sensor.queries == 2 && sensor.writes == 1, "Measurement disable omitted fresh query/result readback");
        const auto unchanged = settings.set_measurement_output(false);
        check(!unchanged.changed && sensor.queries == 3 && sensor.writes == 1,
              "Matching measurement configuration caused an unnecessary write");
        const auto enabled = settings.set_measurement_output(true);
        check(enabled.changed && enabled.settings.server_enabled == server_enabled &&
              enabled.settings.scan_data_enabled && enabled.settings.measurement_data_enabled,
              "Measurement enable changed the server state or scan output");
        check(sensor.queries == 5 && sensor.writes == 2, "Measurement enable omitted readback or retried");
    }
    {
        FakeSdkServer sensor;
        sensor.data().map["enable_measure_block_data"] = V::boolean_value(false);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        const auto result = settings.set_measurement_output(false);
        check(result.changed && !result.settings.server_enabled && result.settings.scan_data_enabled &&
              !result.settings.measurement_data_enabled && sensor.writes == 1,
              "Matching measurement flag failed to enable scan output while preserving disabled server");
        check(!sensor.last_request.map.at("enable_fast_mode").boolean &&
              sensor.last_request.map.at("fast_compress_mode").signed_value == 0,
              "Measurement setter did not apply explicit legacy policy for unpublished fast settings");
    }
    for (int failure = 0; failure < 9; ++failure) {
        FakeSdkServer sensor;
        sensor.state.map["enable_sdk_server"] = V::boolean_value(true);
        sensor.data().map["enable_scan_data"] = V::boolean_value(true);
        if (failure == 0) sensor.query_error = true;
        if (failure == 1) sensor.write_error = true;
        if (failure == 2) sensor.stale_readback = true;
        if (failure == 3) sensor.missing_result_port = true;
        if (failure == 4) sensor.wrong_result_guid = true;
        if (failure == 5) sensor.wrong_result_enable = true;
        if (failure == 6) sensor.alter_readback_port = true;
        if (failure == 7) {
            sensor.data().map["enable_fast_mode"] = V::boolean_value(true);
            sensor.data().map["fast_compress_mode"] = V::int_value(2);
            sensor.drop_result_fast = true;
        }
        if (failure == 8) sensor.wrong_result_measurement = true;
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_measurement_output(false); });
        check(sensor.writes == (failure == 0 ? 0 : 1), "Measurement failure caused an unexpected retry/write");
    }
    {
        FakeSdkServer sensor;
        sensor.data().map["enable_fast_mode"] = V::boolean_value(false);
        S settings([&](V request) { return sensor.invoke(std::move(request)); });
        rejects([&] { settings.set_measurement_output(false); });
        check(sensor.writes == 0, "Malformed SDK snapshot reached a measurement-output write");
    }
}
}

int main() {
    try {
        sdk_server_tests();
        measurement_output_tests();
        brightness_tests();
        all_filter_tests();
        FakeSensor sensor;
        S settings([&sensor](V request) { return sensor.invoke(std::move(request)); });
        auto original = sensor.laser;
        const auto value = settings.set_laser_power(12.25);
        check(value.power == 12.25 && value.enable == 0 && value.timing_mode == spor::LaserTimingMode::Strobe,
              "Power update changed unrelated laser values");
        check(sensor.queries == 2 && sensor.writes == 1, "Setter omitted fresh read or readback");
        auto actual = sensor.last_written;
        scalar(original, 0) = V::double_value(12.25);
        check(spor::detail::to_json(actual) == spor::detail::to_json(original), "Laser metadata was not preserved");
        check(actual.map.at("value").map.at("id").unsigned_value == UINT64_MAX, "uint64 metadata lost precision");
        settings.set_laser_timing_mode(spor::LaserTimingMode::Normally);
        check(settings.laser_settings().power == 12.25, "Timing mode setter changed power");
        check(settings.laser_settings().timing_mode == spor::LaserTimingMode::Normally, "Timing enum incorrect");

        auto original_filter = sensor.filter;
        const auto filtered = settings.set_filter(spor::FilterKind::Median, spor::FilterAxis::X, true, 2.5);
        check(filtered.enabled && filtered.amount == 2.5 && filtered.maximum == 30, "Filter update failed");
        actual = sensor.last_written;
        scalar(actual, 0) = scalar(original_filter, 0);
        scalar(actual, 1) = scalar(original_filter, 1);
        check(spor::detail::to_json(actual) == spor::detail::to_json(original_filter), "Filter metadata lost");
        check(settings.models().size() == 4, "Model enumeration missed global/sensor model");
        rejects([&] { settings.read_model(S::laser_model_guid, "wrong-device"); });
        const auto triggered = settings.set_trigger_mode(spor::TriggerMode::Software);
        check(triggered.source == 3 && triggered.frame_rate == 100 && !triggered.gate_on_external_input,
              "Trigger source changed unrelated settings");
        const auto fast = settings.set_maximum_frame_rate();
        check(fast.source == 3 && fast.frame_rate == 310, "Maximum rate did not use sensor capability");
        const auto limited = settings.set_frame_rate(80);
        check(limited.source == 3 && limited.frame_rate == 80 && !limited.gate_on_external_input,
              "Frame rate changed source or external gate");
        sensor.trigger_alias = false;
        check(settings.set_frame_rate(70).frame_rate == 70, "Matching normal trigger GUID was rejected");
        sensor.trigger_alias = true; sensor.bad_trigger_alias = true;
        rejects([&] { settings.set_frame_rate(60); });
        sensor.bad_trigger_alias = false;
        const auto moved = settings.set_transformation({1, 2, 3, 4, 5, 6});
        check(moved.x_mm == 1 && moved.y_mm == 2 && moved.z_mm == 3 && moved.x_degrees == 4 &&
              moved.y_degrees == 5 && moved.z_degrees == 6, "Transformation order or readback incorrect");

        const int before = sensor.writes;
        rejects([&] { settings.set_laser_power(-1); });
        rejects([&] { settings.set_laser_power(101); });
        rejects([&] { settings.set_laser_power(std::numeric_limits<double>::quiet_NaN()); });
        rejects([&] { settings.set_laser_timing_mode(static_cast<spor::LaserTimingMode>(2)); });
        rejects([&] { settings.set_filter(spor::FilterKind::Median, spor::FilterAxis::X, true, 31); });
        rejects([&] { settings.set_frame_rate(311); });
        rejects([&] { settings.set_frame_rate(0); });
        rejects([&] { settings.set_trigger_mode(static_cast<spor::TriggerMode>(9)); });
        rejects([&] { settings.set_transformation({1001, 0, 0, 0, 0, 0}); });
        rejects([&] { settings.set_transformation({0, 0, 0, 361, 0, 0}); });
        check(sensor.writes == before, "Invalid request reached sensor");
        sensor.omit_model = true;
        rejects([&] { settings.set_laser_power(25); });
        sensor.omit_model = false; sensor.wrong_result = true;
        rejects([&] { settings.set_laser_power(26); });
        sensor.wrong_result = false; sensor.stale_readback = true;
        rejects([&] { settings.set_laser_power(27); });
        sensor.stale_readback = false; sensor.command_error = true;
        rejects([&] { settings.set_laser_power(28); });
        sensor.command_error = false;
        auto duplicate = sensor.laser.map.at("value").map.at("group").array.back();
        sensor.laser.map.at("value").map.at("group").array.push_back(duplicate);
        rejects([&] { settings.set_laser_power(29); });
        check(sensor.writes == before + 3, "Malformed schema or error query led to an extra write");
        std::cout << "Settings preservation, validation and readback tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
