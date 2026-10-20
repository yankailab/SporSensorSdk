#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace spor {

enum class TriggerMode { Continuous = 0, Encoder = 1, External = 2, Software = 3 };
struct SensorArea {
    double x_range; // Positive extent in mm.
    double z_range; // Positive extent in mm.
    double x_start; // Starting X coordinate in mm.
    double z_start; // Starting Z coordinate in mm.
};

// Small bounded MessagePack codec, implemented here without third-party libraries.
// This also exposes the exact values sent on the wire for protocol investigation.
namespace wire {
struct Value {
    enum class Type { Nil, Boolean, Unsigned, Signed, Float32, Float64, String, Array, Map };
    Type type = Type::Nil;
    bool boolean = false;
    std::uint64_t unsigned_value = 0;
    std::int64_t signed_value = 0;
    double real = 0;
    std::string string;
    std::vector<Value> array;
    std::map<std::string, Value> map;
    static Value boolean_value(bool);
    static Value uint_value(std::uint64_t);
    static Value int_value(std::int64_t);
    static Value float_value(float);
    static Value double_value(double);
    static Value string_value(std::string);
    static Value array_value(std::vector<Value>);
    static Value map_value(std::map<std::string, Value>);
};
std::vector<std::uint8_t> encode(const std::vector<Value>& objects);
std::vector<Value> decode(const std::vector<std::uint8_t>& bytes);
std::vector<std::uint8_t> frame(const std::vector<std::uint8_t>& messagepack);

// Incremental control/notification frame decoder: handles split/coalesced TCP reads.
// Wire layout: BE32(N+4), BE32(N), N bytes of concatenated MessagePack objects.
class FrameDecoder {
public:
    explicit FrameDecoder(std::size_t max_payload = 4 * 1024 * 1024);
    std::vector<std::vector<std::uint8_t>> push(const std::uint8_t*, std::size_t);
    std::size_t buffered_bytes() const noexcept;
private:
    std::size_t max_payload_;
    std::vector<std::uint8_t> partial_;
    std::size_t expected_ = 0;
};
} // namespace wire

struct Options {
    std::string address;
    std::uint16_t control_port = 10061;
    std::uint16_t notification_port = 10063;
    std::string protocol_version = "2.6.0.2";
    std::chrono::milliseconds timeout{3000};
    std::size_t max_notification_bytes = 4 * 1024 * 1024;
};

struct Reply {
    std::string protocol_version;
    std::string command_guid;
    std::uint16_t error_code = 0;
    std::vector<wire::Value> extra;
};

class SensorError : public std::runtime_error {
public:
    SensorError(std::string guid, std::uint16_t code);
    const std::string command_guid;
    const std::uint16_t error_code;
};

// No connection or sensor changes occur in the constructor.
// Connects the notification channel before the command channel; TCP_NODELAY enabled.
// Commands are serialized and wait for a matching GUID acknowledgment.
// A transport/protocol failure closes both channels; call connect() to recover.
// The protocol has no unique request ID. Use one controlling application at a time.
class ControlClient {
public:
    explicit ControlClient(Options);
    ~ControlClient();
    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;
    void connect();
    void disconnect() noexcept;
    bool connected() const noexcept;

    Reply command(const std::string& guid, const std::vector<wire::Value>& arguments = {});
    std::map<std::string, std::string> get_settings(const std::vector<std::string>& names);
    void start();
    void stop();
    void set_scan_mode(int mode);         // 0 image, 1 profile, 2 point cloud
    void set_scan_rate(float hz);
    // Selects SINGLE exposure mode and sets positive integer microseconds.
    // Sensor-specific limits are enforced by firmware; uint32 is the wire range.
    // Native setters confirm acknowledgment, not a fresh configuration readback.
    void set_exposure_us(std::uint32_t us);
    void set_laser_state(int state);      // 0 triggered, 1 always on, 2 off
    void set_trigger_source(int source); // 0 time, 1 encoder, 2 external, 3 software
    void set_trigger_mode(TriggerMode mode) { set_trigger_source(static_cast<int>(mode)); }
    void set_sensor_area(const SensorArea&); // Native ROI type 3: apply, acknowledged
    void reset_sensor_area();               // Native ROI type 4: reset
    void set_external_trigger(bool enabled);
    void software_trigger();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace spor
