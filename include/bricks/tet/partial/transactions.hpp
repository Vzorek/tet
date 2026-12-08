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

/**
 * @brief The transaction state of one device in a game with a partial root: its escrows, the transactions it closed
 * last as an initiator, its table of initiators as a responder, and the answers it owes.
 *
 * Only data, and RAM only: no snapshot carries it, and a
 * boot starts with every table empty but for what `LocalPlay::recover` rebuilds from the records after the newest `P`:
 * the responder table from the responders' endings, and a giving responder's escrows from its held marks with no
 * ending. `LocalPlay` changes it as it journals the records that decide each
 * change (an `E` with a start, an ending) and, for a responder's accept, which applies nothing until its ending, as it
 * answers. Capacities are fixed:
 * escrows `device_limits::escrows`, the initiators table as many entries as the device
 * type's transaction budget holds. See tet/docs/neighborhood-interactions.md#the-transaction-protocol.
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

    /**
     * One open transaction: what this side reserves in its own state until the other side confirms, its giving legs
     * and room for its receiving legs. Its legs come from its type; an initiator that gives nothing still has an entry
     * while it waits. Ids and the wider numbers are `Packed`, so an entry takes 52 B, not 72. The only record of what
     * it reserves: `LocalPlay::reserved` adds them up.
     */
    struct Escrow {
        std::uint8_t type = 0;
        Role role = Role::Initiator;
        PackedId initiator = 0; ///< With `sequence`, the transaction's id.
        Packed<std::uint32_t> sequence = 0;
        PackedId counterpart = 0;
        Packed<std::uint32_t> deadline = 0; ///< This side's game time to give up; an initiator's is also its offer's.
        std::uint8_t data_bytes = 0;
        std::array<std::uint8_t, bayou::device_limits::transaction_data_bytes> data{}; ///< At their widths.
        Packed<std::uint64_t> next_ms = 0; ///< RAM: when to send its offer or accept next.
        std::uint32_t backoff_ms = 0;      ///< RAM: the wait after that send.

        std::span<const std::uint8_t> values() const {
            return std::span(data).first(data_bytes);
        }
    };

    /// A transaction this device closed as an initiator: whether it credited the responder's legs, so a late accept
    /// gets the confirm again.
    struct Closed {
        PackedId counterpart = 0;
        Packed<std::uint32_t> sequence = 0;
        bool settled = false;

        bool operator==(const Closed&) const = default;
    };

    /// The last transaction of one initiator that this device resolved as a responder, and until when an offer of it
    /// could still come (the offer's give-up time): before then the entry is kept, so that a resent offer is a duplicate.
    struct Resolved {
        PackedId initiator = 0;
        Packed<std::uint32_t> sequence = 0;
        Packed<std::uint32_t> give_up = 0;
        bool accepted = false;

        bool operator==(const Resolved&) const = default;
    };

    static_assert(sizeof(Escrow) == 52 && sizeof(Closed) == 11 && sizeof(Resolved) == 15);

    /// RAM of the tables for `initiators` entries in the responder table, as the device type's budget counts it.
    static constexpr std::size_t bytes(std::size_t initiators) {
        return escrow_capacity * sizeof(Escrow) + closed_capacity * sizeof(Closed) + initiators * sizeof(Resolved) +
               answer_capacity * sizeof(AnswerFrame::Answer);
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
    const Escrow* find(Role role, DeviceId initiator, std::uint32_t sequence) const {
        for (const auto& escrow : escrows()) {
            if (escrow.role == role && escrow.initiator == initiator && escrow.sequence == sequence)
                return &escrow;
        }

        return nullptr;
    }

    /// Removes an escrow, keeping the others in order. @throws std::runtime_error If it is not open.
    void remove(Role role, DeviceId initiator, std::uint32_t sequence) {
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
    std::optional<bool> settled(DeviceId counterpart, std::uint32_t sequence) const {
        for (const auto& closed : m_closed) {
            if (closed.counterpart == counterpart && closed.sequence == sequence)
                return closed.settled;
        }

        return std::nullopt;
    }

    /// The responder table's entry of `initiator`, if it has one.
    const Resolved* last(DeviceId initiator) const {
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
 * @brief How one side's part of a transaction ended: its ending record, journaled as the data of an `R` record of
 * request type 0, which no request type of a game uses, and synced to the root as the side's report.
 *
 * Self-contained, so that replay ends the part without an escrow: the transaction type, the side's
 * role and ending, the transaction's sequence, the counterpart (for a responder, the initiator) and the transaction's
 * data, and whether the side's action applied: an initiator's `onSettled` or `onFailed`, a responder's rule (live, one
 * that breaks a bound or eats into a reservation is skipped, and replay has no reservations to tell). A responder's
 * part is this one record: unless refused it takes the initiator's
 * legs and runs the rule's action before its own legs move, and its journal record holds after the report the
 * physical values that action read; the outbox takes the report alone. The initiator's id is the sender's or the
 * counterpart's, the mode and the legs the type's. Bytes: the type; flags (b0 responder, b1–b2 the `Ending`, b3
 * acted, b4 within a visit: tet/docs/guests.md#transactions-within-a-visit); the u32 sequence; the counterpart's 6-byte
 * id; the data at their widths, zeros to 16 bytes. See tet/docs/neighborhood-interactions.md#reports-to-the-root.
 */
struct Report {
    static constexpr std::uint8_t type = 0;
    static constexpr std::size_t bytes = 2 + 4 + device_id_bytes + bayou::device_limits::transaction_data_bytes;

    std::uint8_t transaction = 0;
    bayou::TransactionRole role = bayou::TransactionRole::Initiator;
    Ending ending = Ending::Settled;
    bool acted = false;
    bool visit = false; ///< Ended within a visit, with its guest: it takes no responder table entry.
    std::uint32_t sequence = 0;
    DeviceId counterpart = 0;
    std::array<std::uint8_t, bayou::device_limits::transaction_data_bytes> data{};

    bool operator==(const Report&) const = default;

    std::array<std::uint8_t, bytes> encode() const {
        std::array<std::uint8_t, bytes> out{};
        bayou::detail::PacketWriter writer(out);
        writer.byte(transaction);
        writer.byte(static_cast<std::uint8_t>(role == bayou::TransactionRole::Responder) |
                    static_cast<std::uint8_t>(ending) << 1 | static_cast<std::uint8_t>(acted) << 3 |
                    static_cast<std::uint8_t>(visit) << 4);
        writer.value(sequence, 4);
        writer.value(counterpart, device_id_bytes);
        writer.bytes(data);
        return out;
    }

    /// Nothing if `in` is not a report's bytes.
    static std::optional<Report> decode(std::span<const std::uint8_t> in) {
        bayou::detail::PacketReader reader(in);
        Report out;
        std::uint8_t flags = 0;
        reader.byte(out.transaction);
        reader.byte(flags);
        reader.value(out.sequence, 4);
        reader.value(out.counterpart, device_id_bytes);
        reader.bytes(out.data);

        if (!reader.done() || out.transaction == 0 || flags > 31)
            return std::nullopt;

        out.role = flags & 1 ? bayou::TransactionRole::Responder : bayou::TransactionRole::Initiator;
        out.ending = static_cast<Ending>((flags >> 1) & 3);
        out.acted = ((flags >> 3) & 1) != 0;
        out.visit = ((flags >> 4) & 1) != 0;
        return out;
    }
};

static_assert(Transactions::bytes(0) == bayou::device_limits::transaction_table_bytes &&
              sizeof(Transactions::Resolved) == bayou::device_limits::initiator_bytes);

/**
 * Entries of the responder table of a device of class `class_index` on `device_type`: as many as its transaction budget
 * holds, or none if the class responds to no transaction. When it is full, an offer from a new
 * initiator is not answered.
 */
inline std::size_t transaction_initiators(const PackageIndex& index, std::size_t class_index,
                                          std::string_view device_type) {
    const auto budget = index.device_type(device_type).transaction_bytes;

    if (!index.classes.at(class_index).initiators || budget < Transactions::bytes(0))
        return 0;

    return (budget - Transactions::bytes(0)) / sizeof(Transactions::Resolved);
}

} // namespace bricks::tet::partial
