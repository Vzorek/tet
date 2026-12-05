#pragma once

#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/frames.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::partial {

/// How one side's part of a transaction ended: settled (or, for a responder without legs of its own, accepted),
/// refused, given up (also when its escrow slot was taken by a newer one, or the responder said stale), or abandoned
/// (an initiator that answered an accept with abandoned, a responder told so).
enum class Ending : std::uint8_t { Settled = 0, Refused = 1, GivenUp = 2, Abandoned = 3 };

/// Why a responder refused an offer, or that it accepted: its `A` record's verdict.
enum class Verdict : std::uint8_t { Accepted = 0, Refused = 1, Broke = 2, NoRoom = 3, Late = 4 };

/**
 * @brief The transaction state of one device in a game with a partial root: its escrows, the transactions it closed
 * last as an initiator, its table of initiators as a responder, and the answers it owes.
 *
 * Only data: `LocalPlay` changes it as it journals or replays the records that decide each change (`E` with a start,
 * `A`, `O`, `F`), so replay rebuilds it, and a `P` snapshot carries it. When to send (`Escrow::next_ms`) and the
 * answers it owes are RAM only. Capacities are fixed:
 * escrows `device_limits::escrows`, the initiators table one entry per device of the setup's initiator
 * classes. See tet/docs/neighborhood-interactions.md#the-transaction-protocol.
 */
class Transactions {
  public:
    using Role = bayou::TransactionRole;
    using Kind = AnswerFrame::Kind;

    static constexpr std::size_t escrow_capacity = bayou::device_limits::escrows;
    static constexpr std::size_t closed_capacity = 4;
    static constexpr std::size_t answer_capacity = 16;
    static constexpr std::uint32_t first_backoff_ms = 1000;
    static constexpr std::uint32_t last_backoff_ms = 8000;

    /// One open transaction: what this side reserves in its own state until the other side confirms. Its legs
    /// come from its type; a side that gives nothing still has an entry while it waits.
    struct Escrow {
        std::uint8_t type = 0;
        Role role = Role::Initiator;
        std::uint32_t initiator = 0; ///< With `sequence`, the transaction's id.
        std::uint32_t sequence = 0;
        std::uint32_t counterpart = 0;
        std::uint32_t deadline = 0; ///< This side's game time to give up; an initiator's is also its offer's.
        std::uint8_t data_count = 0;
        std::array<std::uint32_t, bayou::device_limits::transaction_data_words> data{};
        std::uint64_t next_ms = 0;   ///< RAM: when to send its offer or accept next.
        std::uint32_t backoff_ms = 0; ///< RAM: the wait after that send.

        std::span<const std::uint32_t> words() const {
            return std::span(data).first(data_count);
        }

        /// Equal journaled content; when to send is not part of it.
        bool same(const Escrow& other) const {
            return type == other.type && role == other.role && initiator == other.initiator &&
                   sequence == other.sequence && counterpart == other.counterpart && deadline == other.deadline &&
                   std::ranges::equal(words(), other.words());
        }
    };

    /// A transaction this device closed as an initiator: whether it credited the responder's legs, so a late accept
    /// gets the confirm again.
    struct Closed {
        std::uint32_t counterpart = 0;
        std::uint32_t sequence = 0;
        bool settled = false;

        bool operator==(const Closed&) const = default;
    };

    /// The last transaction of one initiator that this device resolved as a responder, and until when an offer of it
    /// could still come (the offer's give-up time): before then the entry is kept, so that a resent offer is a duplicate.
    struct Resolved {
        std::uint32_t initiator = 0;
        std::uint32_t sequence = 0;
        std::uint32_t give_up = 0;
        bool accepted = false;

        bool operator==(const Resolved&) const = default;
    };

    /// RAM of the tables for `initiators` entries in the responder table, as the setup check counts it.
    static constexpr std::size_t bytes(std::size_t initiators) {
        return escrow_capacity * sizeof(Escrow) + closed_capacity * sizeof(Closed) + initiators * sizeof(Resolved) +
               answer_capacity * sizeof(AnswerFrame::Answer);
    }

    /// Whether tables for `initiators` fit `device_limits::transaction_bytes`.
    static constexpr bool fits(std::size_t initiators) {
        return bytes(initiators) <= bayou::device_limits::transaction_bytes;
    }

    /// Empties every table, for a run with room for `initiators` in the responder table.
    void open(std::size_t initiators) {
        m_escrow_count = 0;
        m_closed.clear();
        m_closed.reserve(closed_capacity);
        m_resolved.clear();
        m_resolved.reserve(initiators);
        m_capacity = initiators;
        m_answer_count = 0;
    }

    std::span<const Escrow> escrows() const {
        return std::span(m_escrows).first(m_escrow_count);
    }

    std::span<Escrow> escrows() {
        return std::span(m_escrows).first(m_escrow_count);
    }

    std::span<const Closed> closed() const {
        return m_closed;
    }

    std::span<const Resolved> resolved() const {
        return m_resolved;
    }

    std::size_t capacity() const {
        return m_capacity;
    }

    bool full() const {
        return m_escrow_count == escrow_capacity;
    }

    /// The oldest open escrow, which a new one abandons when the table is full.
    const Escrow& oldest() const {
        return m_escrows.at(0);
    }

    /// Adds an escrow after the others, to be sent at once. @throws std::runtime_error If the table is full.
    void add(const Escrow& escrow) {
        if (full())
            throw std::runtime_error("no escrow slot is free");

        m_escrows[m_escrow_count] = escrow;
        m_escrows[m_escrow_count].next_ms = 0;
        m_escrows[m_escrow_count].backoff_ms = first_backoff_ms;
        ++m_escrow_count;
    }

    /// The open escrow of transaction (`initiator`, `sequence`) on side `role`.
    const Escrow* find(Role role, std::uint32_t initiator, std::uint32_t sequence) const {
        for (const auto& escrow : escrows()) {
            if (escrow.role == role && escrow.initiator == initiator && escrow.sequence == sequence)
                return &escrow;
        }

        return nullptr;
    }

    /// Removes an escrow, keeping the others in order. @throws std::runtime_error If it is not open.
    void remove(Role role, std::uint32_t initiator, std::uint32_t sequence) {
        const auto* escrow = find(role, initiator, sequence);

        if (!escrow)
            throw std::runtime_error("no such open transaction");

        const auto at = static_cast<std::size_t>(escrow - m_escrows.data());
        std::move(m_escrows.begin() + static_cast<std::ptrdiff_t>(at) + 1,
                  m_escrows.begin() + static_cast<std::ptrdiff_t>(m_escrow_count),
                  m_escrows.begin() + static_cast<std::ptrdiff_t>(at));
        --m_escrow_count;
    }

    /// Whether `escrow`, an initiator's, is the oldest one open with its responder: later ones wait for it.
    bool first_with(const Escrow& escrow) const {
        for (const auto& other : escrows()) {
            if (other.role == Role::Initiator && other.counterpart == escrow.counterpart)
                return &other == &escrow;
        }

        return false;
    }

    /// Notes a transaction this device closed as an initiator, forgetting the oldest beyond `closed_capacity`.
    void close(const Closed& closed) {
        if (m_closed.size() == closed_capacity)
            m_closed.erase(m_closed.begin());

        m_closed.push_back(closed);
    }

    /// Whether the initiator closed (`counterpart`, `sequence`) having credited the responder's legs; nothing if it
    /// does not remember it.
    std::optional<bool> settled(std::uint32_t counterpart, std::uint32_t sequence) const {
        for (const auto& closed : m_closed) {
            if (closed.counterpart == counterpart && closed.sequence == sequence)
                return closed.settled;
        }

        return std::nullopt;
    }

    /// The responder table's entry of `initiator`, if it has one.
    const Resolved* last(std::uint32_t initiator) const {
        for (const auto& entry : m_resolved) {
            if (entry.initiator == initiator)
                return &entry;
        }

        return nullptr;
    }

    /**
     * Whether a new initiator fits the responder table at game time `now`: a free entry, or one whose last offer's
     * give-up time has passed, since any later offer of it is refused anyway. Without `now` (replay), the record
     * already says it fitted.
     */
    bool room(std::optional<std::uint32_t> now) const {
        if (m_resolved.size() < m_capacity)
            return true;

        if (!now)
            return true;

        return std::any_of(m_resolved.begin(), m_resolved.end(),
                           [&](const Resolved& entry) { return entry.give_up <= *now; });
    }

    /**
     * Records the last transaction resolved for its initiator. A new initiator takes a free entry, else the one whose
     * give-up time is earliest, which `room` found passed. @throws std::runtime_error If the table holds no entry.
     */
    void resolve(const Resolved& resolved) {
        for (auto& entry : m_resolved) {
            if (entry.initiator == resolved.initiator) {
                entry = resolved;
                return;
            }
        }

        if (m_resolved.size() < m_capacity) {
            m_resolved.push_back(resolved);
            return;
        }

        if (m_resolved.empty())
            throw std::runtime_error("the responder table has no room");

        auto earliest = std::min_element(m_resolved.begin(), m_resolved.end(),
                                         [](const Resolved& a, const Resolved& b) { return a.give_up < b.give_up; });
        *earliest = resolved;
    }

    /// Queues an answer to send once, unless the same one waits; the oldest is forgotten when the queue is full, as
    /// every answer is sent again when its offer or accept is.
    void owe(const AnswerFrame::Answer& answer) {
        const auto queued = std::span(m_answers).first(m_answer_count);

        if (std::ranges::find(queued, answer) != queued.end())
            return;

        if (m_answer_count == answer_capacity) {
            std::move(m_answers.begin() + 1, m_answers.end(), m_answers.begin());
            --m_answer_count;
        }

        m_answers[m_answer_count++] = answer;
    }

    std::span<const AnswerFrame::Answer> owed() const {
        return std::span(m_answers).first(m_answer_count);
    }

    /// Forgets the first `count` owed answers, which a frame carried.
    void sent(std::size_t count) {
        std::move(m_answers.begin() + static_cast<std::ptrdiff_t>(count),
                  m_answers.begin() + static_cast<std::ptrdiff_t>(m_answer_count), m_answers.begin());
        m_answer_count -= count;
    }

    /// Restores the journaled tables a `P` snapshot holds, in order.
    void restore(std::span<const Escrow> escrows, std::span<const Closed> closed, std::span<const Resolved> resolved) {
        if (escrows.size() > escrow_capacity || closed.size() > closed_capacity || resolved.size() > m_capacity)
            throw std::runtime_error("a snapshot's transactions outgrow the tables");

        m_escrow_count = 0;

        for (const auto& escrow : escrows)
            add(escrow);

        m_closed.assign(closed.begin(), closed.end());
        m_resolved.assign(resolved.begin(), resolved.end());
    }

  private:
    std::array<Escrow, escrow_capacity> m_escrows{};
    std::size_t m_escrow_count = 0;
    std::vector<Closed> m_closed;
    std::vector<Resolved> m_resolved;
    std::size_t m_capacity = 0;
    std::array<AnswerFrame::Answer, answer_capacity> m_answers{};
    std::size_t m_answer_count = 0;
};

/**
 * @brief A side's report of how its part of a transaction ended, to the root: a request of type 0, which no request
 * type of a game uses, with a fixed layout.
 *
 * Words: type; flags (b0 responder, b1–b2 its `Ending`, b3 doubling); the initiator; the sequence; the counterpart;
 * then the amount of each leg in declaration order, 0 past the last. See
 * tet/docs/neighborhood-interactions.md#reports-to-the-root.
 */
struct TransactionReport {
    static constexpr std::uint8_t type = 0;
    static constexpr std::size_t words = 5 + bayou::device_limits::transaction_legs;

    std::uint8_t transaction = 0;
    bayou::TransactionRole role = bayou::TransactionRole::Initiator;
    Ending ending = Ending::Settled;
    bayou::TransactionMode mode = bayou::TransactionMode::Loss;
    std::uint32_t initiator = 0;
    std::uint32_t sequence = 0;
    std::uint32_t counterpart = 0;
    std::array<std::uint32_t, bayou::device_limits::transaction_legs> amounts{};

    bool operator==(const TransactionReport&) const = default;

    std::array<std::uint32_t, words> encode() const {
        std::array<std::uint32_t, words> out{transaction,
                                             static_cast<std::uint32_t>(role == bayou::TransactionRole::Responder) |
                                                 static_cast<std::uint32_t>(ending) << 1 |
                                                 static_cast<std::uint32_t>(mode) << 3,
                                             initiator, sequence, counterpart};
        std::copy(amounts.begin(), amounts.end(), out.begin() + 5);
        return out;
    }

    /// Nothing if `data` is not a report's layout.
    static std::optional<TransactionReport> decode(std::span<const std::uint32_t> data) {
        if (data.size() != words || data[0] == 0 || data[0] > 0xff || data[1] > 0xf)
            return std::nullopt;

        TransactionReport out{.transaction = static_cast<std::uint8_t>(data[0]),
                              .role = data[1] & 1 ? bayou::TransactionRole::Responder
                                                  : bayou::TransactionRole::Initiator,
                              .ending = static_cast<Ending>((data[1] >> 1) & 3),
                              .mode = static_cast<bayou::TransactionMode>((data[1] >> 3) & 1),
                              .initiator = data[2],
                              .sequence = data[3],
                              .counterpart = data[4]};
        std::copy(data.begin() + 5, data.end(), out.amounts.begin());
        return out;
    }

    /// The report of `side`'s part of the transaction (`initiator`, `sequence`) with `counterpart`.
    static TransactionReport of(const bayou::TransactionSide& side, Ending ending, std::uint32_t initiator,
                                std::uint32_t sequence, std::uint32_t counterpart) {
        TransactionReport out{.transaction = side.type,
                              .role = side.role,
                              .ending = ending,
                              .mode = side.mode,
                              .initiator = initiator,
                              .sequence = sequence,
                              .counterpart = counterpart};

        for (std::size_t i = 0; i < side.leg_count; ++i)
            out.amounts[i] = side.legs[i].amount;

        return out;
    }
};

/**
 * Entries of the responder table of a device of class `class_index` in `setup`: one for every device of a class whose
 * transactions its class responds to.
 */
inline std::size_t transaction_initiators(const PackageIndex& index, std::size_t class_index, const Setup& setup) {
    const auto mask = index.classes.at(class_index).initiators;
    std::size_t count = 0;

    for (const auto& entry : setup.entries) {
        const auto other = index.find_class(entry.class_name);

        if (other && *other < 32 && ((mask >> *other) & 1))
            ++count;
    }

    return count;
}

} // namespace bricks::tet::partial
