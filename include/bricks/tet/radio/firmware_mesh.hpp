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
 * @brief The mesh as Tet's firmware runs it, polled once per pass of its loop: each poll reads every frame the radio
 * queue holds, so that frames never wait a pass behind others. The rest is the mesh's defaults. The simulator's
 * firmware-cadence networks use the same (test/support/schwi_mesh.hpp). A gateway's mesh has an alias, the identity of
 * the root on the computer (radio/gateway.hpp); others have none (all zero).
 */
inline disnet::mesh::Mesh::Config firmware_mesh(disnet::mesh::StationId self, std::uint16_t boot,
                                                disnet::mesh::StationId alias = {}) {
    disnet::mesh::Mesh::Config config{.self = self, .alias = alias, .boot = boot, .domain = 0};
    config.input_per_link = firmware_radio_queue.packets;
    return config;
}

} // namespace bricks::tet
