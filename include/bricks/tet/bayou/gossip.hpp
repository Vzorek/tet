#pragma once

#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/trickle.hpp"

#include <array>

namespace bricks::tet::bayou {

/**
 * @brief Device gossip in a mini-root session: every board learns how far every owner's history has been committed.
 *
 * A traffic class of `HistoryRouter`, sent to neighbours only and passed on by them, so news crosses several hops and
 * walking boards. Each entry is a per-owner pair of monotonic counters merged by maximum, so frames may be lost,
 * repeated or reordered. A Trickle timer keeps agreeing neighbourhoods quiet. Field values travel as publications,
 * not here. See tet/docs/relays.md.
 */
class Gossip final : public HistoryRouter::Traffic {
  public:
    /// What a board knows of one owner's history. Both only grow within a run.
    struct Frontier {
        std::uint32_t committed = 0; ///< Operations the owner has committed.
        std::uint32_t revision = 0;  ///< The owner's publication revision (`Replica::publication_revision`).
        bool operator==(const Frontier&) const = default;
    };

    /// The run to gossip about, and this board's own history in it, if it plays.
    struct Run {
        std::uint32_t epoch;
        std::uint32_t owner = 0;
        const OwnerSession* history = nullptr;
    };

    static constexpr std::uint8_t tag = 0xbb;
    static constexpr std::size_t max_owners = 32;
    /// Tag, epoch and count, then owner, committed and revision as varints of at most five bytes each.
    static constexpr std::size_t header_bytes = 1 + 5 + 1;
    static constexpr std::size_t entry_bytes = 3 * 5;
    static constexpr std::size_t entries_per_frame = 11;
    static_assert(header_bytes + entries_per_frame * entry_bytes <= link_datagram_bytes);

    static constexpr Trickle::Config timing{
        .min_interval_ms = 1000,
        .max_interval_ms = 16'000,
        .lonely_interval_ms = 4000,
        .lonely_after_ms = 30'000,
        .redundancy = 2,
    };

    explicit Gossip(std::function<std::uint64_t()> random) : m_trickle(std::move(random), timing) {}

    void open(Run run) {
        close();
        m_run = run;
        m_open = true;
    }

    void close() {
        m_open = false;
        m_run = {};
        m_known = {};
        m_next = 0;
    }

    /// What this board knows of `owner`'s history, or nothing.
    std::optional<Frontier> frontier(std::uint32_t owner) const {
        if (const auto* known = find(owner))
            return known->frontier;

        return std::nullopt;
    }

    bool receive(std::uint64_t, std::span<const std::uint8_t> bytes, std::uint64_t now) override {
        if (bytes.empty() || bytes[0] != tag)
            return false;

        if (!m_open)
            return true;

        detail::PacketReader reader(bytes.subspan(1));
        std::uint32_t epoch = 0;
        std::uint8_t count = 0;

        if (!reader.number(epoch) || epoch != m_run.epoch || !reader.byte(count) || count > entries_per_frame)
            return true;

        std::array<Known, entries_per_frame> entries{};

        for (std::size_t i = 0; i < count; ++i) {
            auto& entry = entries[i];

            if (!reader.number(entry.owner) || !reader.number(entry.frontier.committed) ||
                !reader.number(entry.frontier.revision) || entry.owner == 0)
                return true;
        }

        if (!reader.done())
            return true;

        bool consistent = true;

        for (std::size_t i = 0; i < count; ++i)
            consistent = merge(entries[i]) && consistent;

        if (consistent)
            m_trickle.consistent(now);
        else
            m_trickle.inconsistent(now);

        return true;
    }

    /// Its own entry first, then the others in turn.
    std::optional<std::size_t> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        if (m_run.history) {
            const auto& replica = m_run.history->replica();

            if (!merge({.owner = m_run.owner,
                        .frontier = {.committed = replica.progress().committed,
                                     .revision = replica.publication_revision()}}))
                m_trickle.reset(now);
        }

        if (!m_trickle.due(now) || !m_known[0].owner)
            return std::nullopt;

        detail::PacketWriter writer(output.first(std::min(output.size(), link_datagram_bytes)));
        const auto known = count();
        const auto own = find(m_run.owner);
        std::uint8_t written = 0;
        bool fits = writer.byte(tag) && writer.number(m_run.epoch) && writer.byte(0);

        if (own) {
            fits = fits && write(writer, *own);
            ++written;
        }

        const auto start = m_next;

        for (std::size_t i = 0; i < known && written < entries_per_frame && fits; ++i) {
            const auto index = (start + i) % known;

            if (&m_known[index] == own)
                continue;

            fits = write(writer, m_known[index]);
            ++written;
            m_next = (index + 1) % known;
        }

        if (!fits)
            return std::nullopt;

        output[1 + varint_bytes(m_run.epoch)] = written;
        return writer.size();
    }

    bool nearby() const override {
        return true;
    }

  private:
    struct Known {
        std::uint32_t owner = 0; ///< Zero for a free slot; slots fill in order.
        Frontier frontier{};
    };

    Trickle m_trickle;
    Run m_run{.epoch = 0};
    bool m_open = false;
    std::array<Known, max_owners> m_known{};
    std::size_t m_next = 0; ///< Entry the next frame starts its turn with.

    const Known* find(std::uint32_t owner) const {
        for (const auto& known : m_known) {
            if (known.owner == owner && owner)
                return &known;
        }

        return nullptr;
    }

    std::size_t count() const {
        std::size_t out = 0;

        while (out < max_owners && m_known[out].owner)
            ++out;

        return out;
    }

    /// Joins an entry into what is known, by maximum. Returns whether both sides already agreed on it: false when
    /// the entry taught this board something or lacks something this board knows. Owners past capacity are ignored.
    bool merge(const Known& entry) {
        auto* known = const_cast<Known*>(find(entry.owner));

        if (!known) {
            const auto free = count();

            if (free == max_owners)
                return true;

            m_known[free] = entry;
            return false;
        }

        const auto before = known->frontier;
        known->frontier.committed = std::max(before.committed, entry.frontier.committed);
        known->frontier.revision = std::max(before.revision, entry.frontier.revision);
        return before == entry.frontier;
    }

    static bool write(detail::PacketWriter& writer, const Known& entry) {
        return writer.number(entry.owner) && writer.number(entry.frontier.committed) &&
               writer.number(entry.frontier.revision);
    }

    static std::size_t varint_bytes(std::uint32_t value) {
        std::size_t bytes = 1;

        for (; value >= 128; value >>= 7)
            ++bytes;

        return bytes;
    }
};

} // namespace bricks::tet::bayou
