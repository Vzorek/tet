#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/mini/local_log.hpp"
#include "bricks/tet/mini/outbox.hpp"
#include "bricks/tet/mini/state_carrier.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bricks::tet::mini {

/**
 * @brief A board's own play in a mini game: its class runs against a plain word state, journaled in a `LocalLog`.
 *
 * An input goes adapter → record → guard and action on a copy → `E` record (durable) → state, requests to the
 * `Outbox`, its own LVar components and beacon to the `StateCarrier`. A notice applied in order is an `N` record, then
 * the class's reaction, if any. After a restart the newest checkpoint and the records after it are replayed through the
 * same class, never the adapter; LVar thresholds then read as held, since a threshold that held stays true. The
 * beacon's sequence counts events and notices, so neighbours take a reaction's change as news. No `Replica`, window,
 * seals or commits. See tet/docs/mini-root-games.md#local-state-and-journal.
 */
class LocalPlay {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Applied: journaled and applied. Refused: the guard or the record is invalid. Full: the journal or outbox is full,
    /// try later. Ignored: a notice out of order, or no event due.
    enum class Result : std::uint8_t { Applied, Refused, Full, Ignored };

    static constexpr std::size_t checkpoint_records = 32;
    static constexpr std::uint64_t lvar_checkpoint_ms = 10'000;

    LocalPlay(Game& game, chronicler::Chronicler& log, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_log(log), m_carrier(carrier), m_outbox(outbox) {
        if (game.abi() != 2 || game.field_count() + game.component_count() > LocalLog::state_words)
            throw std::invalid_argument("not a mini-runtime class");
    }

    /**
     * Starts this board's play in `run` as `owner`: recovers the journal, or starts from the class's initial state.
     * Opens the carrier and the outbox.
     */
    void open(std::uint32_t run, std::uint32_t owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}, std::uint64_t now = 0) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_outbox.open(run, owner);
        m_state = m_game.initial(setup, external);
        m_sequence = 1;
        m_notices = 0;
        bool recovered = false;

        m_log.recover(
            m_checkpoint, [&] { restore(); recovered = true; },
            [&](const LocalLog::Event& event) { replay(event); },
            [&](const LocalLog::Notice& notice) { replay(notice); });

        m_checkpoint_digest = m_carrier.lvars().digest();
        m_checkpoint_ms = now;
        publish();

        if (!recovered)
            checkpoint();
    }

    /// Hardware input through the class's adapter.
    Result input(const std::string& event, bayou::BoardTime time) {
        Live reads(*this, time.now);
        std::optional<Game::Call> call;

        try {
            call = m_game.input(event, m_state, time, reads, m_words);
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        if (!call)
            return Result::Ignored;

        return play(*call, reads);
    }

    /// The scheduled event due at this game time, if any.
    Result due(bayou::BoardTime time) {
        Live reads(*this, time.now);
        const auto call = m_game.due(m_state, time.game, reads, m_words);

        if (!call)
            return Result::Ignored;

        return play(*call, reads);
    }

    /// Notice `number` with its type and data, applied at the board's game time; only the next one is taken.
    Result notice(std::uint32_t number, std::uint8_t type, std::span<const std::uint32_t> data,
                  bayou::BoardTime time) {
        if (number != m_notices + 1)
            return Result::Ignored;

        auto candidate = m_state;
        Live reads(*this, time.now);
        react(candidate, type, data, time.game, reads);

        // A reaction whose requests find the outbox full waits with its notice, so replay meets the same outcome.
        if (m_staged.count && !room(m_staged.count))
            return Result::Full;

        if (!journal(LocalLog::Notice{.number = number, .type = type, .game_time = time.game, .data = data}))
            return Result::Full;

        ++m_notices;
        commit(candidate);
        return Result::Applied;
    }

    /// Writes a checkpoint when the LVar table changed and 10 s passed since the last one.
    void maintain(std::uint64_t now) {
        if (m_carrier.lvars().digest() != m_checkpoint_digest && now >= m_checkpoint_ms + lvar_checkpoint_ms) {
            checkpoint();
            m_checkpoint_ms = now;
        }
    }

    const State& state() const {
        return m_state;
    }

    /// The next local event's sequence.
    std::uint32_t sequence() const {
        return m_sequence;
    }

    /// Notices applied.
    std::uint32_t notices() const {
        return m_notices;
    }

    /// Writes a checkpoint of the board's whole play now.
    void checkpoint() {
        m_checkpoint.next_sequence = m_sequence;
        m_checkpoint.notices = m_notices;
        m_checkpoint.made = m_outbox.made();
        m_checkpoint.acked = m_outbox.acked();
        m_checkpoint.state_count = static_cast<std::uint8_t>(words());
        std::copy(m_state.begin(), m_state.begin() + words(), m_checkpoint.state.begin());
        m_checkpoint.lvar_count = static_cast<std::uint16_t>(m_carrier.lvars().size());

        for (std::size_t i = 0; i < m_checkpoint.lvar_count; ++i)
            m_checkpoint.lvars[i] = m_carrier.lvars().entry(i);

        const auto requests = m_outbox.requests();
        m_checkpoint.outbox_count = static_cast<std::uint8_t>(requests.size());
        std::copy(requests.begin(), requests.end(), m_checkpoint.outbox.begin());
        m_log.checkpoint(m_checkpoint);
        m_checkpoint_acked = m_outbox.acked();
        m_checkpoint_digest = m_carrier.lvars().digest();
    }

  private:
    /// What a rule emitted while it ran: a board's requests, kept until it is applied.
    struct Staged final : bayou::Effects {
        struct Request {
            std::uint8_t type = 0;
            std::uint8_t words = 0;
            std::array<std::uint32_t, Messages::max_words> data{};
        };

        std::size_t count = 0;
        std::array<Request, Outbox::capacity> requests{};
        bool overflow = false;

        void reset() {
            count = 0;
            overflow = false;
        }

        void request(std::uint32_t type, std::span<const std::uint32_t> data) override {
            if (count == requests.size() || data.size() > Messages::max_words) {
                overflow = true;
                return;
            }

            auto& out = requests[count++];
            out.type = static_cast<std::uint8_t>(type);
            out.words = static_cast<std::uint8_t>(data.size());
            std::copy(data.begin(), data.end(), out.data.begin());
        }

        void notify(std::uint32_t, std::span<const std::uint32_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    /// What a board answers while it creates an event: what it has heard.
    struct Live final : bayou::Reads {
        const LocalPlay& play;
        std::uint64_t now;

        Live(const LocalPlay& owner, std::uint64_t local_ms) : play(owner), now(local_ms) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto& table = play.m_carrier.lvars();
            const auto index = table.slot_of(code, slot);
            return index ? table.value(*index) : 0;
        }

        std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code) const override {
            return play.m_carrier.aggregate(aggregate, code, now);
        }
    };

    /// What a replaying board answers: a threshold that held stays true; recorded reads come from the record.
    struct Replayed final : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0xffffffffu;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }
    };

    Game& m_game;
    LocalLog m_log;
    StateCarrier& m_carrier;
    Outbox& m_outbox;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    State m_state{};
    std::uint32_t m_sequence = 1;
    std::uint32_t m_notices = 0;
    LocalLog::Checkpoint m_checkpoint{};
    std::uint32_t m_checkpoint_acked = 0; ///< Requests acknowledged as of the last checkpoint.
    std::uint32_t m_checkpoint_digest = 0;
    std::uint64_t m_checkpoint_ms = 0;
    std::array<std::uint32_t, Game::record_words> m_words{};
    Staged m_staged{}; ///< Reused: one record's requests while it runs.

    std::size_t words() const {
        return m_game.field_count() + m_game.component_count();
    }

    bayou::ExecutionContext context() const {
        return {.id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = m_sequence},
                .epoch = m_run,
                .origin_identity = m_owner,
                .owner_identity = m_owner};
    }

    /**
     * Whether one more request can be made. The outbox holds 8; and after a restart the journal knows only the acks
     * of its last checkpoint, so a checkpoint is written first when the journal would know of more than 8 unacked.
     */
    bool room(std::size_t requests) {
        if (m_outbox.requests().size() + requests > Outbox::capacity)
            return false;

        if (m_outbox.made() + requests - m_checkpoint_acked > Outbox::capacity)
            checkpoint();

        return true;
    }

    /// Runs the class's reaction to a notice, if any, on `candidate`; what it sends is in `m_staged`.
    void react(State& candidate, std::uint8_t type, std::span<const std::uint32_t> data, std::uint32_t game_time,
               const bayou::Reads& reads) {
        m_staged.reset();
        const auto reaction = m_game.reaction(type, data, game_time, m_words);

        if (!reaction)
            return;

        if (m_game.execute(candidate, *reaction, context(), reads, m_staged) != Game::Outcome::Applied ||
            m_staged.overflow) {
            candidate = m_state;
            m_staged.reset();
        }
    }

    Result play(const Game::Call& call, Live& reads) {
        auto candidate = m_state;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            return Result::Refused;

        if (m_staged.count && !room(m_staged.count))
            return Result::Full;

        if (!journal(LocalLog::Event{.code = static_cast<std::uint8_t>(call.code), .words = call.words}))
            return Result::Full;

        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// Journals a record durably; when the log is full, checkpoints and tries once more.
    template <class Record> bool journal(const Record& record) {
        try {
            m_log.append(record);
            return true;
        } catch (const BayouJournal::CapacityError&) {
        }

        checkpoint();

        try {
            m_log.append(record);
            return true;
        } catch (const BayouJournal::CapacityError&) {
            return false;
        }
    }

    void commit(const State& candidate) {
        m_state = candidate;
        push();
        publish();

        if (m_log.records() >= checkpoint_records)
            checkpoint();
    }

    /// Gives the carrier this board's own LVar components and its beacon.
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

        std::array<StateFrame::Value, LocalLog::state_words> beacon{};
        std::size_t count = 0;

        for (std::size_t i = 0; i < words(); ++i) {
            if (neighborhood(i))
                beacon[count++] = {.index = static_cast<std::uint8_t>(i), .value = m_state[i]};
        }

        m_carrier.beacon(beacon_sequence(), std::span(beacon).first(count));
    }

    /**
     * The beacon's sequence: events plus notices applied, so it grows with every change, a reaction's included. Both
     * counts come back from the journal, so a restarted board beacons where it left off, never lower.
     */
    std::uint32_t beacon_sequence() const {
        return m_sequence + m_notices;
    }

    /// Whether state word `index` is a neighborhood field or a neighborhood LVar's own component.
    bool neighborhood(std::size_t index) const {
        if (index < m_game.field_count())
            return m_game.field(index).scope == bayou::FieldScope::Neighborhood;

        const auto code = m_game.component(index - m_game.field_count()).code;

        for (std::size_t i = 0; i < m_game.target_count(); ++i) {
            if (m_game.target(i).code == code)
                return m_game.target(i).scope == bayou::FieldScope::Neighborhood;
        }

        return false;
    }

    void restore() {
        if (m_checkpoint.state_count != words())
            throw std::runtime_error("mini checkpoint does not match the class");

        m_state = {};
        std::copy(m_checkpoint.state.begin(), m_checkpoint.state.begin() + words(), m_state.begin());
        m_sequence = m_checkpoint.next_sequence;
        m_notices = m_checkpoint.notices;
        m_carrier.open(m_run, m_owner);

        for (std::size_t i = 0; i < m_checkpoint.lvar_count; ++i)
            m_carrier.contribute(m_checkpoint.lvars[i]);

        m_outbox.open(m_run, m_owner, m_checkpoint.made, m_checkpoint.acked);

        for (std::size_t i = 0; i < m_checkpoint.outbox_count; ++i)
            m_outbox.restore(m_checkpoint.outbox[i]);

        m_checkpoint_acked = m_checkpoint.acked;
    }

    void replay(const LocalLog::Event& event) {
        Replayed reads;
        const Game::Call call{.entry = Game::Entry::Event, .code = event.code, .words = event.words};
        m_staged.reset();

        if (m_game.execute(m_state, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            throw std::runtime_error("a journaled event no longer applies");

        ++m_sequence;
        push();
    }

    void replay(const LocalLog::Notice& notice) {
        if (notice.number != m_notices + 1)
            throw std::runtime_error("a journaled notice is out of order");

        Replayed reads;
        auto candidate = m_state;
        react(candidate, notice.type, notice.data, notice.game_time, reads);
        m_state = candidate;
        m_notices = notice.number;
        push();
    }

    /// Hands the staged requests to the outbox; `room` made sure they fit.
    void push() {
        for (std::size_t i = 0; i < m_staged.count; ++i) {
            const auto& request = m_staged.requests[i];

            if (!m_outbox.push(request.type, std::span(request.data).first(request.words)))
                throw std::runtime_error("requests overflow the outbox");
        }

        m_staged.reset();
    }
};

} // namespace bricks::tet::mini
