// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cross_espnow {
using Bytes = std::vector<std::uint8_t>;
using Mac = std::array<std::uint8_t, 6>;
inline constexpr Mac broadcast{255,255,255,255,255,255};
inline constexpr std::size_t max_v1 = 250, max_v2 = 1470;

Mac parse_mac(const std::string& text);
std::string format_mac(const Mac& mac);
struct Packet {
    Mac source{}, destination{};
    Bytes payload;
    unsigned version = 0; // 0 means firmware does not expose on-air version
};

// Encode/decode unencrypted IEEE 802.11 ESP-NOW Action frames.
// No radiotap or FCS in encode(); decode() expects FCS already stripped.
Bytes encode(const Mac& source, const Mac& destination, const Bytes& payload,
             unsigned version, std::uint16_t sequence,
             const std::array<std::uint8_t,4>& random);
std::optional<Packet> decode(const std::uint8_t* data, std::size_t size);
std::optional<Packet> decode_radiotap(const std::uint8_t* data, std::size_t size);
inline std::optional<Packet> decode(const Bytes& data) {
    return decode(data.data(), data.size());
}

class Radio {
public:
    virtual ~Radio() = default;
    virtual Mac local_mac() const = 0;
    virtual std::size_t max_payload() const = 0;
    // Success means backend accepted the packet, NOT remote delivery.
    virtual void send(const Mac& destination, const Bytes& payload) = 0;
    // Returns nullopt on timeout. Throws std::runtime_error on I/O failure.
    virtual std::optional<Packet> receive(std::chrono::milliseconds timeout) = 0;
};

// Monitor-mode interface on Linux. Channel must be configured externally.
// Throws on other platforms or if the interface is incompatible.
std::unique_ptr<Radio> open_raw(const std::string& interface_name);
// Serial ESP32 adapter on Linux (/dev/ttyUSB0) or Windows (COM5).
// Performs a bounded handshake and checks the firmware protocol version.
std::unique_ptr<Radio> open_serial(const std::string& port);
}
