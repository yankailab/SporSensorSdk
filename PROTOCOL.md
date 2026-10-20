# Protocol implemented by this client

Reconstructed from the user's Titic SDK 2.6.0.2 headers and x86-64 library,
the SLK application's bundled sensor backend, and traffic exchanged with the
user's L2350L at 192.168.80.8. This is an interoperability implementation, not
a vendor specification. No vendor executable/library is distributed here.
See VALIDATION.md for which paths were exercised on hardware.

## Native commands

TCP 10061 carries commands; TCP 10063 carries notifications. The client connects
notifications first, serializes commands, and waits for an acknowledgment with
the expected command GUID. There is no unique request ID, so a failed exchange
closes both connections to prevent a stale acknowledgment matching a later call.

Each message is:

```
BE32(N + 4) | BE32(N) | N bytes
```

Those bytes contain consecutive MessagePack values, without an enclosing array:
version string `"2.6.0.2"`, command GUID string, then argument values.
Replies contain version, GUID, unsigned error code, and optional result values.
Code zero is success. No extra application handshake was observed.

| Operation | GUID | Argument |
|---|---|---|
| Start/stop | 8D28F952-B56D-41D1-8940-EAFB8973E2A4 | Boolean |
| Exposure | 4E7853AD-DCB5-4798-A9AC-418BFFD799DD | uint32 microseconds |
| Laser emission state | D027EB72-F1CB-482A-9BCE-A99F336F4BAD | 0 triggered, 1 always on, 2 off |
| Scan mode | 75589271-C2EA-4C55-A3C9-08789A0A1080 | 0 image, 1 profile, 2 cloud |
| Frame rate | 79E3B2E9-0B22-4579-B875-C64FE8EA5220 | float32 Hz |
| Trigger source | CB1F9CDC-E24D-4953-A4FB-A0D0013BA08D | 0 time, 1 encoder, 2 external, 3 software |
| ROI | 842E7DAB-7427-413A-ABBA-885EB35D40D4 | int32 type, array of four float64 values |
| External gate | 3FA21F0A-594D-410A-A346-CAD53CB514FF | Boolean |
| Software trigger | C69C166B-82DD-41E5-A260-CED99C4394C9 | None |
| Get setting | 36003A11-97A7-4FC8-A01A-254BAF774A74 | Array of names |

ROI type 3 applies, type 4 resets. Array order is X range, Z range, X start,
Z start, in mm. The verified native getter name is `GateOnExternalInput`;
it does not expose the complete configuration.

The native exposure command selects single exposure mode and sets a one-value
exposure list; it is not a mode-preserving update of a multiple-exposure setup.
Its uint32 payload specifies microseconds, but accepted limits come from the
sensor. Native exposure and area setters validate basic input and wait for a
matching acknowledgment; they do not obtain fresh configuration readback.

## Profile channel

Keep TCP 10062 connected. Actual profile data arrives from a ZMTP publisher on
10059 (the SDK data port minus three). The client uses a ZMTP 3.0 NULL handshake,
SUB socket metadata, and an empty subscription. TCP byte reads are not message
boundaries; the implementation parses short/long ZMTP frames before decoding.

An application message starts with two length-prefixed strings: version and
format GUID. Their lengths are BE32. Legacy profiles use GUID
`AB7AB0CB-75CB-47B6-8F5F-842A4F964621`:

1. BE64 frame ID, timestamp, encoder; one-byte top/bottom presence flags.
2. Each present side has BE32 line count.
3. Each line has one-byte order/uniform flags, eight little-endian float64
   metadata values, BE32 count, then signed BE16 Z samples.
4. Nonuniform lines additionally carry BE32 X count and signed BE16 X samples.
5. A brightness-present byte optionally precedes one brightness byte per sample.

Metadata order: X resolution, Z resolution, X begin, X end, Z begin, Z end,
X translation, Z translation.

The three frame fields retain their complete 64-bit unsigned values. All eight
metadata doubles and both flags are exposed in `ProfileLine::metadata`.
Brightness is optional raw uint8 data (0..255), indexed exactly like the point
array, including invalid-coordinate slots. Missing brightness produces an
empty vector and a false presence flag; it is not replaced with zero values.
Timestamp units and brightness calibration remain unverified.

```
uniform X = sample_index * resolution_x + x_begin
nonuniform X = raw_x * resolution_x + trans_x
Z = raw_z * resolution_z + trans_z
```

Absolute raw sample values above 30000 are invalid. The SDK's coordinate
sentinel is `1e9`; the client also supplies an explicit Boolean validity flag.
It preserves sample slots. In nonuniform mode an invalid X or Z invalidates
the point. A uniform invalid Z still has its grid X.

Fast metadata GUID: `C5225972-FEEB-4E54-B33B-787C12A5451A`.
Fast data GUID: `C86EA1C0-517F-4FF5-8350-5A0D43D01B6A`.
Modes 0/1/5/6 are raw; 1/6 include brightness and 5/6 reverse destination order.
Fast counts and sample records use little-endian integers. The decoder requires
a preceding metadata message. Compressed modes 10/11/15/16 reconstruct and
interpolate samples; they are opt-in and have not been hardware-validated.

Measurement-block GUID `4612934F-F5D0-44DA-8360-7EE3DB6C2DCB` can be interleaved
when measurement output is enabled. After the common envelope it carries one
BE32-length-prefixed binary string. The profile decoder bounds-checks that
string, requires full message consumption, and skips it without interpreting its
contents. Profile reception therefore also works when measurement output is
enabled. `SettingsClient::set_measurement_output(false)` can instead disable
these messages while keeping scan-source output enabled. It controls result
publication, not execution of the sensor's measurement tools.
Unrecognized GUIDs remain errors.

## Configuration channel used by SLK

This is separate from the native SDK channels. UDP 10317/10318 discovery uses
multicast group 239.255.0.7 and datagrams `LE16(length) | UTF-8 JSON`.
The format is a vendor JSON adaptation of Gazebo/Ignition Transport discovery.
Advertisements contain dynamic TCP endpoints and process/node UUIDs. The sensor
serial is part of topic names; no wildcard discovery request was established.

For serial `S`:

```
@/S@/Profilomete/frontend/json
@/S@/Profilomete/frontend/json_req_rep
@/S@/Profilomete/frontend/json_frontend_response_to_backend
```

Discovery types used: 1 advertise, 2 exact-topic query, 3 remove own
advertisement, 4 heartbeat, 6 subscriber registration, 7 subscriber removal.
The client never unregisters another frontend.

Service requests use a DEALER/ROUTER ZMTP exchange with eight application parts:

```
topic, callback_endpoint, callback_identity, node_uuid, request_uuid,
command_json, "Transport.Message", "Transport.Message"
```

The callback endpoint must be reachable from the sensor. The dispatch ACK is
five parts: topic, node UUID, request UUID, ACK JSON, success string `"1"`.
It only confirms dispatch, not completion.

The client also advertises its own reverse result service with the fixed third
topic above. The sensor sends final results as eight-part service requests.
The client acknowledges those through the sensor's specified callback endpoint.
Regular four-part PUB messages can also contain results. Results are correlated
by `run_time_guid`; settings additionally validate command type, error, returned
model, and a fresh configuration readback.

Only one configuration frontend should run. SLK and a second client otherwise
compete for the fixed result-service name.

All commands require string `guid`, `name`, `description`, `run_time_guid` and
numeric `group`. The vendor parser assumes these fields exist; the client
validates them before transmission.

| Operation | Group | Request GUID | Payload |
|---|---:|---|---|
| Get project | 2 | 08AC8F2C-C128-4DB7-B152-A86993B4CCC5 | `language_info:1` |
| Laser | 46 | 415AE51A-96CA-4137-B71E-3F375525C869 | `laser_param_serialize_string` |
| Collect intensity | 17 | D948B2AB-58DD-4A7A-8BE0-B15459793DBC | `collect_intensity` Boolean |
| Filter | 14 | F0E0FE73-E1D1-43BE-91EE-97F6B470E32D | `parameter_serialize_string` |
| Trigger | 25 | 492BC3FC-9212-4772-B811-5313B8DD35A9 | `parameter_serialize_string` |
| Manual transform | 27 | D2125F5A-4A3C-4542-88AD-B08F1EDE985B | `transform:[X,Y,Z,RX,RY,RZ]` |
| SDK server settings | 2 | 48BD4DD7-A7A2-4466-9F58-E8947E5DF96F | Server/output flags and ports |

On this firmware, trigger results use GUID
`26C146DC-FF2D-46BC-B98D-89F2D42E5EF5` with group 25 and name
`ScanTriggerSourceCmd`. This specific alias is validated. Other GUID mismatches
are rejected.

Parameter strings contain complete preserved JSON models. Children are located
by their explicit `index`, not array position. Laser model indices 0/1/2 hold
Normally/Strobe, the enable value, and power. Mode/power setters preserve enable.
Configuration snapshots retain integer IDs without passing them through double.

The four filter amounts are spans in point-spacing units. The backend converts
them to integer sample counts by rounding amount divided by spacing. They are
not raw point-count windows or decimation factors. Individual profile processing
uses the X filter parameters. Point-cloud processing uses X and Y parameters,
where Y is the across-profile direction.

Brightness collection uses name `ScanCollectIntensityCmd` and description
`ScanCollectIntensityCmd!`. The request contains the direct `collect_intensity`
Boolean, not a serialized parameter model. Its final result has the same GUID,
group and name; `parameter_serialize_string` contains JSON with a `models`
array, including the updated intensity model and related timing models.
The client validates the base error, result identity, returned intensity model,
and fresh project readback.

The global intensity model GUID is `3C7CC4B3-A4E0-4D06-9641-A623C225F6DD`,
under `cur_job.scan_setting.list`. Its `value.type` is 2 and `value.value` is
the Boolean collection flag. Vendor execution updates reconstruction and camera
intensity collection and can recompute timing/exposure limits. No separate
brightness flag was found in SDK server settings. Live legacy profiles contained
one brightness byte per X/Z sample after enabling this collection flag.

SDK bootstrap uses name/description `SdkServerSettingCmd`, with Boolean
`sdk_server_enable`, `sdk_scan_data_enable`, `sdk_measure_data_enable`, and integer
`sdk_server_ctrl_port`, `sdk_server_data_port`, `sdk_server_notify_port`.
Optional `enable_fast_mode` and `fast_compress_mode` default to false/zero in the
vendor parser; omitting them is not a promise to preserve their old values.

The final result has the same command GUID and fields plus the base error object.
Fresh project readback uses `sdk_server_state.enable_sdk_server` and
`sdk_server_state.data_opt_setting`, whose keys include `enable_scan_data`,
`enable_measure_block_data`, and the three ports. Published fast settings are
also under `data_opt_setting`; some firmware variants omit them.

The configuration service remains available when SDK Server is OFF. Applying
SDK settings destroys/recreates its native listener manager, so callers must
read first and skip an already-satisfied enable request. The enable helper requires
both the server and scan-source output enabled, preserves measurement output and
ports, and validates result/readback before the application opens SDK channels.
The measurement-output setter uses the same command: it forces
`sdk_scan_data_enable=true`, sets `sdk_measure_data_enable` to the requested
Boolean, and preserves the server enabled state and ports. Both helpers preserve
the published fast pair; when absent, a necessary write explicitly uses false/0.
The setter also skips matching output flags and verifies result plus readback.
Neither sends SaveJob. Saved-project startup and automatic acquisition are
separate features.

Reference transport specifications:
[ZMTP 3.0](https://rfc.zeromq.org/spec/23/) and
[ZMTP 3.1](https://rfc.zeromq.org/spec/37/).
The implementation advertises version 3.0 for the observed subscription behavior.
