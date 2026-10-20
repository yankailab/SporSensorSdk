# Validation and limitations

Date: 2026-10-20. Sensor: L2350L, serial 10000845, firmware/protocol 2.6.0.2,
SDK service build 42015, address 192.168.80.8.

## Real sensor checks

The independent C++ client, compiled for Windows, performed these checks:

| Feature | Result |
|---|---|
| Start/stop and profile reception | Passed |
| Continuous capture | 3,023 profiles in 30 seconds, 4,286 samples/profile, no observed frame-ID gaps or resets |
| Full X/Z decoding | All sample slots retained; finite points and invalid sentinel samples decoded |
| Laser emission state | Native triggered state acknowledged |
| Complete configuration snapshot | Read successfully with SLK closed |
| Laser power | 80 → 79 → 80; operation result and fresh readback checked |
| Laser timing | Strobe → Normally → Strobe; result and fresh readback checked |
| Trigger mode | Continuous → Software → Continuous; result and fresh readback checked |
| Frame rate | 100 → 101 → 100 Hz; result and fresh readback checked |
| Median X filter | Disabled → enabled → disabled, original amount retained; result and fresh readback checked |
| SDK auto-enable | Server OFF + scan output OFF → both ON, using only the independent configuration connection |
| Already-ready SDK | No enable command sent; an existing native connection remained usable across repeated ensure calls |
| Mixed profile/measurement output | Profiles received with measurement output preserved as enabled |
| Disable measurement publication | Measurement ON → OFF; SDK and scan source remained ON; original ports retained |
| Profile-only capture | 530 profiles in five seconds, 4,286 samples each, no frame-ID gaps or resets |
| Raw packet verification after disabling measurements | 167 profiles, zero measurement packets, plus one initialization message |
| Brightness and frame metadata | Frame stamps/calibration fields decoded; Collect intensity OFF → ON; brightness received for every sample; real finite X/Z/intensity associations verified |

Acquisition was stopped for the earlier configuration tests. Those changed
settings were restored to Strobe, power 80, continuous source, requested rate
100 Hz. It reported a maximum rate of 310 Hz at that configuration.
This maximum was not used for a throughput benchmark.

The target yielded only a small number of finite points in the captured scans.
This validates transport and decoding, not measurement coverage, calibration
accuracy, or performance at maximum frame rate. The raw timestamp's unit and
host-clock relationship remain unknown; no end-to-end latency number is claimed.

After restoring settings, a final five-second run received 519 profiles with
no frame-ID gaps or resets and then stopped acquisition. Its last profile had
4,286 sample slots and no valid Z points. Earlier captures contained finite
points. Optical target placement/exposure/power still needs application-specific
adjustment; preserving a full profile does not make invalid measurements valid.

## SDK auto-enable OFF → ON test

The later explicit SDK bootstrap test began with server ON, scan output ON,
measurement output ON, and ports 10061/10062/10063. Its first helper call sent no
SDK configuration write. Acquisition was then stopped and the native client
disconnected before deliberately setting the server and scan output OFF.

Fresh configuration readback confirmed both flags OFF. TCP connection attempts
to all three SDK ports timed out, while the independent UI service continued
responding. The new helper read that OFF state and issued exactly one enable
command, preserving measurement output and ports. Both the operation result and
fresh readback confirmed server ON and scan output ON before native connections.

A control connection then succeeded. Calling the helper again sent no write,
and the same control connection still answered a getter afterward. A five-second
capture received 523 profiles, 4,286 samples each, with no frame-ID gaps or
resets, despite interleaved measurement-block messages. All Z samples were
invalid in this run; it establishes transport/startup behavior, not optical
measurement quality.

The delivered `profile_stream --auto-enable-sdk --sensor-id 10000845` CLI also
passed a subsequent two-second check: 225 profiles without frame gaps, then
acquisition stopped. The final CLI readback showed server ON, scan source ON,
measurement output ON, and the original three ports. Before/after current-job
snapshots differed only in regenerated runtime GUIDs.

At the end of that test: SDK server and scan-source output enabled; acquisition
stopped. No project-save or reboot was performed. This test verifies application
startup enablement, not retention after a sensor power cycle.

Discovery sometimes timed out with no sensor UDP packets in this Windows test
environment; a subsequent connection succeeded. Explicit serial selection
(`--sensor-id 10000845`) was used for the live configuration tests. The client
reports timeout diagnostics and does not silently treat dispatch as success.

## Measurement output OFF and metadata check

The later measurement-output test first read server ON, scan source ON and
measurement output ON, with the original ports 10061/10062/10063. A baseline
raw capture observed 168 profiles and 32 measurement packets, plus one
initialization message. Packet counts are observations over a short capture,
not a guarantee of one measurement packet per frame.

Acquisition was stopped and native connections closed before calling
`set_measurement_output(false)`. One SDK settings write was sent. Its result
and fresh readback confirmed measurement OFF, scan source ON and server ON;
ports were unchanged. A repeated call sent no write, and the same native
control connection remained usable afterward.

The C++ receiver then decoded 530 profiles in a five-second receive window:
4,286 sample slots each, 2,271,580 total samples, no gaps or resets. All Z
samples were invalid at the current optical setup. Frame IDs ended at 530;
raw timestamps ranged from 609736518 to 874237023 and encoder counts were zero.
These timestamp values are reported without assuming units or clock origin.

The first profile exposed top side, line index 0, ordered/uniform flags,
X resolution 0.102, Z resolution 1/120, X bounds -216.5 to 220.672, Z bounds
-250 to 250, and zero X/Z translation. No line carried brightness:
`has_brightness=false` and the brightness vector was empty.

A separate raw stream capture after the change observed 167 complete profiles,
zero measurement packets and one initialization message, with no frame-ID
gaps. The delivered CLI's repeated `measurement-output off` command performed
no write. Its receiver smoke test decoded another 224 profiles without gaps
and displayed raw timestamp, encoder and brightness-presence counts.

At the end of that test: SDK server ON, scan source ON, measurement output OFF,
acquisition stopped. No SaveJob or reboot was performed.

Decoder audit against the vendor structures found brightness and all frame/
line metadata already supported, so the production decoder needed no changes.
The strengthened tests cover full-width 64-bit frame fields, all eight metadata
doubles and both flags, multiple top/bottom lines, legacy uniform/nonuniform
brightness, raw fast modes 0/1/5/6, sample reversal, and brightness retained at
invalid coordinates. Present all-zero brightness is distinguished from absent
brightness. Brightness was absent during this earlier test; the later test below
enabled collection and verified live brightness.

## Collect intensity and Normally laser mode

Initial readback was Strobe, power 80, continuous trigger at 100 Hz, maximum
reported rate 310 Hz, and Collect intensity OFF. The laser timing setter changed
Strobe to Normally while preserving power and the enable field. A short capture
then had a few valid X/Z samples and no brightness.

The new `set_brightness_enabled(true)` sent the dedicated Collect intensity
command and verified both its result and fresh readback. The first five-second
capture received 522 profiles with 4,286 intensity bytes each, but all intensities
were zero and all coordinates invalid at that target position.

After the user confirmed a steady target, another five-second C++ capture
received 523 profiles, 4,286 samples each, with no frame-ID gaps or resets.
Every one of the 2,241,578 sample slots had a corresponding brightness byte.
There were 16,166 valid X/Z samples across 522 frames; one frame had no valid
coordinates. Valid samples per frame ranged from zero to 71. Brightness ranged
from 0 to 167 overall and 13 to 167 at valid coordinates.
Observed valid X spanned -130.106..137.134 and Z spanned 78.5917..128.5833
in sensor coordinates. These ranges do not establish calibration accuracy.

The saved best profile was frame 323 (raw timestamp 1824124050, encoder 0).
It retained all 4,286 samples, with 71 valid points, X -105.32..110.818,
Z 120.7333..126.625 and brightness 0..37. The majority of sample slots still
had invalid Z, so the capture establishes nonzero intensity and meaningful
points, not dense surface coverage or a controlled Strobe-versus-Normally
performance comparison.

A separate raw capture contained 270 profiles, zero measurement packets and one
initialization message. Its first profile contained seven finite X/Z samples
with nonzero brightness 18,19,19,19,20,22,20. This exact 13,010-byte payload is
included as `tests/data/profile-brightness-v2.6.0.2.bin`; independent raw-byte
inspection supplied the expected coordinate/intensity pairs for its regression.

Before/after current-job comparison found the requested intensity and laser-mode
values changed, plus one camera-parameter availability flag and regenerated
runtime GUIDs. The final CLI confirmed brightness ON, Normally, power 80,
continuous source, requested 100 Hz and reported maximum 310 Hz.
SDK server and scan source remain ON, measurement output remains OFF, and
acquisition is stopped. No SaveJob or reboot was performed.

## Offline and build validation

The later configuration update adds `configure_sensor`, a complete example for
exposure, laser power, sensor area and repeatable filters. The underlying public
setters already existed. This update exercised offline tests and builds only;
it did not change the connected sensor's exposure, power, area or filters.
Thirty CLI checks passed: both help forms and 28 invalid-argument combinations
returned before the network path. These include nonfinite numbers, range errors,
conflicting area options, duplicate options and missing arguments.
The example checks syntax before connecting and preflights filter ranges, then
stops acquisition and applies area, single exposure, power and filters.
Native exposure/area operations report acknowledgments; power/filter operations
verify results and fresh readback. Partial updates can remain after a failure.

Static inspection confirmed that the native exposure command selects single
exposure mode and a one-value exposure list. Its uint32 microsecond argument is
an encoding limit, not a supported sensor range. The saved live snapshot
reported 5..300000 microseconds; applications must use their sensor's current
limits rather than assuming that range across firmware or models.

The tests use synthetic frames, loopback servers, and three small profile
messages captured from this sensor. They do not contact the real sensor.
All seven final Windows test executables passed, with no SDK/test source
compiler warnings.

- Control codec: lengths, MessagePack values, malformed/bounded decoding.
- Control transport: fragmented/coalesced replies, error/timeout behavior,
  command matching, ROI apply/reset wire layout, all ROI fields' invalid
  input handling, device rejection, unsigned exposure encoding and zero rejection.
- JSON: round trips, Unicode, exact integer preservation, bounds, invalid input.
- UI transport: discovery, ZMTP multipart service exchange, reverse result
  without dispatch ACK, result acknowledgment, command validation.
- Settings: preserved model metadata, explicit child indices, range checks,
  returned models, fresh readback, trigger response alias, manual transform order,
  SDK already-ready/no-write, OFF-to-ON and scan-only enable paths, custom-port
  and measurement preservation, fast-mode policy, rejected malformed/stale replies,
  measurement on/off, preserved server state, scan-output repair and repeated no-op.
  Brightness on/off/no-op, direct Boolean wire layout, result-model validation,
  wrong command identity, malformed snapshots and stale readback.
  All eight filter kind/axis combinations exercise independent model GUIDs,
  reported range boundaries, metadata/range preservation and failed readback.
- Profile decoder: legacy/fast layouts, invalid points, malformed limits,
  compressed opt-in, finite and all-invalid real captures, complete metadata and
  brightness association/presence coverage described above.
- Stream transport: handshakes, split frames, metadata, timeouts, malformed
  messages, ZMTP command handling, and captured measurement messages interleaved
  before both returned profiles.

Release builds were checked for Linux ARM64, ARMv7 hard-float, and x86-64 using
Zig's C++ toolchain with a glibc 2.28 target baseline. The same six library sources
and the four principal CLI examples, including `configure_sensor`, were compiled
for each architecture.
Linux binaries were inspected as ELF files; no Ubuntu or Raspberry Pi runtime
was available in this session. Build natively with the supplied CMake project
on your board/PC and run the offline tests there before deployment.

## Reconstructed features without live write validation

Sensor-area apply/reset, manual XYZ transform writes, other filter families and
axes, encoder/external modes, one-shot software trigger acquisition, image/cloud
mode changes, exposure, and maximum-rate selection were not all exercised on the
real device. Their commands are based on vendor code and offline tests.

Nonuniform legacy and fast raw profiles have synthetic/static coverage; the
live stream used legacy uniform profiles. Compressed fast profiles are disabled
by default. Do not interpret successful compilation or mock tests as hardware
validation of every firmware branch.

Automatic alignment/calibration, image streaming, firmware updates, job saving,
and measurement-tool editing are outside the current typed API. Alignment
configuration/status can be read, and manual coordinate transforms can be set.
Settings operations do not send SaveJob; persistence across reboot is unverified.
