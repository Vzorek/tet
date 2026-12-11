#pragma once

#include "bricks/tet/device_id.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace bricks::tet::partial {

/**
 * @brief A full root's latest encounters, for the organizer's map (docs/admin-internals.md): the `onEnter` and `onLeave`
 * events and card visits among the records it admitted, newest last, at most `capacity`.
 *
 * `RootViews::admit` adds one for each `E` record of an encounter event (its device, and the neighbor its first value
 * names) and each `V` record (the card, visiting its host). Each is numbered from 1 in admission order, which a boot that
 * replays the archive repeats, so the numbers survive a root restart. Older ones are overwritten: a reader that fell
 * more than `capacity` behind sees the gap by the numbers. RAM only, read-only for the console.
 */
class EncounterLog {
  public:
    static constexpr std::size_t capacity = 64;

    enum class Kind : std::uint8_t { Enter, Leave, Visit };

    struct Entry {
        std::uint32_t number = 0;
        DeviceId device = 0;   ///< Whose event: the device that met, or the card that visited.
        DeviceId neighbor = 0; ///< Whom it met: the neighbor, or the card's host.
        Kind kind = Kind::Enter;
        std::uint32_t made = 0; ///< The session clock its record holds; 0 for a visit, whose record holds none.

        bool operator==(const Entry&) const = default;
    };

    void add(DeviceId device, DeviceId neighbor, Kind kind, std::uint32_t made) {
        ++m_count;
        m_entries[(m_count - 1) % capacity] =
            Entry{.number = m_count, .device = device, .neighbor = neighbor, .kind = kind, .made = made};
    }

    /// The number of the newest entry, 0 for none.
    std::uint32_t newest() const {
        return m_count;
    }

    /// The number of the oldest entry still kept, 0 for none.
    std::uint32_t oldest() const {
        return m_count == 0 ? 0 : m_count > capacity ? m_count - static_cast<std::uint32_t>(capacity) + 1 : 1;
    }

    /// Entry `number`, which must lie within `oldest()` through `newest()`.
    const Entry& at(std::uint32_t number) const {
        return m_entries[(number - 1) % capacity];
    }

  private:
    std::array<Entry, capacity> m_entries{};
    std::uint32_t m_count = 0;
};

} // namespace bricks::tet::partial
