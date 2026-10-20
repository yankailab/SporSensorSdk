#include "spor/control.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <utility>

#include "spor/detail/tcp.hpp"

namespace spor {
namespace {
constexpr std::size_t codec_limit = 4 * 1024 * 1024;
constexpr std::size_t node_limit = 65536;
constexpr unsigned depth_limit = 32;

void append_be(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned n) {
    for (unsigned i = n; i != 0; --i)
        out.push_back(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
}
std::uint32_t read_be32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}
void pack_uint(std::vector<std::uint8_t>& out, std::uint64_t n) {
    if (n <= 127) out.push_back(static_cast<std::uint8_t>(n));
    else if (n <= 255) { out.push_back(0xcc); append_be(out, n, 1); }
    else if (n <= 65535) { out.push_back(0xcd); append_be(out, n, 2); }
    else if (n <= UINT32_MAX) { out.push_back(0xce); append_be(out, n, 4); }
    else { out.push_back(0xcf); append_be(out, n, 8); }
}
void pack_size(std::vector<std::uint8_t>& out, std::size_t n,
               unsigned fixed, unsigned max_fixed, unsigned tag16, unsigned tag32) {
    if (n > codec_limit) throw std::length_error("MessagePack container too large");
    if (n <= max_fixed) out.push_back(static_cast<std::uint8_t>(fixed | n));
    else if (n <= 65535) { out.push_back(static_cast<std::uint8_t>(tag16)); append_be(out, n, 2); }
    else { out.push_back(static_cast<std::uint8_t>(tag32)); append_be(out, n, 4); }
}
void pack(std::vector<std::uint8_t>& out, const wire::Value& v, unsigned depth, std::size_t& nodes) {
    if (depth > depth_limit || ++nodes > node_limit) throw std::length_error("MessagePack complexity limit");
    using T = wire::Value::Type;
    switch (v.type) {
    case T::Nil: out.push_back(0xc0); break;
    case T::Boolean: out.push_back(v.boolean ? 0xc3 : 0xc2); break;
    case T::Unsigned: pack_uint(out, v.unsigned_value); break;
    case T::Signed: {
        const auto n = v.signed_value;
        if (n >= 0) pack_uint(out, static_cast<std::uint64_t>(n));
        else if (n >= -32) out.push_back(static_cast<std::uint8_t>(n));
        else if (n >= -128) { out.push_back(0xd0); append_be(out, static_cast<std::uint64_t>(n), 1); }
        else if (n >= -32768) { out.push_back(0xd1); append_be(out, static_cast<std::uint64_t>(n), 2); }
        else if (n >= INT32_MIN) { out.push_back(0xd2); append_be(out, static_cast<std::uint64_t>(n), 4); }
        else { out.push_back(0xd3); append_be(out, static_cast<std::uint64_t>(n), 8); }
        break;
    }
    case T::Float32: {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559, "IEEE754 float required");
        const float f = static_cast<float>(v.real);
        std::uint32_t bits; std::memcpy(&bits, &f, sizeof(bits));
        out.push_back(0xca); append_be(out, bits, 4); break;
    }
    case T::Float64: {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559, "IEEE754 double required");
        std::uint64_t bits; std::memcpy(&bits, &v.real, sizeof(bits));
        out.push_back(0xcb); append_be(out, bits, 8); break;
    }
    case T::String:
        if (v.string.size() > codec_limit) throw std::length_error("MessagePack string too large");
        if (v.string.size() <= 31) out.push_back(static_cast<std::uint8_t>(0xa0 | v.string.size()));
        else if (v.string.size() <= 255) { out.push_back(0xd9); append_be(out, v.string.size(), 1); }
        else if (v.string.size() <= 65535) { out.push_back(0xda); append_be(out, v.string.size(), 2); }
        else { out.push_back(0xdb); append_be(out, v.string.size(), 4); }
        out.insert(out.end(), v.string.begin(), v.string.end()); break;
    case T::Array:
        pack_size(out, v.array.size(), 0x90, 15, 0xdc, 0xdd);
        for (const auto& item : v.array) pack(out, item, depth + 1, nodes);
        break;
    case T::Map:
        pack_size(out, v.map.size(), 0x80, 15, 0xde, 0xdf);
        for (const auto& item : v.map) {
            pack(out, wire::Value::string_value(item.first), depth + 1, nodes);
            pack(out, item.second, depth + 1, nodes);
        }
        break;
    }
    if (out.size() > codec_limit) throw std::length_error("MessagePack payload too large");
}

class Unpacker {
public:
    explicit Unpacker(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {
        if (bytes.size() > codec_limit) throw std::length_error("MessagePack payload too large");
    }
    bool done() const { return pos_ == bytes_.size(); }
    wire::Value one(unsigned depth = 0) {
        if (depth > depth_limit || ++nodes_ > node_limit) throw std::runtime_error("MessagePack complexity limit");
        const auto tag = static_cast<std::uint8_t>(number(1));
        if (tag <= 0x7f) return wire::Value::uint_value(tag);
        if (tag >= 0xe0) return wire::Value::int_value(static_cast<int>(tag) - 256);
        if ((tag & 0xe0) == 0xa0) return string(tag & 0x1f);
        if ((tag & 0xf0) == 0x90) return array(tag & 0x0f, depth);
        if ((tag & 0xf0) == 0x80) return map(tag & 0x0f, depth);
        switch (tag) {
        case 0xc0: return {};
        case 0xc2: return wire::Value::boolean_value(false);
        case 0xc3: return wire::Value::boolean_value(true);
        case 0xcc: return wire::Value::uint_value(number(1));
        case 0xcd: return wire::Value::uint_value(number(2));
        case 0xce: return wire::Value::uint_value(number(4));
        case 0xcf: return wire::Value::uint_value(number(8));
        case 0xd0: return signed_number(1);
        case 0xd1: return signed_number(2);
        case 0xd2: return signed_number(4);
        case 0xd3: return signed_number(8);
        case 0xca: {
            auto bits = static_cast<std::uint32_t>(number(4)); float f;
            std::memcpy(&f, &bits, sizeof(f)); return wire::Value::float_value(f);
        }
        case 0xcb: {
            const auto bits = number(8); double d;
            std::memcpy(&d, &bits, sizeof(d)); return wire::Value::double_value(d);
        }
        case 0xd9: return string(number(1));
        case 0xda: return string(number(2));
        case 0xdb: return string(number(4));
        case 0xdc: return array(number(2), depth);
        case 0xdd: return array(number(4), depth);
        case 0xde: return map(number(2), depth);
        case 0xdf: return map(number(4), depth);
        default: throw std::runtime_error("Unsupported MessagePack type in control notification");
        }
    }
private:
    std::uint64_t number(unsigned n) {
        if (n > bytes_.size() - pos_) throw std::runtime_error("Truncated MessagePack value");
        std::uint64_t result = 0;
        for (unsigned i = 0; i < n; ++i) result = (result << 8) | bytes_[pos_++];
        return result;
    }
    wire::Value signed_number(unsigned n) {
        const auto bits = number(n);
        const auto sign = std::uint64_t(1) << (n * 8 - 1);
        std::int64_t result;
        if (bits & sign) {
            const std::uint64_t mask = n == 8 ? UINT64_MAX : ((std::uint64_t(1) << (n * 8)) - 1);
            result = -1 - static_cast<std::int64_t>((~bits) & mask);
        } else result = static_cast<std::int64_t>(bits);
        return wire::Value::int_value(result);
    }
    wire::Value string(std::uint64_t n) {
        if (n > bytes_.size() - pos_) throw std::runtime_error("Truncated MessagePack string");
        std::string result(reinterpret_cast<const char*>(bytes_.data() + pos_), static_cast<std::size_t>(n));
        pos_ += static_cast<std::size_t>(n);
        return wire::Value::string_value(std::move(result));
    }
    wire::Value array(std::uint64_t n, unsigned depth) {
        if (n > node_limit || n > bytes_.size() - pos_) throw std::runtime_error("Invalid MessagePack array length");
        std::vector<wire::Value> result;
        result.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t i = 0; i < n; ++i) result.push_back(one(depth + 1));
        return wire::Value::array_value(std::move(result));
    }
    wire::Value map(std::uint64_t n, unsigned depth) {
        if (n > node_limit / 2 || n > (bytes_.size() - pos_) / 2) throw std::runtime_error("Invalid MessagePack map length");
        std::map<std::string, wire::Value> result;
        for (std::uint64_t i = 0; i < n; ++i) {
            auto key = one(depth + 1);
            if (key.type != wire::Value::Type::String) throw std::runtime_error("MessagePack map key is not a string");
            auto val = one(depth + 1);
            if (!result.emplace(std::move(key.string), std::move(val)).second)
                throw std::runtime_error("Duplicate MessagePack map key");
        }
        return wire::Value::map_value(std::move(result));
    }
    const std::vector<std::uint8_t>& bytes_;
    std::size_t pos_ = 0, nodes_ = 0;
};

using Clock = detail::Clock;
using Socket = detail::TcpSocket;
} // namespace

namespace wire {
Value Value::boolean_value(bool x) { Value v; v.type = Type::Boolean; v.boolean = x; return v; }
Value Value::uint_value(std::uint64_t x) { Value v; v.type = Type::Unsigned; v.unsigned_value = x; return v; }
Value Value::int_value(std::int64_t x) { Value v; v.type = Type::Signed; v.signed_value = x; return v; }
Value Value::float_value(float x) { Value v; v.type = Type::Float32; v.real = x; return v; }
Value Value::double_value(double x) { Value v; v.type = Type::Float64; v.real = x; return v; }
Value Value::string_value(std::string x) { Value v; v.type = Type::String; v.string = std::move(x); return v; }
Value Value::array_value(std::vector<Value> x) { Value v; v.type = Type::Array; v.array = std::move(x); return v; }
Value Value::map_value(std::map<std::string, Value> x) { Value v; v.type = Type::Map; v.map = std::move(x); return v; }
std::vector<std::uint8_t> encode(const std::vector<Value>& objects) {
    std::vector<std::uint8_t> result; std::size_t nodes = 0;
    for (const auto& v : objects) pack(result, v, 0, nodes);
    return result;
}
std::vector<Value> decode(const std::vector<std::uint8_t>& bytes) {
    Unpacker parser(bytes); std::vector<Value> result;
    while (!parser.done()) result.push_back(parser.one());
    return result;
}
std::vector<std::uint8_t> frame(const std::vector<std::uint8_t>& data) {
    if (data.size() > codec_limit) throw std::length_error("Invalid control payload length");
    std::vector<std::uint8_t> result; result.reserve(data.size() + 8);
    append_be(result, data.size() + 4, 4); append_be(result, data.size(), 4);
    result.insert(result.end(), data.begin(), data.end()); return result;
}
FrameDecoder::FrameDecoder(std::size_t limit) : max_payload_(limit) {
    if (limit == 0 || limit > codec_limit) throw std::invalid_argument("Control frame limit must be 1..4194304");
}
std::vector<std::vector<std::uint8_t>> FrameDecoder::push(const std::uint8_t* data, std::size_t size) {
    if (size != 0 && data == nullptr) throw std::invalid_argument("Null frame input");
    std::vector<std::vector<std::uint8_t>> completed;
    while (size != 0) {
        const auto target = expected_ == 0 ? std::size_t(8) : expected_;
        const auto take = std::min(size, target - partial_.size());
        partial_.insert(partial_.end(), data, data + take); data += take; size -= take;
        if (expected_ == 0 && partial_.size() == 8) {
            const std::uint32_t outer = read_be32(partial_.data()), inner = read_be32(partial_.data() + 4);
            if (inner > max_payload_ || outer != std::uint64_t(inner) + 4)
                throw std::runtime_error("Invalid control/notification frame length");
            expected_ = std::size_t(inner) + 8;
        }
        if (expected_ != 0 && partial_.size() == expected_) {
            completed.emplace_back(partial_.begin() + 8, partial_.end());
            partial_.clear(); expected_ = 0;
        }
    }
    return completed;
}
std::size_t FrameDecoder::buffered_bytes() const noexcept { return partial_.size(); }
} // namespace wire

SensorError::SensorError(std::string guid, std::uint16_t code)
    : std::runtime_error("Sensor rejected command " + guid + " (error " + std::to_string(code) + ")"),
      command_guid(std::move(guid)), error_code(code) {}

struct ControlClient::Impl {
    explicit Impl(Options o) : options(std::move(o)), decoder(options.max_notification_bytes) {
        if (options.address.empty() || options.timeout.count() <= 0 || options.timeout > std::chrono::hours(1))
            throw std::invalid_argument("Invalid address/timeout");
        if (options.protocol_version.empty() || options.protocol_version.size() > 64)
            throw std::invalid_argument("Invalid protocol version");
    }
    Options options;
    Socket control, notify;
    wire::FrameDecoder decoder;
    std::deque<std::vector<std::uint8_t>> inbox;
    std::mutex mutex;
    std::atomic<bool> is_connected{false};
    void close() noexcept { control.close(); notify.close(); inbox.clear(); is_connected = false; }
    std::vector<std::uint8_t> next(Clock::time_point deadline) {
        while (inbox.empty()) {
            std::uint8_t bytes[8192];
            auto messages = decoder.push(bytes, notify.read(bytes, sizeof(bytes), deadline));
            for (auto& message : messages) inbox.push_back(std::move(message));
        }
        auto result = std::move(inbox.front()); inbox.pop_front(); return result;
    }
};
ControlClient::ControlClient(Options options) : impl_(new Impl(std::move(options))) {}
ControlClient::~ControlClient() = default;
void ControlClient::connect() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->close();
    impl_->decoder = wire::FrameDecoder(impl_->options.max_notification_bytes);
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        impl_->notify.open(impl_->options.address, impl_->options.notification_port, deadline);
        impl_->control.open(impl_->options.address, impl_->options.control_port, deadline);
        impl_->is_connected = true;
    } catch (...) { impl_->close(); throw; }
}
void ControlClient::disconnect() noexcept {
    std::lock_guard<std::mutex> lock(impl_->mutex); impl_->close();
}
bool ControlClient::connected() const noexcept { return impl_->is_connected.load(); }
Reply ControlClient::command(const std::string& guid, const std::vector<wire::Value>& arguments) {
    if (guid.size() != 36) throw std::invalid_argument("Expected a 36-character command GUID");
    std::vector<wire::Value> values{
        wire::Value::string_value(impl_->options.protocol_version), wire::Value::string_value(guid)};
    values.insert(values.end(), arguments.begin(), arguments.end());
    const auto request = wire::frame(wire::encode(values));
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->is_connected) throw std::runtime_error("ControlClient is not connected");
    const auto deadline = Clock::now() + impl_->options.timeout;
    try {
        // Discard already queued broadcasts before issuing a new request.
        impl_->inbox.clear();
        while (!impl_->inbox.empty() || impl_->decoder.buffered_bytes() != 0 || impl_->notify.available())
            (void)impl_->next(deadline);
        impl_->control.write_all(request, deadline);
        for (;;) {
            auto reply_values = wire::decode(impl_->next(deadline));
            if (reply_values.empty()) continue; // Empty serialized notification: vendor no-op.
            using T = wire::Value::Type;
            if (reply_values.size() < 3 || reply_values[0].type != T::String ||
                reply_values[1].type != T::String)
                throw std::runtime_error("Unexpected sensor notification format");
            if (reply_values[1].string != guid) continue;
            const auto& error = reply_values[2];
            std::uint64_t error_code;
            if (error.type == T::Unsigned) error_code = error.unsigned_value;
            else if (error.type == T::Signed && error.signed_value >= 0) error_code = static_cast<std::uint64_t>(error.signed_value);
            else throw std::runtime_error("Invalid sensor error code type");
            if (error_code > 65535) throw std::runtime_error("Invalid sensor error code range");
            Reply result;
            result.protocol_version = std::move(reply_values[0].string);
            result.command_guid = std::move(reply_values[1].string);
            result.error_code = static_cast<std::uint16_t>(error_code);
            result.extra.assign(std::make_move_iterator(reply_values.begin() + 3),
                                std::make_move_iterator(reply_values.end()));
            if (result.error_code != 0) throw SensorError(guid, result.error_code);
            return result;
        }
    } catch (const SensorError&) { throw; }
    catch (...) { impl_->close(); throw; }
}
std::map<std::string, std::string> ControlClient::get_settings(const std::vector<std::string>& names) {
    if (names.empty()) throw std::invalid_argument("At least one setting name required");
    std::vector<wire::Value> args;
    for (const auto& name : names) args.push_back(wire::Value::string_value(name));
    auto reply = command("36003A11-97A7-4FC8-A01A-254BAF774A74", {wire::Value::array_value(std::move(args))});
    if (reply.extra.size() != 1 || reply.extra[0].type != wire::Value::Type::Map)
        throw std::runtime_error("GetSetting did not return a string map");
    std::map<std::string, std::string> result;
    for (const auto& item : reply.extra[0].map) {
        if (item.second.type != wire::Value::Type::String)
            throw std::runtime_error("GetSetting returned a non-string value");
        result.emplace(item.first, item.second.string);
    }
    return result;
}
void ControlClient::start() { command("8D28F952-B56D-41D1-8940-EAFB8973E2A4", {wire::Value::boolean_value(true)}); }
void ControlClient::stop() { command("8D28F952-B56D-41D1-8940-EAFB8973E2A4", {wire::Value::boolean_value(false)}); }
void ControlClient::set_scan_mode(int mode) {
    if (mode < 0 || mode > 2) throw std::invalid_argument("Scan mode must be 0, 1, or 2");
    command("75589271-C2EA-4C55-A3C9-08789A0A1080", {wire::Value::int_value(mode)});
}
void ControlClient::set_scan_rate(float hz) {
    if (!std::isfinite(hz) || hz <= 0) throw std::invalid_argument("Scan rate must be positive and finite");
    command("79E3B2E9-0B22-4579-B875-C64FE8EA5220", {wire::Value::float_value(hz)});
}
void ControlClient::set_exposure_us(std::uint32_t us) {
    if (us == 0) throw std::invalid_argument("Exposure must be greater than zero");
    command("4E7853AD-DCB5-4798-A9AC-418BFFD799DD", {wire::Value::uint_value(us)});
}
void ControlClient::set_laser_state(int state) {
    if (state < 0 || state > 2) throw std::invalid_argument("Laser state must be 0, 1, or 2");
    command("D027EB72-F1CB-482A-9BCE-A99F336F4BAD",
            {wire::Value::uint_value(static_cast<std::uint8_t>(state))});
}
void ControlClient::set_trigger_source(int source) {
    if (source < 0 || source > 3) throw std::invalid_argument("Trigger source must be 0, 1, 2, or 3");
    command("CB1F9CDC-E24D-4953-A4FB-A0D0013BA08D", {wire::Value::int_value(source)});
}
void ControlClient::set_sensor_area(const SensorArea& area) {
    if (!std::isfinite(area.x_range) || !std::isfinite(area.z_range) ||
        !std::isfinite(area.x_start) || !std::isfinite(area.z_start) ||
        area.x_range <= 0 || area.z_range <= 0)
        throw std::invalid_argument("Sensor area needs positive finite ranges and finite starts");
    command("842E7DAB-7427-413A-ABBA-885EB35D40D4", {
        wire::Value::int_value(3),
        wire::Value::array_value({wire::Value::double_value(area.x_range),
            wire::Value::double_value(area.z_range), wire::Value::double_value(area.x_start),
            wire::Value::double_value(area.z_start)})});
}
void ControlClient::reset_sensor_area() {
    command("842E7DAB-7427-413A-ABBA-885EB35D40D4", {
        wire::Value::int_value(4),
        wire::Value::array_value({wire::Value::double_value(0), wire::Value::double_value(0),
                                 wire::Value::double_value(0), wire::Value::double_value(0)})});
}
void ControlClient::set_external_trigger(bool enabled) {
    command("3FA21F0A-594D-410A-A346-CAD53CB514FF", {wire::Value::boolean_value(enabled)});
}
void ControlClient::software_trigger() { command("C69C166B-82DD-41E5-A260-CED99C4394C9"); }
} // namespace spor

