#pragma once

#include "bricks/tet/lvar/result.hpp"
#include "bricks/disnet/flood.hpp"
#include "support/schwi_transport.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace bricks::tet::test {

using namespace std::chrono_literals;
using namespace bricks::tet::lvar;
using bricks::disnet::test::SchwiAddress;
using bricks::disnet::test::SchwiTransport;
using Router = bricks::disnet::Flood<SchwiTransport>;
using Packet = bricks::disnet::TransportPacket<SchwiAddress>;
namespace schwi = bricks::schwi;

inline void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

/**
 * Microseconds a frame of `bytes` tet bytes takes on air as the firmware sends it: ESP-NOW v2 over 802.11b at 1 Mbps
 * with a long preamble (192 µs), a 24-byte MAC header, a 4-byte FCS, ESP-NOW's 8 action bytes (category, OUI, random)
 * and 7 bytes per vendor element of up to 250 bytes, around disnet's 16-byte `EspNow` and 7-byte `Flood` headers. The
 * same model as Schwi's ns-3 radio (schwi/docs/esp-now-wifi-model.md); for measurements, not for scheduling.
 */
inline double air_us(std::size_t bytes) {
    const auto body = bytes + 16 + 7;
    const auto elements = std::max<std::size_t>(1, (body + 249) / 250);
    return 192.0 + 8.0 * static_cast<double>(24 + 4 + 8 + 7 * elements + body);
}

} // namespace bricks::tet::test
