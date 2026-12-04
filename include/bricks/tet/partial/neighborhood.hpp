#pragma once

#include "bricks/tet/bayou/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace bricks::tet::partial {

/**
 * @brief Neighborhood values a resident has heard from other owners in reach, in RAM only.
 *
 * Each owner's latest beacon replaces its earlier one (larger sequence wins; the same sequence only says it is still
 * near). A value expires 20 s after it was last heard. When the slots are full the value heard longest ago makes
 * room. See tet/docs/partial-root-games.md#the-state-carrier-neighborhood-and-lvars-on-one-frame.
 */
class Neighborhood {
  public:
    static constexpr std::size_t capacity = 64;
    static constexpr std::uint64_t expiry_ms = 20'000;

    /// A neighborhood field's value in a beacon, by field code (owner class × 65536 + field).
    struct Value {
        std::uint32_t code = 0;
        std::uint32_t value = 0;
    };

    /// Newer: the beacon replaced what was known. Same: it refreshed it. Older: it was ignored.
    enum class Heard : std::uint8_t { Newer, Same, Older };

    /// Takes `owner`'s beacon with local sequence `sequence`, heard at `now`.
    Heard hear(std::uint32_t owner, std::uint32_t sequence, std::span<const Value> values, std::uint64_t now) {
        const auto known = sequence_of(owner);

        if (known && sequence < *known)
            return Heard::Older;

        if (known && sequence == *known) {
            for (std::size_t i = 0; i < m_size; ++i) {
                if (m_slots[i].owner == owner)
                    m_slots[i].heard_ms = now;
            }

            return Heard::Same;
        }

        forget(owner);

        for (const auto& value : values)
            store({.owner = owner, .sequence = sequence, .code = value.code, .value = value.value, .heard_ms = now});

        return Heard::Newer;
    }

    /**
     * The max or sum (saturating) of field `code` over the owners heard within `expiry_ms` of `now`. With nobody in
     * reach a sum is 0 and a max is `minimum`, the field's declared minimum, as the verifier assumes.
     */
    std::uint32_t aggregate(bayou::Observation kind, std::uint32_t code, std::uint64_t now,
                            std::uint32_t minimum = 0) const {
        const auto max = kind == bayou::Observation::NeighborhoodMax;
        std::uint64_t out = max ? minimum : 0;

        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& slot = m_slots[i];

            if (slot.code != code || now >= slot.heard_ms + expiry_ms)
                continue;

            out = max ? std::max<std::uint64_t>(out, slot.value) : out + slot.value;
        }

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(out, std::numeric_limits<std::uint32_t>::max()));
    }

    /// Values held, expired ones included until they are replaced.
    std::size_t size() const {
        return m_size;
    }

    void clear() {
        m_size = 0;
    }

  private:
    struct Slot {
        std::uint32_t owner = 0;
        std::uint32_t sequence = 0;
        std::uint32_t code = 0;
        std::uint32_t value = 0;
        std::uint64_t heard_ms = 0;
    };

    std::array<Slot, capacity> m_slots{};
    std::size_t m_size = 0;

    std::optional<std::uint32_t> sequence_of(std::uint32_t owner) const {
        for (std::size_t i = 0; i < m_size; ++i) {
            if (m_slots[i].owner == owner)
                return m_slots[i].sequence;
        }

        return std::nullopt;
    }

    void forget(std::uint32_t owner) {
        std::size_t kept = 0;

        for (std::size_t i = 0; i < m_size; ++i) {
            if (m_slots[i].owner != owner)
                m_slots[kept++] = m_slots[i];
        }

        m_size = kept;
    }

    void store(const Slot& slot) {
        if (m_size < capacity) {
            m_slots[m_size++] = slot;
            return;
        }

        auto oldest = std::min_element(m_slots.begin(), m_slots.end(),
                                       [](const Slot& a, const Slot& b) { return a.heard_ms < b.heard_ms; });

        if (oldest->heard_ms <= slot.heard_ms)
            *oldest = slot;
    }
};

} // namespace bricks::tet::partial
