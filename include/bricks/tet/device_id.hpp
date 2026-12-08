#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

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

/// The six bytes of `id` in order, the first most significant: a MAC as a setup context holds it.
inline std::array<std::uint8_t, device_id_bytes> id_bytes(DeviceId id) {
    std::array<std::uint8_t, device_id_bytes> out{};

    for (std::size_t byte = 0; byte < device_id_bytes; ++byte)
        out[byte] = static_cast<std::uint8_t>(id >> (8 * (device_id_bytes - 1 - byte)));

    return out;
}

/**
 * @brief A `T` kept in its low `Bytes` bytes with no alignment, for the entries of tables that hold many: an entry of
 * them packs with no padding. Read and written by copying the bytes (`std::memcpy`), so no unaligned load is made.
 */
template <class T, std::size_t Bytes = sizeof(T)> class Packed {
    static_assert(Bytes <= sizeof(T) && std::endian::native == std::endian::little);

  public:
    Packed() = default;

    Packed(T value) {
        std::memcpy(m_bytes.data(), &value, Bytes);
    }

    operator T() const {
        T out{};
        std::memcpy(&out, m_bytes.data(), Bytes);
        return out;
    }

  private:
    std::array<std::uint8_t, Bytes> m_bytes{};
};

/// A device id in its six bytes, as tables keep it (tet/docs/neighborhood-interactions.md#limits).
using PackedId = Packed<DeviceId, device_id_bytes>;

} // namespace bricks::tet
