# Spor/SLK sensor C++ client

An independent C++17 implementation for controlling the sensor and receiving full
X/Z profiles directly over Ethernet. No vendor `.so`, libzmq, MessagePack,
FlatBuffers, Python, or ROS is needed at runtime.

The tested sensor identifies itself as `L2350L`, protocol `2.6.0.2`, at
`192.168.80.8`. Firmware variants need separate validation.

## Raspberry Pi and Ubuntu

Build the source on Raspberry Pi OS or Ubuntu. A 64-bit OS on an ARM64 Raspberry
Pi is a convenient target; 32-bit ARMv7 Linux and x86-64 Linux are also supported
by the source. The operating-system architecture determines which executable
you must build, even when the board's processor supports 64-bit instructions.

Only a C++17 compiler, the standard C/C++ libraries, and the OS sockets/threading
facilities are required. CMake is an optional build convenience.

```sh
sudo apt install build-essential cmake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
(cd build && ctest --output-on-failure)
```

Without CMake, build the receiver directly:

```sh
g++ -std=c++17 -O2 -pthread -Iinclude \
    src/control.cpp src/profile.cpp src/stream.cpp src/json.cpp src/ui.cpp src/settings.cpp \
    examples/profile_stream.cpp -o profile_stream
```

Source was cross-compiled for ARM64 Linux, ARMv7 hard-float Linux, and x86-64
Linux. Actual hardware tests ran with the same C++ sources compiled for Windows;
execution on a Raspberry Pi has not yet been tested.

Ubuntu x86-64 uses the same source and build commands. Build natively for your
OS; the vendor's x86-64 `.so` is neither used nor copied into this project.
See [VALIDATION.md](VALIDATION.md) for the tested platform and feature boundaries.

## Install and use the SDK library

The default build produces the shared library `libspor_sensor.so` on Linux, along
with the examples and tests. To use Make and install the library, headers, and
CMake package into the default system prefix (`/usr/local` on Linux):

```sh
cmake -S . -B build-install -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cd build-install
make
sudo make install
```

Headers are installed under `/usr/local/include/spor`, and the library and CMake
package under the platform's library directory (usually `/usr/local/lib`, with
the package in `cmake/SporSensorSDK` beneath it). Set `CMAKE_INSTALL_PREFIX` when
configuring to choose another prefix. Set `-DBUILD_SHARED_LIBS=OFF` to build a static
library instead (`libspor_sensor.a` on Linux). For an existing build directory
configured for static libraries, pass `-DBUILD_SHARED_LIBS=ON` when reconfiguring.

Other CMake projects can then use:

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_app LANGUAGES CXX)

find_package(SporSensorSDK CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE SporSensorSDK::spor_sensor)
```

The imported target supplies the include directory, C++17 requirement, and system
dependencies. Include headers as, for example, `#include <spor/control.hpp>`.
For a custom installation prefix, configure the consuming project with
`-DCMAKE_PREFIX_PATH=/path/to/prefix`.

## Sensor preparation

Connect by wired Ethernet. Give the Pi a unique address on `192.168.80.0/24`,
for example `192.168.80.20`, while the sensor remains `192.168.80.8`. Avoid
duplicating the desktop's `192.168.80.100` address.

Enable **SDK Server** and **Scan source output** using the automatic initialization
below, or SLK's **Manage → SDK Service** panel.
Use Profile acquisition. The live validation used uniform spacing, uncompressed
legacy profiles. The decoder also handles nonuniform legacy profiles.

The SDK defaults are:

| TCP port | Purpose |
|---|---|
| 10061 | Commands |
| 10063 | Acknowledgments |
| 10062 | SDK data-client connection; keep it open |
| 10059 | ZMTP profile publisher; derived as data port minus three |

Use one application to issue commands at a time. SLK can remain open for
observation, but simultaneous changes can race. The native control protocol
does not include unique transaction IDs.

## Run

```sh
# Read a supported setting; this does not report acquisition state.
./build/sensor_control 192.168.80.8 status

# Start acquisition, receive for ten seconds, and stop.
./build/profile_stream 192.168.80.8 --start --seconds 10

# Receive continuously from acquisition started elsewhere.
./build/profile_stream 192.168.80.8

# Preserve one full final profile, including invalid samples.
# CSV is written after acquisition ends, outside the receive loop.
./build/profile_stream 192.168.80.8 --start --seconds 10 --snapshot last.csv
```

## Automatically enable SDK service

The configuration service operates independently of the SDK listener ports.
`SettingsClient::ensure_sdk_server_enabled()` reads the current state first. If
both SDK Server and Scan source output are enabled, it sends no configuration
write. Otherwise it enables both, checks the operation result, and confirms a
fresh readback **before your application opens native SDK connections**.

Close SLK while using this configuration connection. For the tested sensor:

```sh
# Read the current SDK state, including the active ports.
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 sdk-status

# Enable if needed, then exit without starting acquisition.
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 sdk-enable

# Check/enable first, connect using the returned ports, then receive scans.
./build/profile_stream 192.168.80.8 --auto-enable-sdk --sensor-id 10000845 \
    --start --seconds 10
```

Use this initialization once per application startup:

```cpp
#include "spor/settings.hpp"
#include "spor/stream.hpp"

spor::UiOptions ui_options;
ui_options.address = "192.168.80.8";
ui_options.sensor_id = "10000845"; // This sensor's serial/topic namespace.
spor::UiClient ui(ui_options);
ui.connect();                    // Does not require the SDK server to be ON.
spor::SettingsClient settings(ui);
auto ready = settings.ensure_sdk_server_enabled();
// ready.changed is false when no enable command was needed.
ui.disconnect();

spor::Options control_options;
control_options.address = ui_options.address;
control_options.control_port = ready.settings.control_port;
control_options.notification_port = ready.settings.notification_port;
spor::ControlClient control(control_options);

spor::StreamOptions stream_options;
stream_options.address = ui_options.address;
stream_options.data_port = ready.settings.data_port;
spor::ProfileStream stream(stream_options);

control.connect();               // Only after verified server + scan-source ON.
stream.connect();
control.start();
// Repeatedly call stream.receive(); see examples/profile_stream.cpp for cleanup.
// Call control.stop() when your application finishes.
```

The helper preserves the measurement-output flag and existing ports. It also
preserves fast-mode/compression settings when the sensor publishes them. If the
firmware omits those fields, a necessary enable command explicitly requests
legacy/uncompressed mode (`false`/`0`); firmware may ignore unsupported fields.
An already-ready server is left untouched, including its current stream format.

Applying SDK settings restarts its listeners and disconnects existing SDK clients.
Call the helper before opening them. On an exception, do not assume readiness
or continue opening SDK channels; reconnect the UI and read the state again.
It never starts acquisition, changes trigger/laser settings, or sends SaveJob.

This is automatic enablement when your program starts. Sensor-side persistence
is separate: vendor code saves SDK flags with the project and loads them at
boot, but reboot retention has not been tested here. SLK's Auto Run option
controls acquisition startup and is separate from SDK-server enablement.

## Receive profiles without measurement output

`SettingsClient::set_measurement_output(false)` disables measurement-block
publication and keeps **Scan source output** enabled. It reads the current
settings first, preserves the server's enabled state and ports, checks the
operation result, and verifies a fresh readback. Repeating an already-satisfied
request sends no write. Pass `true` to restore measurement output.

Stop acquisition and disconnect existing native SDK clients before changing
these settings: applying an SDK setting restarts the native listeners.
Close SLK while using the configuration client.

```sh
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 sdk-enable
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 measurement-output off
./build/profile_stream 192.168.80.8 --start --seconds 10
```

For C++ startup, after connecting `UiClient` and constructing `SettingsClient`,
use this sequence **before opening the native control and stream connections**:

```cpp
settings.ensure_sdk_server_enabled();
auto ready = settings.set_measurement_output(false);
// ready.settings: server ON, scan source ON, measurement output OFF.
// Use its returned ports for the native clients, as in the example above.
ui.disconnect();
```

The measurement setter itself does not turn on a disabled SDK server or start
acquisition. It uses the same published-fast-settings preservation and explicit
legacy fallback policy as the enable helper. It does not send SaveJob.
This flag controls publication of measurement results; it does not disable
on-sensor measurement tools or promise to reduce their processing time.

## Acquisition lifetime

`--start` explicitly takes responsibility for starting and stopping acquisition.
It does not restore a previously running acquisition state. Without `--start`,
the example neither starts nor stops the sensor. Ctrl+C exits; a blocked receive
can take up to the configured timeout to return. The example reports a failed
stop attempt rather than claiming acquisition stopped.

The default receive timeout is three seconds. For sparse external/software
triggers, increase `StreamOptions::timeout`. On timeout or malformed input the
stream closes; explicitly reconnect to continue.

## Native control API

```cpp
spor::Options options;
options.address = "192.168.80.8";
spor::ControlClient sensor(options);
sensor.connect();
sensor.set_laser_state(0);   // Emission state: triggered
sensor.start();
// Receive and process profiles.
sensor.stop();
```

| Method | Meaning |
|---|---|
| `start()`, `stop()` | Acquisition |
| `set_laser_state(0/1/2)` | Triggered / always on / off emission state |
| `set_scan_mode(0/1/2)` | Image / profile / point cloud |
| `set_scan_rate(hz)` | Requested scan rate; sensor limits still apply |
| `set_exposure_us(us)` | Select single exposure mode and set camera exposure in microseconds |
| `set_trigger_source(0/1/2/3)` | Time / encoder / external / software |
| `set_trigger_mode(TriggerMode)` | Typed equivalent of the trigger-source setter |
| `set_sensor_area({x_range,z_range,x_start,z_start})` | Apply profile ROI in mm |
| `reset_sensor_area()` | Reset profile ROI |
| `set_external_trigger(bool)` | External trigger gate |
| `software_trigger()` | One software trigger |
| `get_settings({"GateOnExternalInput"})` | Verified supported getter |

Laser emission state is separate from SLK's **Normally/Strobe** timing mode.
Camera exposure also affects illumination duration in triggered operation;
it is not a laser-power percentage.

The CLI exposes these native controls. For example:

```sh
./build/sensor_control 192.168.80.8 laser 0
./build/sensor_control 192.168.80.8 mode 1
./build/sensor_control 192.168.80.8 trigger 0
./build/sensor_control 192.168.80.8 rate 100
```

Only start/stop, triggered laser emission, and the external-gate getter were
hardware-validated in this session. Other setters were reconstructed from the
vendor code; their accepted values depend on the sensor.

## Configure exposure, laser power, sensor area, and filters

All four controls are available directly from C++. The native `ControlClient`
handles exposure and sensor area; `SettingsClient` handles laser power and
filters through the independent configuration service.

| Setting | C++ method | Values and confirmation |
|---|---|---|
| Exposure | `control.set_exposure_us(us)` | Selects single exposure mode; positive integer microseconds; native acknowledgment; firmware limits apply |
| Laser power | `settings.set_laser_power(percent)` | Vendor scale 0..100; preserves timing/enable; result and fresh readback |
| Sensor area | `control.set_sensor_area({x_range,z_range,x_start,z_start})` | All in mm, positive extents; native acknowledgment |
| Reset area | `control.reset_sensor_area()` | Resets profile ROI; native acknowledgment |
| Filters | `settings.set_filter(kind,axis,enabled,amount)` | Gap filling, median, smoothing, decimation; X/Y; result and fresh readback |

`examples/configure_sensor.cpp` is a complete runnable example that combines
these clients. It is built by CMake as `configure_sensor`. Close SLK before
running it. This command uses illustrative values; choose values for your setup:

```sh
./build/configure_sensor 192.168.80.8 --sensor-id 10000845 \
    --exposure-us 1000 \
    --laser-power 80 \
    --area 200 200 -100 0 \
    --filter median x on 1.0 \
    --filter smoothing x off 1.0
```

Omit an option to leave that setting alone. Repeat `--filter` for multiple
filters. Use `--area-reset` instead of `--area ...` to reset the profile area.
The program validates arguments before connecting and checks requested filter
amounts against the reported ranges before writing settings. It then ensures
SDK/scan output are enabled, stops acquisition, and applies area, exposure,
power, and filters in that order. It leaves acquisition stopped.

Changes are sequential, not transactional: if a later operation fails, earlier
acknowledged changes remain applied. Exposure/area acknowledgments do not prove
fresh readback or physical measurement quality. No SaveJob is sent.
Setting exposure selects single exposure mode; it does not preserve a previous
multiple-exposure configuration. The unsigned 32-bit argument is the wire format,
not the sensor's permitted exposure range.

The corresponding calls in your own program are:

```cpp
// With ControlClient control and SettingsClient settings connected:
control.stop();
control.set_sensor_area({200.0, 200.0, -100.0, 0.0});
control.set_exposure_us(1000);
auto laser = settings.set_laser_power(80.0);
auto filter = settings.set_filter(
    spor::FilterKind::Median, spor::FilterAxis::X, true, 1.0);
// Connect the profile receiver before restarting acquisition.
```

Read `settings.laser_settings()` and `settings.filter_settings(kind,axis)` for
current power and filter values/ranges. Sensor area can be inspected with
`read_model(active_area_model_guid)`; the complete configuration remains
available through `read_project()`.
The existing `sensor_control` and `sensor_settings` CLIs also expose these
individual operations. Filters require uniform spacing in profile/point-cloud
mode; X/Y select filter directions, not X/Z coordinates. Use **X filters for
individual X/Z profiles**. Y filters apply across profiles in point-cloud
processing. The amount is a span in the sensor's point-spacing units; firmware
converts it to a sample count. It is not a raw window-size count or decimation
factor. Filtering can alter samples and sample counts.

## Laser, triggering, filters, and alignment settings

`SettingsClient` reads the current complete parameter model, changes only the
requested field, checks the operation result, and reads the setting back.
`UiClient` implements the separate configuration transport used by SLK.
**Close SLK before connecting this client**: the firmware uses a fixed frontend
reply-service name, so two configuration clients can compete for replies.

The configuration connection needs bidirectional access: UDP 10317/10318,
multicast group `239.255.0.7`, dynamically discovered sensor TCP endpoints, and
two incoming TCP connections from the sensor to the client's ephemeral ports.
The ordinary profile stream does not require those configuration callbacks.
Use the wired sensor interface. `UiOptions::local_address` can select it explicitly.

Providing the serial number allows immediate exact-topic discovery. For this
sensor it is `10000845`; this is a topic namespace, not a TCP port. Automatic
discovery is available when multicast advertisements reach the client.
On a discovery timeout, check the interface and firewall diagnostics before
reconnecting. No setting is changed by connecting or discovering.

```sh
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 show
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 laser-mode normally
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 laser-power 80
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 brightness
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 brightness on
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 trigger continuous
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 rate 100

# Read current filter before deciding whether to enable/change it.
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 filter median x
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 transform
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 area
./build/sensor_settings 192.168.80.8 --sensor-id 10000845 alignment
```

The API is usable directly from C++:

```cpp
#include "spor/settings.hpp"

spor::UiOptions options;
options.address = "192.168.80.8";
options.sensor_id = "10000845";
spor::UiClient ui(options);
ui.connect();
spor::SettingsClient settings(ui);
auto laser = settings.set_laser_timing_mode(spor::LaserTimingMode::Normally);
laser = settings.set_laser_power(80);
auto trigger = settings.set_trigger_mode(spor::TriggerMode::Continuous);
trigger = settings.set_frame_rate(100);
```

To build the settings example without CMake:

```sh
g++ -std=c++17 -O2 -pthread -Iinclude \
    src/control.cpp src/json.cpp src/ui.cpp src/settings.cpp \
    examples/sensor_settings.cpp -o sensor_settings
```

| Interface | Details |
|---|---|
| `laser_settings()`, `set_laser_timing_mode()`, `set_laser_power()` | Normally=0, Strobe=1; power is the vendor 0–100 control scale, not optical watts |
| `brightness_enabled()`, `set_brightness_enabled(bool)` | Read/set Collect intensity; per-point brightness in profile output |
| `trigger_settings()`, `set_trigger_mode()` | Continuous, software, external, or encoder source |
| `set_frame_rate(hz)` | Requested time-trigger rate, validated against the current reported limit |
| `set_maximum_frame_rate()` | Sets the numeric rate to the current maximum capability; does not create an automatic limit-tracking mode |
| `filter_settings(kind,axis)`, `set_filter(kind,axis,on,amount)` | Gap filling, median, smoothing, decimation; X or Y; uses the sensor's current numeric range |
| `transformation()`, `set_transformation(...)` | Manual XYZ translations in mm and XYZ rotations in degrees |
| `read_model(alignment_model_guid)` | Complete alignment settings/status model |
| `read_model(active_area_model_guid)` | Complete active-area model; apply/reset via `ControlClient` |
| `read_project()`, `models()`, `read_model(guid)` | Full configuration inspection, including fields without typed setters |

Software triggering requires `set_trigger_mode(TriggerMode::Software)`, running
acquisition, and a call to `ControlClient::software_trigger()` for each trigger.
Connect the receiver before starting. Increase its timeout if triggers are sparse.

`maximum-rate` is also a CLI command. The maximum was 310 Hz during this session;
the value can change with exposure and sensor area. It is not a guarantee that
your host will process every frame at that rate. The trigger model's Boolean
field is **Gate on External Input**, not a "use maximum frame rate" switch.

The filter CLI accepts `filter TYPE x|y on|off AMOUNT`. Filters require uniform
spacing in profile/point-cloud mode. Individual profile filtering uses X
parameters. Y denotes the across-profile direction in point-cloud processing,
not the Z coordinate. A filter can alter or remove measured samples;
leave it disabled when you need the unfiltered profile.

The transform CLI accepts `transform X Y Z RX RY RZ`. It changes the manual
coordinate transform; it does not run automatic alignment/calibration.
Sensor area uses `sensor_control IP area XRANGE ZRANGE XSTART ZSTART`, all in mm,
or `area-reset`. The manual states that applying ROI disables half-data
sampling. These area and transform writes were not exercised on the real sensor.

Laser timing/power, trigger source/rate, and median-X enable changes were
live-tested and restored. Other filter families share the reconstructed command
but have not each been exercised on hardware. Settings calls do not send SaveJob;
verify persistence separately if you require settings to survive restart.

## Full profiles in your application

Enable per-point brightness before starting acquisition:

```cpp
// UiClient is connected; no acquisition is running.
settings.ensure_sdk_server_enabled();
settings.set_measurement_output(false);
settings.set_brightness_enabled(true); // Sensor's "Collect intensity" setting.
settings.set_laser_timing_mode(spor::LaserTimingMode::Normally);
// Now connect native control/stream clients and start acquisition.
```

The brightness getter reads a fresh configuration snapshot. The setter sends a
dedicated Boolean command, validates the operation result and fresh readback,
and skips the write when already matching. Pass `false` to disable intensity
collection. It does not start acquisition or send SaveJob. Firmware may recompute
trigger limits and exposure parameters when collection changes; read those
settings again if your application depends on their limits.

This setting is separate from measurement-block output. Keeping measurement
output OFF does not prevent brightness from accompanying X/Z profiles.

```cpp
#include "spor/stream.hpp"

spor::StreamOptions options;
options.address = "192.168.80.8";
spor::ProfileStream stream(options);
stream.connect();            // Connect before sending sensor.start().

for (;;) {
    auto frames = stream.receive();
    for (const auto& frame : frames) {
        // frame.frame_id, frame.timestamp, frame.encoder
        for (const auto& line : frame.lines) {
            // line.side, line.line_index, line.metadata
            for (std::size_t i = 0; i < line.points.size(); ++i) {
                const auto& point = line.points[i];
                if (line.has_brightness) {
                    const std::uint8_t brightness = line.brightness[i];
                    // Raw intensity 0..255, associated with this exact sample.
                    // It remains available even when point.valid is false.
                    (void)brightness; // Replace with your processing.
                }
                if (!point.valid) continue;
                // Use point.x and point.z here (sensor coordinate units).
            }
        }
    }
}
```

See `examples/profile_stream.cpp` for a complete program with connection,
start/stop, signal handling, frame-gap counters, and CSV output.

Every sample remains in `line.points`, including invalid samples. `valid=false`
means the sensor could not produce that point; invalid Z is represented by the
vendor sentinel `1e9`. Uniform profiles still have a meaningful X grid at an
invalid Z. Nonuniform profiles carry both measured X and Z arrays. Optional
brightness has a separate array aligned to points.

| Data | C++ access |
|---|---|
| Frame ID, raw timestamp, raw encoder count | `frame.frame_id`, `frame.timestamp`, `frame.encoder` (all `uint64_t`) |
| Sensor side and line index within that side | `line.side`, `line.line_index` |
| Sample count, including invalid slots | `line.points.size()` |
| Optional raw brightness | `line.has_brightness`; then `line.brightness[i]` (`uint8_t`, 0..255) |
| Ordering and uniform-spacing flags | `line.metadata.is_order`, `line.metadata.uniform` |
| X/Z resolution | `line.metadata.resolution_x`, `line.metadata.resolution_z` |
| X/Z bounds | `line.metadata.x_begin`, `x_end`, `z_begin`, `z_end` |
| X/Z translation | `line.metadata.trans_x`, `line.metadata.trans_z` |

Brightness and metadata decoding are implemented for legacy profiles and raw
fast modes. Fast modes 1/6 carry brightness; modes 0/5 do not. When brightness is
present, its vector has exactly one entry per point. When absent, the vector is
empty and `has_brightness` is false. A present value of zero is a real intensity
value, not an indication of missing data. Brightness calibration/physical units
are not established.

The live sensor now transmits brightness after enabling Collect intensity.
With Normally laser mode and power 80, a five-second test received 523 profiles
with 4,286 brightness values per profile and no frame-ID gaps. There were 16,166
valid X/Z samples across that capture, with raw brightness 13..167 at valid
coordinates. The best profile had 71 valid points; most sample slots remained
invalid, so this is still sparse surface coverage.

A saved real sensor fixture verifies exact X/Z/intensity associations.
Synthetic tests additionally verify invalid-point handling and sample reversal.
Brightness presence is still optional: always check `has_brightness` because
another configuration or stream format can omit it. The example prints raw
timestamp, encoder and `brightness_samples`; its CSV leaves brightness cells
empty when absent.

If measurement output is also enabled, the sensor interleaves measurement-block
messages on the same publisher. The profile receiver checks their outer length
and skips them; it continues returning every profile. It does not decode
measurement-tool results. Unknown message GUIDs still produce an error.

The timestamp and encoder fields are returned unchanged. Timestamp units and
host synchronization have not been established; do not subtract the timestamp
directly from a host clock to claim latency.

## Latency and data completeness

The receiver blocks directly on TCP, uses TCP_NODELAY, and does not introduce
a polling sleep, disk logging, or a large application queue. It returns every
frame contained in each received application message.

Keep the receiving loop fast. If processing is expensive, move complete frames
to a bounded worker queue. To preserve every scan, the worker must sustain the
incoming rate; an indefinitely growing queue creates increasing delay. If your
application deliberately retains only the newest frame, that discards scans and
must be an explicit application choice.

Configure the sensor before acquisition, or from a separate control thread.
Settings verification downloads a configuration snapshot; do not call those
getters/setters inside the profile receive loop. Each client object should have
one owning thread.

TCP reliability does not prove that the sensor published every acquired frame.
The sensor's publisher can drop frames when its own queue fills. Monitor
`frame_id` gaps and restarts. No gaps were observed in the 30-second C++ test:
3,023 profiles, 4,286 samples each, approximately 100 profiles/s at the current
sensor settings. This is an observed rate, not a maximum-rate or end-to-end
latency benchmark.

Legacy uniform and nonuniform formats and fast raw formats are implemented.
Fast formats need a metadata header before their data. Subscription/start timing
can lose that header; a missing-header error requires reconnecting and, where
appropriate, restarting acquisition. Use the tested legacy format initially.
Compressed fast modes are disabled by default: they reconstruct/interpolate
samples and have only synthetic/static validation.

## Validation and scope

Tests cover fragmented/coalesced TCP frames, handshakes, timeouts, malformed
lengths, bounded parsing, acknowledgments, invalid coordinates, and captured
real profiles with and without finite points. Tests never connect to a real
sensor; transport tests use loopback mocks.

The implementation is an interoperability subset, not a replacement for every
feature in SLK. Image streaming, firmware updates, calibration, job editing,
and measurement-tool configuration are outside this implementation.

## License

This project is licensed under the [MIT License](LICENSE).
