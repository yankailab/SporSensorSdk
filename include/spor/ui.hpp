#pragma once

#include "spor/control.hpp"
#include <chrono>
#include <memory>
#include <string>

namespace spor {

struct UiOptions {
    std::string address;
    // Empty selects the interface used by the OS route to the sensor.
    std::string local_address;
    std::chrono::milliseconds timeout{8000};
    // Serial/topic namespace, e.g. "10000845". Supplying it enables immediate
    // exact-topic queries and is recommended when multicast auto-discovery is
    // unreliable. Empty waits for the namespace in sensor advertisements.
    // Native discovery has no wildcard/all-topics query.
    std::string sensor_id;
};

// Configuration UI transport (separate from the SDK control/profile channels).
// Uses discovered endpoints, bounded JSON and ZMTP; no libzmq dependency.
// The sensor must be able to connect back to two ephemeral TCP ports on this host.
// Advertises the frontend reply service; close SLK before using configuration
// requests, so two frontends do not compete to receive replies.
// Only one invocation at a time; not thread-safe.
class UiClient {
public:
    explicit UiClient(UiOptions);
    ~UiClient();
    UiClient(const UiClient&) = delete;
    UiClient& operator=(const UiClient&) = delete;
    void connect();
    void disconnect() noexcept;
    bool connected() const noexcept;
    // Supply a command object with string guid/name/description, int32 group,
    // and command-specific fields. Native sensor parsing requires these fields.
    // A fresh run_time_guid is assigned. Returns the matching asynchronous
    // command result (PUB or reverse service), not the dispatch acknowledgment.
    // The caller must inspect the result's command-specific error fields.
    wire::Value invoke(wire::Value command);
    const std::string& local_address() const noexcept;
    const std::string& frontend_topic() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace spor
