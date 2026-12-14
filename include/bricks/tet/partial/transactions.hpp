#pragma once

#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/game/types.hpp"
#include "bricks/tet/hardware.hpp"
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

/// How one side's part of a transaction ended: settled (or, for a responder that holds nothing back, accepted),
/// refused, given up (also when its escrow slot was taken by a newer one, or the responder said stale), abandoned
/// (an initiator that answered an accept with abandoned, a responder told so), or declined (an initiator whose request
/// no longer held on the accept's values, a responder told so): as if it had not happened. A refused or declined part
/// changes nothing and leaves no ending record, but for a held responder's decline, which ends its held mark.
enum class Ending : std::uint8_t { Settled = 0, Refused = 1, GivenUp = 2, Abandoned = 3, Declined = 4 };

/**
 * @brief What one side of a transaction changes in its own state once the other agrees: for each number or counter, by
 * `Game::value`'s index, the units that leave it (`gives`) or arrive in it. Its half's writes, held back as differences, so that what the device does meanwhile keeps its effect
 * (docs/architecture.md).
 */
class Changes {
  public:
    static constexpr std::size_t capacity = bayou::device_limits::transaction_changes;
    static constexpr std::size_t change_bytes = 6;
    static constexpr std::size_t max_bytes = capacity * change_bytes;

    struct Change {
        std::uint8_t value = 0;
        bool gives = false;
        Packed<std::uint32_t> units = 0;
    };

    std::span<const Change> list() const {
        return std::span(m_changes).first(m_count);
    }

    /// Adds a change. @throws HardError If there are `capacity` already.
    void add(const Change& change) {
        if (m_count == capacity)
            throw HardError(Error::Logic, "a transaction changes too many values of one side");

        m_changes[m_count++] = change;
    }

    /**
     * What turns `before` into `after`, two states of `game`, in the values that change by amounts
     * (`Game::quantity`); the others' writes a held part keeps as `Writes`.
     */
    template <class Game>
    static Changes between(const Game& game, const typename Game::State& before, const typename Game::State& after) {
        Changes out;

        for (std::size_t i = 0; i < game.field_count() + game.component_count(); ++i) {
            const auto from = game.value(before, i), to = game.value(after, i);

            if (from == to || !game.quantity(i))
                continue;

            out.add({.value = static_cast<std::uint8_t>(i),
                     .gives = to < from,
                     .units = static_cast<std::uint32_t>(to < from ? from - to : to - from)});
        }

        return out;
    }

    /// Makes the changes in `state`. Nothing is clamped on the device, which reserved them.
    template <class Game> void apply(const Game& game, typename Game::State& state) const {
        for (const auto& change : list()) {
            const auto field = change.value < game.field_count();
            const std::uint64_t min = field ? game.field(change.value).min : 0;
            const std::uint64_t max = field ? game.field(change.value).max : 0xffffffffu;
            const auto at = game.value(state, change.value);
            game.assign(state, change.value, change.gives ? (at >= min + change.units ? at - change.units : min)
                                                          : std::min<std::uint64_t>(at + change.units, max));
        }
    }

    /// Whether a change that leaves a value takes more than `state` holds above its minimum.
    template <class Game> bool clamps(const Game& game, const typename Game::State& state) const {
        for (const auto& change : list()) {
            const std::uint64_t min = change.value < game.field_count() ? game.field(change.value).min : 0;

            if (change.gives && game.value(state, change.value) < min + change.units)
                return true;
        }

        return false;
    }

    /// Those that leave a value, or those that arrive.
    Changes only(bool gives) const {
        Changes out;

        for (const auto& change : list()) {
            if (change.gives == gives)
                out.add(change);
        }

        return out;
    }

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out(m_count * change_bytes);
        bayou::detail::PacketWriter writer(out);

        for (const auto& change : list()) {
            writer.byte(change.value);
            writer.byte(change.gives);
            writer.value(std::uint32_t{change.units}, 4);
        }

        return out;
    }

    /// @throws std::runtime_error If `bytes` are not a list of changes to values of `game`.
    template <class Game> static Changes decode(const Game& game, std::span<const std::uint8_t> bytes) {
        Changes out;
        bayou::detail::PacketReader reader(bytes);

        while (reader.remaining() > 0) {
            std::uint8_t value = 0, gives = 0;
            std::uint32_t units = 0;

            if (!reader.byte(value) || !reader.byte(gives) || !reader.value(units, 4) || gives > 1 ||
                value >= game.field_count() + game.component_count())
                throw std::runtime_error("malformed changes of a transaction");

            out.add({.value = value, .gives = gives != 0, .units = units});
        }

        return out;
    }

  private:
    std::uint8_t m_count = 0;
    std::array<Change, capacity> m_changes{};
};

/**
 * @brief What one side of a transaction writes of its own values that are not amounts (`Game::quantity`): a device id
 * or a Flag field set, a timer started or cancelled, a Flag or Max component raised, a container changed. Held back
 * with its part as the writes themselves, in order, and made again on the state as it is when the part settles, so
 * that what the device does meanwhile keeps its effect and the settle's write lands last (docs/rules.md#transactions).
 *
 * Encoded as it is kept, `held_write_bytes` at most: for each write its kind, its target, for a `Put` the element, and
 * the value at the bytes the target holds (`Game::write_bytes`).
 */
class Writes {
  public:
    static constexpr std::size_t max_bytes = bayou::device_limits::held_write_bytes;

    bool empty() const {
        return m_bytes == 0;
    }

    bool operator==(const Writes&) const = default;

    std::span<const std::uint8_t> encode() const {
        return std::span(m_data).first(m_bytes);
    }

    /**
     * The writes `list` of `game`, in order.
     * @throws HardError With `Error::Logic` if they take more than `max_bytes` (a JS callback's, which the build does
     * not count) or name nothing of `game`.
     */
    template <class Game> static Writes of(const Game& game, std::span<const bayou::Write> list) {
        Writes out;

        for (const auto& write : list) {
            const auto bytes = game.write_bytes(write);
            const auto size = 2 + (write.kind == bayou::Write::Kind::Put ? 1 : 0) + bytes.value_or(0);

            if (!bytes || out.m_bytes + size > max_bytes)
                throw HardError(Error::Logic, "a held part of a transaction writes more than it can hold back");

            out.m_data[out.m_bytes++] = static_cast<std::uint8_t>(write.kind);
            out.m_data[out.m_bytes++] = write.target;

            if (write.kind == bayou::Write::Kind::Put)
                out.m_data[out.m_bytes++] = write.at;

            for (std::size_t i = 0; i < *bytes; ++i)
                out.m_data[out.m_bytes++] = static_cast<std::uint8_t>(write.value >> (8 * i));
        }

        return out;
    }

    /// Calls `visit` with each write, in order. False if `bytes` are not writes of `game`.
    template <class Game, class Visit>
    static bool each(const Game& game, std::span<const std::uint8_t> bytes, Visit visit) {
        std::size_t at = 0;

        while (at < bytes.size()) {
            if (bytes.size() - at < 2 || bytes[at] > static_cast<std::uint8_t>(bayou::Write::Kind::Put))
                return false;

            bayou::Write write{.kind = static_cast<bayou::Write::Kind>(bytes[at]), .target = bytes[at + 1]};
            at += 2;

            if (write.kind == bayou::Write::Kind::Put) {
                if (at == bytes.size())
                    return false;

                write.at = bytes[at++];
            }

            const auto size = game.write_bytes(write);

            if (!size || bytes.size() - at < *size)
                return false;

            for (std::size_t i = 0; i < *size; ++i)
                write.value |= std::uint64_t{bytes[at++]} << (8 * i);

            visit(write);
        }

        return true;
    }

    /// @throws std::runtime_error If `bytes` are not writes of `game`, or more than `max_bytes`.
    template <class Game> static Writes decode(const Game& game, std::span<const std::uint8_t> bytes) {
        if (bytes.size() > max_bytes || !each(game, bytes, [](const bayou::Write&) {}))
            throw std::runtime_error("malformed writes of a transaction");

        Writes out;
        std::ranges::copy(bytes, out.m_data.begin());
        out.m_bytes = static_cast<std::uint8_t>(bytes.size());
        return out;
    }

    /// Makes the writes again in `state`, in order; one that no longer applies (a full stack) is skipped.
    template <class Game> void apply(const Game& game, typename Game::State& state) const {
        each(game, encode(), [&](const bayou::Write& write) {
            auto made = state;

            if (game.apply(made, write))
                state = made;
        });
    }

  private:
    std::uint8_t m_bytes = 0;
    std::array<std::uint8_t, max_bytes> m_data{};
};

/**
 * @brief What one side's part of a transaction holds back: the differences of its amounts, which it reserves, and its
 * other writes. As a held mark past a snapshot and an ending carry it: the bytes of the changes, the changes, then the
 * writes.
 */
struct Part {
    Changes changes{};
    Writes writes{};

    std::vector<std::uint8_t> encode() const {
        const auto changed = changes.encode();
        const auto written = writes.encode();
        std::vector<std::uint8_t> out{static_cast<std::uint8_t>(changed.size())};
        out.insert(out.end(), changed.begin(), changed.end());
        out.insert(out.end(), written.begin(), written.end());
        return out;
    }

    /// @throws std::runtime_error If `bytes` are not a part of `game`.
    template <class Game> static Part decode(const Game& game, std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] > bytes.size() - 1)
            throw std::runtime_error("malformed part of a transaction");

        return {.changes = Changes::decode(game, bytes.subspan(1, bytes[0])),
                .writes = Writes::decode(game, bytes.subspan(1 + std::size_t{bytes[0]}))};
    }

    /// Makes it in `state`: the changes, then the writes.
    template <class Game> void apply(const Game& game, typename Game::State& state) const {
        changes.apply(game, state);
        writes.apply(game, state);
    }
};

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
 * type's transaction budget holds. See docs/architecture.md.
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
     * One open transaction, with the `changes` this side holds back until the other side answers: what they take is
     * reserved in its own state, and room for what they add. An initiator that changes nothing still has an entry while
     * it waits. Ids and the wider numbers are `Packed`, to save RAM. The only record of what it reserves:
     * `LocalPlay::reserved` adds them up.
     */
    struct Escrow {
        std::uint8_t type = 0;
        Role role = Role::Initiator;
        PackedId initiator = 0; ///< With `sequence`, the transaction's id.
        Packed<std::uint32_t> sequence = 0;
        PackedId counterpart = 0;
        Packed<std::uint32_t> deadline = 0; ///< This side's game time to give up; an initiator's is also its offer's.
        std::uint8_t data_bytes = 0;
        /// The transaction's words at their widths: its data and offer, and once a responder made it, the answer.
        std::array<std::uint8_t, bayou::device_limits::transaction_word_bytes> data{};
        Changes changes{};
        Writes writes{}; ///< Its writes of values that are not amounts, made when it settles.
        Packed<std::uint64_t> next_ms = 0; ///< RAM: when to send its offer or accept next.
        std::uint32_t backoff_ms = 0;      ///< RAM: the wait after that send.

        std::span<const std::uint8_t> values() const {
            return std::span(data).first(data_bytes);
        }
    };

    /// A transaction this device closed as an initiator and how it ended, so that a late accept gets the confirm or
    /// the decline again.
    struct Closed {
        PackedId counterpart = 0;
        Packed<std::uint32_t> sequence = 0;
        Ending ending = Ending::GivenUp;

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

    static_assert(sizeof(Escrow) == 184 && sizeof(Closed) == 11 && sizeof(Resolved) == 15);

    /// RAM of the tables for `initiators` entries in the responder table, as the device type's budget counts it.
    static constexpr std::size_t bytes(std::size_t initiators) {
        return escrow_capacity * sizeof(Escrow) + closed_capacity * sizeof(Closed) + initiators * sizeof(Resolved) +
               answer_capacity * sizeof(AnswerFrame::Answer);
    }

    /// Empties every table, for a session with room for `initiators` in the responder table.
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

    /// How the initiator closed (`counterpart`, `sequence`); nothing if it does not remember it.
    std::optional<Ending> ended(DeviceId counterpart, std::uint32_t sequence) const {
        for (const auto& closed : m_closed) {
            if (closed.counterpart == counterpart && closed.sequence == sequence)
                return closed.ending;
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
 * request type 0, which no request type of a game uses, and synced to the root as the side's report. A part that
 * changes something has one: settled, given up or abandoned; of the others only a held responder's decline.
 *
 * Self-contained, so that replay ends the part without an escrow: the transaction type, the side's
 * role and ending, the transaction's sequence, the counterpart (for a responder, the initiator) and the transaction's
 * words (its data, its offer and, once the responder made it, its answer), and whether a responder's `response`
 * applied (live, one that breaks a bound or eats into a reservation is skipped,
 * and replay has no reservations to tell). In the journal
 * there follows what the part changes: the `Changes` this side held back, or for a responder that holds nothing the
 * physical values its action read, as replay runs it again; the outbox takes the report alone. The initiator's id is the sender's or the
 * counterpart's, the mode the type's. Bytes: the type; flags (b0 responder, b1–b3 the `Ending`, b4
 * acted, b5 within a visit: docs/cards.md); the u32 sequence; the counterpart's 6-byte
 * id; the words at their widths, zeros to 48 bytes. See docs/full-root.md.
 */
struct Report {
    static constexpr std::uint8_t type = 0;
    static constexpr std::size_t bytes = 2 + 4 + device_id_bytes + bayou::device_limits::transaction_word_bytes;

    std::uint8_t transaction = 0;
    bayou::TransactionRole role = bayou::TransactionRole::Initiator;
    Ending ending = Ending::Settled;
    bool acted = false;
    bool visit = false; ///< Ended within a visit, with its guest: it takes no responder table entry.
    std::uint32_t sequence = 0;
    DeviceId counterpart = 0;
    std::array<std::uint8_t, bayou::device_limits::transaction_word_bytes> data{}; ///< Its words.

    bool operator==(const Report&) const = default;

    std::array<std::uint8_t, bytes> encode() const {
        std::array<std::uint8_t, bytes> out{};
        bayou::detail::PacketWriter writer(out);
        writer.byte(transaction);
        writer.byte(static_cast<std::uint8_t>(role == bayou::TransactionRole::Responder) |
                    static_cast<std::uint8_t>(ending) << 1 | static_cast<std::uint8_t>(acted) << 4 |
                    static_cast<std::uint8_t>(visit) << 5);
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

        if (!reader.done() || out.transaction == 0 || flags > 63 ||
            ((flags >> 1) & 7) > static_cast<std::uint8_t>(Ending::Declined))
            return std::nullopt;

        out.role = flags & 1 ? bayou::TransactionRole::Responder : bayou::TransactionRole::Initiator;
        out.ending = static_cast<Ending>((flags >> 1) & 7);
        out.acted = ((flags >> 4) & 1) != 0;
        out.visit = ((flags >> 5) & 1) != 0;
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
