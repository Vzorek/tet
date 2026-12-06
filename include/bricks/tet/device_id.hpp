#pragma once

#include <cstddef>
#include <cstdint>

namespace bricks::tet {

/**
 * A device's 6-byte id (tet/docs/neighborhood-interactions.md#the-6-byte-id): a resident's MAC, a card's six UID serial
 * bytes. Held as the 48-bit number its bytes spell, the first byte most significant, as a setup holds a MAC; sent as
 * those six bytes in order. 0 is no device.
 */
using DeviceId = std::uint64_t;

inline constexpr std::size_t device_id_bytes = 6;
inline constexpr DeviceId max_device_id = 0xffff'ffff'ffff;
/// The writer of the environment's start values in a root's LVar table: the broadcast MAC, which no device has.
inline constexpr DeviceId environment_id = max_device_id;

} // namespace bricks::tet
