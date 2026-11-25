#pragma once

#include "bricks/tet/lvar/result.hpp"
#include "bricks/disnet/flood.hpp"
#include "support/schwi_transport.hpp"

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

} // namespace bricks::tet::test
