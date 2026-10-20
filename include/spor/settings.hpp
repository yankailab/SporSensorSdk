#pragma once

#include "spor/ui.hpp"
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace spor {

enum class LaserTimingMode { Normally = 0, Strobe = 1 };
enum class FilterKind { GapFilling, Median, Smoothing, Decimation };
enum class FilterAxis { X, Y };

struct ParameterModel {
    std::string guid;
    // Empty for project-wide models; otherwise the sensor's device identifier.
    std::string device_id;
    wire::Value json;
};

struct LaserSettings {
    LaserTimingMode timing_mode;
    int enable;
    double power; // Vendor control scale 0..100, not calibrated optical watts.
};

struct FilterSettings {
    bool enabled;
    double amount;
    double minimum;
    double maximum;
};

struct TriggerSettings {
    int source; // 0 continuous/time, 1 encoder, 2 external input, 3 software.
    double frame_rate;
    double maximum_frame_rate; // Derived sensor capability, read-only.
    bool gate_on_external_input;
};

struct Transformation {
    double x_mm = 0, y_mm = 0, z_mm = 0;
    double x_degrees = 0, y_degrees = 0, z_degrees = 0;
};

struct SdkServerSettings {
    bool server_enabled = false;
    bool scan_data_enabled = false;
    bool measurement_data_enabled = false;
    std::uint16_t control_port = 0;
    std::uint16_t data_port = 0; // SDK data/heartbeat TCP port; profile PUB is data_port - 3.
    std::uint16_t notification_port = 0;
    // Both are absent when the firmware does not publish these settings.
    std::optional<bool> fast_mode;
    std::optional<int> fast_compress_mode;
};

struct SdkServerEnableResult {
    SdkServerSettings settings;
    bool changed = false;
};

// Configuration operations use fresh snapshots and preserve all untouched model
// fields. Successful setters require a matching operation result and subsequent
// ProjectGet readback. They do not send a SaveJob command.
// Use one configuration frontend at a time. UiClient must already be connected.
class SettingsClient {
public:
    explicit SettingsClient(UiClient&);
    // Alternate transport for integrations and offline tests. It must implement
    // UiClient::invoke's matching-result contract, not return a dispatch ACK.
    using Invoke = std::function<wire::Value(wire::Value)>;
    explicit SettingsClient(Invoke);

    wire::Value read_project(int language_info = 1);
    SdkServerSettings sdk_server_settings();
    // Invoke before connecting native SDK channels or starting acquisition.
    // Reads fresh state and sends no setting command if server+scan output are
    // already enabled. Otherwise preserves ports, measurement output and any
    // published fast-mode pair, then verifies the result and a fresh readback.
    // If fast-mode fields are absent, explicitly requests legacy false/0.
    // Does not start acquisition or send a SaveJob command.
    SdkServerEnableResult ensure_sdk_server_enabled();
    // Configure before connecting native SDK channels. Keeps scan output on,
    // preserves the current server enabled state, ports and published fast-mode
    // pair, and sets measurement output. Skips a write if both outputs already
    // match. If fast fields are absent, explicitly requests legacy false/0.
    // Does not enable the server or start acquisition; call the helper above
    // first when needed. Verifies the operation result and a fresh readback.
    SdkServerEnableResult set_measurement_output(bool enabled);
    std::vector<ParameterModel> models();
    // Empty device_id selects the active sensor, falling back to a unique global
    // model. Explicit device_id selects that sensor only. No recursive GUID guess.
    ParameterModel read_model(const std::string& guid, const std::string& device_id = "");

    LaserSettings laser_settings();
    LaserSettings set_laser_timing_mode(LaserTimingMode);
    LaserSettings set_laser_power(double power);
    bool brightness_enabled();
    // Controls "Collect intensity" for per-point brightness in profiles, using a
    // dedicated boolean command. Skips the write when already matching, otherwise
    // verifies the returned model and fresh readback. Does not start acquisition.
    // Firmware can recompute trigger limits and exposure parameters after a change.
    bool set_brightness_enabled(bool enabled);
    // The manual specifies filters operate in profile/point-cloud mode with
    // uniform spacing enabled. A successful setting does not enable that mode.
    FilterSettings filter_settings(FilterKind, FilterAxis);
    FilterSettings set_filter(FilterKind, FilterAxis, bool enabled, double amount);
    TriggerSettings trigger_settings();
    TriggerSettings set_trigger_mode(TriggerMode);
    TriggerSettings set_frame_rate(double hz);
    // Sets a numeric rate to the capability reported by the fresh snapshot.
    // This is not an automatic limit-tracking mode.
    TriggerSettings set_maximum_frame_rate();
    Transformation transformation();
    // Manual six-axis transform; does not initiate automatic alignment.
    Transformation set_transformation(const Transformation&);

    // Static helpers inspect an already acquired snapshot without network I/O.
    static std::vector<ParameterModel> models_from_project(const wire::Value&);
    static const char* filter_model_guid(FilterKind, FilterAxis);
    static constexpr const char* laser_model_guid = "DEA16047-ADEB-4D37-818B-6E4F8DF3ED17";
    static constexpr const char* brightness_model_guid = "3C7CC4B3-A4E0-4D06-9641-A623C225F6DD";
    static constexpr const char* trigger_model_guid = "483FCF6A-4072-4717-9276-84635F68A332";
    static constexpr const char* active_area_model_guid = "F93A89C5-05E5-448A-A42B-CA4B2DEED39B";
    static constexpr const char* alignment_model_guid = "4A0014C8-EBF4-467C-9829-D57D6CE5940B";
    static constexpr const char* transformation_model_guid = "9F4D2E22-E39A-48C3-8DE6-94A507AC3AA3";
private:
    Invoke invoke_;
    SdkServerEnableResult write_sdk_server(const SdkServerSettings&);
    LaserSettings write_laser(bool change_mode, LaserTimingMode, double power);
    TriggerSettings write_trigger(int source, double rate, bool use_current_maximum);
};

} // namespace spor
