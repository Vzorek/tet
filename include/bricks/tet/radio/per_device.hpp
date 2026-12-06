#pragma once

#include "bricks/tet/device_id.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace bricks::tet {

/**
 * @brief A value per 6-byte device id, kept in blocks that grow as devices first appear and never move.
 *
 * Ids are MACs and card ids, too sparse to index, so entries sit in a `std::deque` (fixed-size blocks)
 * and are found through a fixed array of 128 hash buckets chained through them, as `LvarTable` finds its
 * entries. An entry holds the id, the value and its chain link; memory follows the devices actually heard. A default
 * `T` means "none". A failed allocation throws `std::bad_alloc`, which stops the run with `Error::Memory`. See
 * tet/docs/partial-root-games.md.
 */
template <class T> class PerDevice {
  public:
    /// The value of `id`, or a default `T`.
    T get(DeviceId id) const {
        const auto* entry = find(id);
        return entry ? entry->value : T{};
    }

    /// The value of `id`, adding it if needed. @throws std::bad_alloc If the entry cannot be allocated.
    T& at(DeviceId id) {
        if (auto* entry = find(id))
            return entry->value;

        auto& head = m_heads[bucket(id)];
        m_entries.push_back({.id = id, .value = T{}, .next = head});
        head = static_cast<std::uint32_t>(m_entries.size());
        return m_entries.back().value;
    }

    /// Forgets every device and frees the entries.
    void clear() {
        m_entries.clear();
        m_entries.shrink_to_fit();
        m_heads.fill(0);
    }

    /// Calls `visit(id, value)` for every device whose value is not the default, in the order they first appeared.
    template <class Visit> void each(Visit&& visit) const {
        for (const auto& entry : m_entries) {
            if (entry.value != T{})
                visit(entry.id, entry.value);
        }
    }

  private:
    static constexpr std::size_t buckets = 128;

    struct Entry {
        DeviceId id = 0;
        T value{};
        std::uint32_t next = 0; ///< The next entry in its bucket, plus one; 0 ends the chain.
    };

    std::deque<Entry> m_entries;
    std::array<std::uint32_t, buckets> m_heads{}; ///< Each bucket's newest entry, plus one; 0 if empty.

    static std::size_t bucket(DeviceId id) {
        const auto folded = static_cast<std::uint32_t>(id ^ id >> 32);
        return (folded * 0x9e3779b1u) >> 25;
    }

    const Entry* find(DeviceId id) const {
        for (auto at = m_heads[bucket(id)]; at; at = m_entries[at - 1].next) {
            if (m_entries[at - 1].id == id)
                return &m_entries[at - 1];
        }

        return nullptr;
    }

    Entry* find(DeviceId id) {
        return const_cast<Entry*>(static_cast<const PerDevice&>(*this).find(id));
    }
};

} // namespace bricks::tet
