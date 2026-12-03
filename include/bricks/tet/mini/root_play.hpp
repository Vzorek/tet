#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/mini/ack_batch.hpp"
#include "bricks/tet/mini/frames.hpp"
#include "bricks/tet/mini/notice_feed.hpp"
#include "bricks/tet/mini/root_log.hpp"
#include "bricks/tet/mini/state_carrier.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bricks::tet::mini {

/**
 * @brief The root's play in a mini game: the root class applies board requests and operator events in arrival order.
 *
 * Per owner it keeps the last request sequence applied: one at or below it is a duplicate (acknowledged again), the
 * next is applied, a gap drops the rest of the frame. Applying runs the class's rule over root state, the request's
 * data and the LVar values, which are the joined table floored by the largest value any journaled record read, so reads
 * never decrease across a restart. The record is journaled, a false guard included, before the state changes, the
 * notification goes out or the ack is batched; the owner's sequence or the root event count is committed with the
 * state, so a checkpoint right after holds it. Replay commits the same way but hands out no notification. When the
 * journal is full, or a record or checkpoint exceeds its bound, the root stops acknowledging. See
 * tet/docs/mini-root-games.md#4-root-runtime.
 */
class RootPlay final : public NoticeFeed::Store {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Applied: journaled (its guard may have been false). Duplicate: acknowledged again. Gap: dropped. Full: the
    /// journal is full, nothing acknowledged. Refused: an invalid record or owner, nothing journaled. Ignored: nothing
    /// to do.
    enum class Result : std::uint8_t { Applied, Duplicate, Gap, Full, Refused, Ignored };

    /// Each notification once it is durable, for the notice feed and the register's head; never for one replayed.
    std::function<void(const RootLog::Notice&)> on_notice;

    RootPlay(Game& game, chronicler::Chronicler& log, chronicler::PartitionHandle flash, StateCarrier& carrier,
             AckBatch& acks)
        : m_game(game), m_log(log, flash), m_carrier(carrier), m_acks(acks) {
        if (game.abi() != 2)
            throw std::invalid_argument("not a mini-runtime class");

        m_requests.fill(undeclared);

        for (std::uint32_t type = 1; type < 256; ++type) {
            if (const auto words = game.data_words(Game::Entry::Request, type); words && game.rules(type) && *words < 255)
                m_requests[type] = static_cast<std::uint8_t>(*words);
        }
    }

    /// Starts the root's play in `run` as `owner`: recovers the journal, or starts from the class's initial state.
    void open(std::uint32_t run, std::uint32_t owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_acks.open(run);
        m_state = m_game.initial(setup, external);
        m_last.clear();
        m_floors.fill(0);
        m_notices = 0;
        m_events = 0;
        m_full = false;

        m_log.recover([&](const RootLog::Checkpoint& checkpoint) { restore(checkpoint); },
                      [&](const RootLog::Record& record) { replay(record); });

        publish();
    }

    /// The request types the root's class has rules for, with their data words: the `0xc1` decoder's layout.
    const DataWords& request_words() const {
        return m_requests;
    }

    /// Takes a `0xc1` frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != RequestFrame::tag)
            return false;

        const auto frame = RequestFrame::read(bytes, m_requests);

        if (!frame || frame->run != m_run)
            return true;

        for (std::size_t i = 0; i < frame->requests.count; ++i) {
            const auto result = request(frame->owner, frame->first + static_cast<std::uint32_t>(i),
                                        frame->requests.type(i), frame->requests.data(i));

            if (result == Result::Gap || result == Result::Full)
                break;
        }

        return true;
    }

    /// One request of `owner`, numbered `sequence`.
    Result request(std::uint32_t owner, std::uint32_t sequence, std::uint8_t type,
                   std::span<const std::uint32_t> data) {
        // An owner no ack frame can carry (a `0xc1` frame never holds one) would be applied but never acknowledged.
        if (owner == 0 || owner > max_owner)
            return Result::Refused;

        const auto last = applied(owner);

        if (sequence <= last) {
            if (!m_full)
                m_acks.add(owner, last);

            return Result::Duplicate;
        }

        if (sequence != last + 1)
            return Result::Gap;

        if (m_full)
            return Result::Full;

        const Game::Call call{.entry = Game::Entry::Request, .code = type, .words = data};
        RootLog::Record record{.kind = RootLog::request_kind, .owner = owner, .sequence = sequence, .code = type};
        const auto result = apply(call, record, context(owner, sequence));

        if (result == Result::Applied)
            m_acks.add(owner, sequence);

        return result;
    }

    /// An operator input through the root's adapter: an event of the root class, also while paused.
    Result input(const std::string& event, bayou::BoardTime time) {
        if (m_full)
            return Result::Full;

        Live reads(*this);
        std::optional<Game::Call> call;

        try {
            call = m_game.input(event, m_state, time, reads, m_words);
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        if (!call)
            return Result::Ignored;

        return event_record(*call);
    }

    /// The root class's scheduled event due at this game time, if any.
    Result due(bayou::BoardTime time) {
        if (m_full)
            return Result::Full;

        Live reads(*this);
        const auto call = m_game.due(m_state, time.game, reads, m_words);
        return call ? event_record(*call) : Result::Ignored;
    }

    /// The last request sequence applied for `owner`.
    std::uint32_t applied(std::uint32_t owner) const {
        const auto found = m_last.find(owner);
        return found == m_last.end() ? 0 : found->second;
    }

    const State& state() const {
        return m_state;
    }

    std::uint32_t notices() const {
        return m_notices;
    }

    std::uint32_t count() const override {
        return m_notices;
    }

    std::optional<RootLog::Notice> notice(std::uint32_t number) const override {
        return number == 0 || number > m_notices ? std::nullopt : m_log.notice(number);
    }

    /// LVar slot `slot` as the root's rules read it: the joined table, floored by what journaled records read.
    std::uint32_t lvar(std::uint8_t slot) const {
        return std::max(m_carrier.lvars().value(slot), m_floors[slot]);
    }

    /// Whether the journal is full, so the root acknowledges nothing more; for `Node::problem()`.
    bool full() const {
        return m_full;
    }

  private:
    /// The values a rule reads, and the notification it emits.
    struct Recorder final : bayou::Effects {
        const StateCarrier& carrier;
        std::vector<RootLog::Read> reads;
        std::optional<RootLog::Notice> emitted;
        bool twice = false;

        explicit Recorder(const StateCarrier& source) : carrier(source) {}

        void request(std::uint32_t, std::span<const std::uint32_t>) override {}

        void notify(std::uint32_t type, std::span<const std::uint32_t> data) override {
            twice = twice || emitted.has_value();
            emitted = RootLog::Notice{.type = static_cast<std::uint8_t>(type), .data = {data.begin(), data.end()}};
        }

        /// Each slot once: a rule reads the same value every time, and a record holds at most 255 reads.
        void read(std::uint32_t code, std::uint32_t slot, std::uint32_t value) override {
            const auto index = carrier.lvars().slot_of(code, slot);

            if (!index)
                return;

            if (std::ranges::none_of(reads, [&](const RootLog::Read& read) { return read.slot == *index; }))
                reads.push_back({.slot = *index, .value = value});
        }
    };

    /// LVar values as the root reads them live: the joined table, floored by what journaled records read.
    struct Live final : bayou::Reads {
        const RootPlay& play;

        explicit Live(const RootPlay& owner) : play(owner) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto index = play.m_carrier.lvars().slot_of(code, slot);
            return index ? play.lvar(*index) : 0;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0; // The root class has no neighborhood fields (scope rule).
        }
    };

    /// LVar values as a journaled record holds them.
    struct Recorded final : bayou::Reads {
        const StateCarrier& carrier;
        const std::vector<RootLog::Read>& reads;

        Recorded(const StateCarrier& source, const std::vector<RootLog::Read>& recorded)
            : carrier(source), reads(recorded) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto index = carrier.lvars().slot_of(code, slot);

            for (const auto& read : reads) {
                if (index && read.slot == *index)
                    return read.value;
            }

            throw std::runtime_error("a replayed rule read an LVar its record does not hold");
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }
    };

    Game& m_game;
    RootLog m_log;
    StateCarrier& m_carrier;
    AckBatch& m_acks;
    DataWords m_requests{};
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    State m_state{};
    std::map<std::uint32_t, std::uint32_t> m_last;
    std::array<std::uint32_t, LvarTable::max_slots> m_floors{};
    std::uint32_t m_notices = 0;
    std::uint32_t m_events = 0;
    bool m_full = false;
    std::array<std::uint32_t, Game::record_words> m_words{};

    /// Requests are seeded by their owner and sequence, root events by the root and their count.
    bayou::ExecutionContext context(std::uint32_t owner, std::uint32_t sequence) const {
        return {.id = {.origin = static_cast<bayou::Origin>(owner), .sequence = sequence},
                .epoch = m_run,
                .origin_identity = owner,
                .owner_identity = owner};
    }

    Result event_record(const Game::Call& call) {
        RootLog::Record record{.kind = RootLog::event_kind, .code = static_cast<std::uint8_t>(call.code)};
        return apply(call, record, context(m_owner, m_events + 1));
    }

    /**
     * Runs a request rule or root event, journals it, commits, checkpoints, then hands out its notification. A root
     * event that does not apply is not journaled: unlike a request, it has no sequence to account for. A request is
     * journaled whatever its outcome (a false guard, or data out of range): it consumed the sequence, and the board's
     * outbox moves on once it is acknowledged.
     */
    Result apply(const Game::Call& call, RootLog::Record& record, const bayou::ExecutionContext& context) {
        Live reads(*this);
        Recorder recorder(m_carrier);
        auto candidate = m_state;
        auto outcome = m_game.execute(candidate, call, context, reads, recorder);

        if (recorder.twice)
            outcome = Game::Outcome::Failed;

        const auto applied = outcome == Game::Outcome::Applied;

        if (record.kind == RootLog::event_kind && !applied)
            return Result::Refused;

        record.words.assign(call.words.begin(), call.words.end());
        record.reads = recorder.reads;
        record.applied = applied;
        record.notices = m_notices + (applied && recorder.emitted ? 1 : 0);

        if (applied && recorder.emitted) {
            record.emitted = recorder.emitted;
            record.emitted->number = record.notices;
        }

        if (!m_log.append(record)) {
            m_full = true;
            return Result::Full;
        }

        // Everything a checkpoint holds is committed before it, this record included; the notification goes out last,
        // so a throwing `on_notice` leaves the root consistent.
        commit(record, applied ? &candidate : nullptr);
        checkpoint();

        if (record.emitted && on_notice)
            on_notice(*record.emitted);

        return Result::Applied;
    }

    /// The state a journaled record leaves, shared by the live path and replay: floors, the owner's sequence or the
    /// event count, root state and the notification count.
    void commit(const RootLog::Record& record, const State* candidate) {
        for (const auto& read : record.reads)
            m_floors[read.slot] = std::max(m_floors[read.slot], read.value);

        if (record.kind == RootLog::request_kind)
            m_last[record.owner] = record.sequence;
        else
            ++m_events;

        if (candidate) {
            m_state = *candidate;
            publish();
        }

        if (record.emitted)
            m_notices = record.notices;
    }

    void checkpoint() {
        if (m_log.since() < RootLog::checkpoint_every)
            return;

        RootLog::Checkpoint checkpoint{.notices = m_notices, .events = m_events};
        const auto words = m_game.field_count() + m_game.component_count();
        checkpoint.state.assign(m_state.begin(), m_state.begin() + static_cast<std::ptrdiff_t>(words));
        checkpoint.owners.assign(m_last.begin(), m_last.end());

        for (std::size_t slot = 0; slot < m_floors.size(); ++slot) {
            if (m_floors[slot])
                checkpoint.floors.push_back({static_cast<std::uint8_t>(slot), m_floors[slot]});
        }

        if (!m_log.checkpoint(checkpoint))
            m_full = true;
    }

    void restore(const RootLog::Checkpoint& checkpoint) {
        if (checkpoint.state.size() != m_game.field_count() + m_game.component_count())
            throw std::runtime_error("root checkpoint does not match the class");

        m_state = {};
        std::copy(checkpoint.state.begin(), checkpoint.state.end(), m_state.begin());
        m_last = {checkpoint.owners.begin(), checkpoint.owners.end()};
        m_floors.fill(0);

        for (const auto& floor : checkpoint.floors)
            m_floors[floor.slot] = floor.value;

        m_notices = checkpoint.notices;
        m_events = checkpoint.events;
    }

    void replay(const RootLog::Record& record) {
        const auto request = record.kind == RootLog::request_kind;
        const Game::Call call{.entry = request ? Game::Entry::Request : Game::Entry::Event,
                              .code = record.code,
                              .words = record.words};
        Recorded reads(m_carrier, record.reads);
        Recorder recorder(m_carrier);
        auto candidate = m_state;
        const auto outcome = m_game.execute(
            candidate, call, request ? context(record.owner, record.sequence) : context(m_owner, m_events + 1), reads,
            recorder);
        const auto applied = outcome == Game::Outcome::Applied && !recorder.twice;
        auto emitted = applied ? recorder.emitted : std::nullopt;

        if (emitted)
            emitted->number = m_notices + 1;

        // A root event is journaled only once it applied; any record applies again as it did, emitting exactly what it
        // emitted, numbered next.
        const auto notices = m_notices + (emitted ? 1 : 0);

        if ((!request && !record.applied) || applied != record.applied || emitted != record.emitted ||
            notices != record.notices)
            throw std::runtime_error("a journaled root record no longer replays the same");

        commit(record, applied ? &candidate : nullptr);
    }

    /// Gives the carrier the root's own LVar components.
    void publish() {
        const auto& table = m_carrier.lvars();

        for (std::size_t i = 0; i < m_game.component_count(); ++i) {
            const auto component = m_game.component(i);
            const auto slot = table.slot_of(component.code, component.slot);

            if (!slot)
                continue;

            const auto shared = component.kind == bayou::LvarKind::Flag || component.kind == bayou::LvarKind::Max;
            m_carrier.contribute({.owner = shared ? 0 : m_owner,
                                  .slot = *slot,
                                  .value = m_state[m_game.field_count() + i]});
        }

        m_carrier.beacon(m_events, {});
    }
};

} // namespace bricks::tet::mini
