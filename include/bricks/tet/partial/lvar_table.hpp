#pragma once

#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/partial/frames.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief What a resident knows of the LVars of a game with a partial root: their entries, joined values and digest.
 *
 * A counter or KeyedCounter slot keeps one component per writing owner and reads as their sum; a Flag or Max slot
 * keeps only its joined value, as those joins are idempotent, and its entry's owner bytes carry the value's one-byte
 * generation instead of an owner: 0 at the run's start, raised only by a pause correction, which may lower the value
 * (tet/docs/state-layout.md#corrections-of-monotonic-fields). Entries join by maximum, a Flag's or Max's by the higher
 * generation first (at most `max_generation`: the root refuses more), so frames may be lost, repeated or reordered and
 * every resident ends with the same table. The digest is the XOR of a hash of every entry
 * held, which a value of 0 is only at a generation above 0. An entry that is new or larger is news, passed on once.
 *
 * The table has no fixed capacity: it holds the entries actually heard, in a `std::deque`, whose
 * fixed-size blocks never move, so a new entry never copies the others. A fixed array of hash buckets chains entries
 * by (owner, slot), and each slot keeps its running sum, so neither a join nor a read scans the table. A failed
 * allocation throws `std::bad_alloc`, which stops the run with `Error::Memory`. See
 * tet/docs/partial-root-games.md#the-state-carrier-neighborhood-and-lvars-on-one-frame.
 */
class LvarTable {
  public:
    /// A slot is one byte on the wire (`StateFrame::Component::slot`): the package's LVar slots, not the entries.
    static constexpr std::size_t max_slots = 256;
    static constexpr std::size_t buckets = 128;
    /// A Flag's or Max's generation never passes it, so it never wraps.
    static constexpr std::uint8_t max_generation = 127;

    /// One slot of the package's LVars: its field code, its key value (a KeyedCounter's, else 0) and its join.
    struct Slot {
        std::uint32_t code = 0;
        std::uint32_t key = 0;
        bayou::LvarKind kind = bayou::LvarKind::Counter;
        std::uint32_t max = std::numeric_limits<std::uint32_t>::max(); ///< A Max's declared maximum.
    };

    using Entry = StateFrame::Component;

    /// Learned: new or larger, so news. Known: nothing new. Invalid: not a slot's entry.
    enum class Join : std::uint8_t { Learned, Known, Invalid };

    /**
     * @param slots The package's LVar slots, in their wire order.
     * @throws std::invalid_argument If there are more than `max_slots`.
     */
    explicit LvarTable(std::span<const Slot> slots) {
        if (slots.size() > max_slots)
            throw std::invalid_argument("too many LVar slots");

        std::copy(slots.begin(), slots.end(), m_slots.begin());
        std::transform(slots.begin(), slots.end(), m_widths.begin(), [](const Slot& slot) { return width(slot); });
        m_slot_count = slots.size();
        m_sums.assign(m_slot_count, 0);
        m_heads.fill(0);
    }

    /**
     * Joins one entry by maximum, a Flag's or Max's by its newer generation first.
     * @throws std::bad_alloc If a new entry finds no memory; the table is unchanged.
     */
    Join join(Entry entry) {
        if (!valid(entry))
            return Join::Invalid;

        // Absent is 0, at generation 0.
        if (entry.value == 0 && (!shared(entry.slot) || entry.owner == 0))
            return Join::Known;

        if (const auto at = find(key(entry), entry.slot)) {
            auto* known = &m_entries[*at];

            if (!supersedes(entry, known->entry))
                return Join::Known;

            m_digest ^= hash(known->entry);
            m_sums[entry.slot] = m_sums[entry.slot] - known->entry.value + entry.value;
            known->entry = entry;
            m_digest ^= hash(known->entry);
            mark(*at);
            return Join::Learned;
        }

        auto& head = m_heads[bucket(key(entry), entry.slot)];
        m_entries.push_back({.entry = entry, .next = head});
        head = static_cast<std::uint32_t>(m_entries.size());
        m_digest ^= hash(entry);
        m_sums[entry.slot] += entry.value;
        mark(m_entries.size() - 1);
        return Join::Learned;
    }

    /// The joined value of `slot`: the sum of its components (saturating) or its joined value.
    std::uint32_t value(std::uint8_t slot) const {
        const auto sum = slot < m_slot_count ? m_sums[slot] : 0;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

    /// The generation of a Flag's or Max's `slot`: how many times a pause correction set it in the run.
    std::uint8_t generation(std::uint8_t slot) const {
        const auto at = slot < m_slot_count && shared(slot) ? find(0, slot) : std::nullopt;
        return at ? static_cast<std::uint8_t>(m_entries[*at].entry.owner) : 0;
    }

    /// Whether `slot` joins one value under no owner, a Flag or a Max, whose entry carries its generation.
    bool shared(std::uint8_t slot) const {
        return m_slots[slot].kind == bayou::LvarKind::Flag || m_slots[slot].kind == bayou::LvarKind::Max;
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

    /// The width of a slot's components in a `0xc0` frame: a Flag one byte, a Max its range's, a counter's u32.
    static std::uint8_t width(const Slot& slot) {
        switch (slot.kind) {
        case bayou::LvarKind::Flag:
            return 1;
        case bayou::LvarKind::Max:
            return bayou::value_width(slot.max);
        case bayou::LvarKind::Counter:
        case bayou::LvarKind::Keyed:
            break;
        }

        return 4;
    }

    /// Each slot's width, by slot: what a `StateFrame` writes and reads its components at.
    std::span<const std::uint8_t> widths() const {
        return std::span(m_widths).first(m_slot_count);
    }

    std::uint32_t digest() const {
        return m_digest;
    }

    /// Entries held: non-zero ones, and a corrected Flag or Max also at 0.
    std::size_t size() const {
        return m_entries.size();
    }

    Entry entry(std::size_t index) const {
        return m_entries.at(index).entry;
    }

    bool has_news() const {
        return m_news > 0;
    }

    /// The oldest entry not yet passed on.
    std::optional<Entry> news() const {
        for (auto i = m_first_news; i < m_entries.size() && m_news; ++i) {
            if (m_entries[i].news) {
                m_first_news = i;
                return m_entries[i].entry;
            }
        }

        return std::nullopt;
    }

    /// `entry` went out in a frame: it is no longer news, unless it has grown since.
    void passed_on(const Entry& entry) {
        const auto at = entry.slot < m_slot_count ? find(key(entry), entry.slot) : std::nullopt;
        auto* known = at ? &m_entries[*at] : nullptr;

        if (!known || !known->news || known->entry != entry)
            return;

        known->news = false;
        --m_news;
    }

    /// Forgets every entry, for a new run.
    void clear() {
        m_entries.clear();
        m_heads.fill(0);
        m_sums.assign(m_slot_count, 0);
        m_news = 0;
        m_first_news = 0;
        m_digest = 0;
    }

    /// The digest's hash of one entry: FNV-1a over the writer's 6-byte id, slot and value, little endian.
    static std::uint32_t hash(const Entry& entry) {
        std::uint32_t out = 0x811c9dc5u;
        const auto mix = [&](std::uint64_t word, unsigned bytes) {
            for (unsigned i = 0; i < bytes; ++i) {
                out ^= (word >> (8 * i)) & 0xffu;
                out *= 0x01000193u;
            }
        };

        mix(entry.owner, device_id_bytes);
        mix(entry.slot, 1);
        mix(entry.value, 4);
        return out;
    }

  private:
    struct Stored {
        Entry entry{};
        std::uint32_t next = 0; ///< The next entry in its bucket, plus one; 0 ends the chain.
        bool news = false;
    };

    std::array<Slot, max_slots> m_slots{};
    std::array<std::uint8_t, max_slots> m_widths{};
    std::size_t m_slot_count = 0;
    std::deque<Stored> m_entries;
    std::array<std::uint32_t, buckets> m_heads{}; ///< Each bucket's newest entry, plus one; 0 if empty.
    std::vector<std::uint64_t> m_sums;            ///< Per slot, the sum of its entries.
    std::size_t m_news = 0;
    mutable std::size_t m_first_news = 0; ///< No entry before it is news.
    std::uint32_t m_digest = 0;

    /// Where an entry is kept: under its writer, or a Flag's or Max's under no owner.
    std::uint64_t key(const Entry& entry) const {
        return shared(entry.slot) ? 0 : entry.owner;
    }

    /// Whether `entry` replaces `known`, the entry kept for its slot and owner.
    bool supersedes(const Entry& entry, const Entry& known) const {
        return shared(entry.slot) && entry.owner != known.owner ? entry.owner > known.owner : entry.value > known.value;
    }

    /// A counter's entry names its writer; a Flag's or Max's carries a generation, and stays within its range.
    bool valid(const Entry& entry) const {
        if (entry.slot >= m_slot_count || entry.owner > max_device_id)
            return false;

        const auto& slot = m_slots[entry.slot];

        switch (slot.kind) {
        case bayou::LvarKind::Flag:
            return entry.owner <= max_generation && entry.value <= 1;
        case bayou::LvarKind::Max:
            return entry.owner <= max_generation && entry.value <= slot.max;
        case bayou::LvarKind::Counter:
        case bayou::LvarKind::Keyed:
            return entry.owner != 0;
        }

        return false;
    }

    static std::size_t bucket(DeviceId owner, std::uint8_t slot) {
        const auto folded = static_cast<std::uint32_t>(owner ^ owner >> 32);
        return ((folded * 0x9e3779b1u) ^ (slot * 0x85ebca77u)) >> 25;
    }

    /// The index of the entry kept under `owner` (`key`) in `slot`, through its bucket's chain.
    std::optional<std::size_t> find(DeviceId owner, std::uint8_t slot) const {
        for (auto at = m_heads[bucket(owner, slot)]; at; at = m_entries[at - 1].next) {
            const auto& entry = m_entries[at - 1].entry;

            if (key(entry) == owner && entry.slot == slot)
                return at - 1;
        }

        return std::nullopt;
    }

    void mark(std::size_t index) {
        auto& stored = m_entries[index];

        if (!stored.news)
            ++m_news;

        stored.news = true;
        m_first_news = std::min(m_first_news, index);
    }
};

} // namespace bricks::tet::partial
