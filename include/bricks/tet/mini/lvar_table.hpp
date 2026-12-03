#pragma once

#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/mini/frames.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>

namespace bricks::tet::mini {

/**
 * @brief What a board knows of a mini game's LVars: their entries, joined values and digest.
 *
 * A counter or KeyedCounter slot keeps one component per writing owner and reads as their sum; a Flag or Max slot
 * keeps only its joined value, under owner 0, as those joins are idempotent. Entries join by maximum, so frames may be
 * lost, repeated or reordered and every board ends with the same table. The digest is the XOR of a hash of every
 * non-zero entry. An entry that is new or larger is news, passed on once. See
 * tet/docs/mini-root-games.md#the-state-carrier-neighborhood-and-lvars-on-one-frame.
 */
class LvarTable {
  public:
    static constexpr std::size_t capacity = 256;
    static constexpr std::size_t max_slots = 256;

    /// One slot of the package's LVars: its field code, its key value (a KeyedCounter's, else 0) and its join.
    struct Slot {
        std::uint32_t code = 0;
        std::uint32_t key = 0;
        bayou::LvarKind kind = bayou::LvarKind::Counter;
        std::uint32_t max = std::numeric_limits<std::uint32_t>::max(); ///< A Max's declared maximum.
    };

    using Entry = StateFrame::Component;

    /// Learned: new or larger, so news. Known: nothing new. Refused: the table is full. Invalid: not a slot's entry.
    enum class Join : std::uint8_t { Learned, Known, Refused, Invalid };

    /**
     * @param slots The package's LVar slots, in their wire order.
     * @throws std::invalid_argument If there are more than `max_slots`.
     */
    explicit LvarTable(std::span<const Slot> slots) {
        if (slots.size() > max_slots)
            throw std::invalid_argument("too many LVar slots");

        std::copy(slots.begin(), slots.end(), m_slots.begin());
        m_slot_count = slots.size();
    }

    /// Joins one entry by maximum.
    Join join(Entry entry) {
        if (!valid(entry))
            return Join::Invalid;

        if (entry.value == 0)
            return Join::Known;

        if (auto* known = stored(entry.owner, entry.slot)) {
            if (entry.value <= known->entry.value)
                return Join::Known;

            m_digest ^= hash(known->entry);
            known->entry.value = entry.value;
            m_digest ^= hash(known->entry);
            mark(*known);
            return Join::Learned;
        }

        if (m_size == capacity) {
            ++m_refused;
            return Join::Refused;
        }

        m_entries[m_size] = {.entry = entry};
        m_digest ^= hash(entry);
        mark(m_entries[m_size++]);
        return Join::Learned;
    }

    /// The joined value of `slot`: the sum of its components (saturating) or its joined value.
    std::uint32_t value(std::uint8_t slot) const {
        std::uint64_t sum = 0;

        for (std::size_t i = 0; i < m_size; ++i) {
            if (m_entries[i].entry.slot == slot)
                sum += m_entries[i].entry.value;
        }

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

    /// The slot of LVar `code` at key value `key`, if the package has it.
    std::optional<std::uint8_t> slot_of(std::uint32_t code, std::uint32_t key) const {
        for (std::size_t i = 0; i < m_slot_count; ++i) {
            if (m_slots[i].code == code && m_slots[i].key == key)
                return static_cast<std::uint8_t>(i);
        }

        return std::nullopt;
    }

    const Slot& slot(std::uint8_t index) const {
        return m_slots.at(index);
    }

    std::size_t slot_count() const {
        return m_slot_count;
    }

    std::uint32_t digest() const {
        return m_digest;
    }

    /// Non-zero entries held.
    std::size_t size() const {
        return m_size;
    }

    Entry entry(std::size_t index) const {
        return m_entries.at(index).entry;
    }

    /// Entries refused because the table was full.
    std::size_t refused() const {
        return m_refused;
    }

    bool has_news() const {
        return m_news > 0;
    }

    /// The oldest entry not yet passed on.
    std::optional<Entry> news() const {
        for (std::size_t i = 0; i < m_size && m_news; ++i) {
            if (m_entries[i].news)
                return m_entries[i].entry;
        }

        return std::nullopt;
    }

    /// `entry` went out in a frame: it is no longer news, unless it has grown since.
    void passed_on(const Entry& entry) {
        auto* known = stored(entry.owner, entry.slot);

        if (!known || !known->news || known->entry.value != entry.value)
            return;

        known->news = false;
        --m_news;
    }

    /// Forgets every entry, for a new run.
    void clear() {
        m_size = 0;
        m_news = 0;
        m_digest = 0;
        m_refused = 0;
    }

    /// The digest's hash of one entry: FNV-1a over owner, slot and value, little endian.
    static std::uint32_t hash(const Entry& entry) {
        std::uint32_t out = 0x811c9dc5u;
        const auto mix = [&](std::uint32_t word, unsigned bytes) {
            for (unsigned i = 0; i < bytes; ++i) {
                out ^= (word >> (8 * i)) & 0xffu;
                out *= 0x01000193u;
            }
        };

        mix(entry.owner, 4);
        mix(entry.slot, 1);
        mix(entry.value, 4);
        return out;
    }

  private:
    struct Stored {
        Entry entry{};
        bool news = false;
    };

    std::array<Slot, max_slots> m_slots{};
    std::size_t m_slot_count = 0;
    std::array<Stored, capacity> m_entries{};
    std::size_t m_size = 0;
    std::size_t m_news = 0;
    std::uint32_t m_digest = 0;
    std::size_t m_refused = 0;

    /// A counter's entry names its writer; a Flag's or Max's names none, and stays within its range.
    bool valid(const Entry& entry) const {
        if (entry.slot >= m_slot_count || entry.owner > max_owner)
            return false;

        const auto& slot = m_slots[entry.slot];

        switch (slot.kind) {
        case bayou::LvarKind::Flag:
            return entry.owner == 0 && entry.value <= 1;
        case bayou::LvarKind::Max:
            return entry.owner == 0 && entry.value <= slot.max;
        case bayou::LvarKind::Counter:
        case bayou::LvarKind::Keyed:
            return entry.owner != 0;
        }

        return false;
    }

    Stored* stored(std::uint32_t owner, std::uint8_t slot) {
        for (std::size_t i = 0; i < m_size; ++i) {
            if (m_entries[i].entry.owner == owner && m_entries[i].entry.slot == slot)
                return &m_entries[i];
        }

        return nullptr;
    }

    void mark(Stored& stored) {
        if (!stored.news)
            ++m_news;

        stored.news = true;
    }
};

} // namespace bricks::tet::mini
