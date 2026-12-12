#pragma once

#include "bricks/disnet/link.hpp"
#include "bricks/disnet/mesh.hpp"

#include <cstdint>

namespace bricks::tet {

/// The firmware's main loop runs at most this often: radio, console and `Node::tick` each pass.
inline constexpr std::uint64_t firmware_loop_ms = 20;

/// Frames heard between two passes of the firmware's loop, up to 1470 bytes each: 48 small ones or 5 of the largest.
inline constexpr disnet::mesh::PacketQueue::Config firmware_radio_queue{.bytes = 8192, .packets = 48};

/**
 * @brief The mesh as Tet's firmware runs it, polled once per pass of its loop: the mesh's defaults. The simulator's
 * firmware-cadence networks use the same (test/support/schwi_mesh.hpp).
 */
inline disnet::mesh::Mesh::Config firmware_mesh(disnet::mesh::StationId self, std::uint16_t boot) {
    return {.self = self, .boot = boot, .domain = 0};
}

} // namespace bricks::tet
