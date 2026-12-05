#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's own play in a game with a partial root: its class runs against a plain word state, journaled in the
 * device journal.
 *
 * An input goes device adapter → record → guard and action on a copy → `E` record (durable) → state, each request as an
 * `R` record pushed to be synced and then to the `Outbox`, its own LVar components and beacon to the `StateCarrier`. A
 * notice applied in order is an `N` record, then the class's reaction, if any. A small `P` snapshot follows every 256
 * records. After a restart the newest snapshot and the records after it are replayed through the same class, never the
 * device adapter; LVar thresholds then read as held, since a threshold that held stays true. The beacon's sequence
 * counts events and notices, so neighbours take a reaction's change as news. No `Replica`, window, seals or commits.
 * A neighbor binding binds the nearest matching neighbor of the carrier's table when an event is made, and `meet` makes
 * the class's `onEnter` and `onLeave` events. `tick` makes its ticks at their exact periods of game time. An event that
 * reads physical state polls the device adapter's poll function first, unless the hardware's version says nothing
 * changed since the last poll, and records what it read. Consecutive periods whose tick firings the verifier allows to
 * merge, with the same recorded words and no outward effect, are applied in RAM and journaled as one `C` record when
 * the run closes: before any other record, at the clock save (`save`), at a pause, at the ticks' merge bound, or when
 * a period differs. See tet/docs/partial-root-games.md#local-state-and-journal and
 * tet/docs/neighborhood-interactions.md.
 */
template <chronicler::Journal Log> class BasicLocalPlay {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;
    using Outbox = BasicOutbox<Log>;

    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Applied: journaled and applied. Refused: the guard or the record is invalid. Full: the journal or outbox is full
    /// (`full()` tells the journal), try later. Ignored: a notice out of order, or no event due.
    enum class Result : std::uint8_t { Applied, Refused, Full, Ignored };

    /// A `P` snapshot follows this many game records.
    static constexpr std::size_t snapshot_records = 256;

    /**
     * The game time at device clock `local_ms`, a moment already past: when a neighbor was last heard
     * (`Device::game_time_at`). Without it, that is the event's game time less how long ago it was heard, which counts
     * a pause in between as play.
     */
    std::function<std::uint32_t(std::uint64_t local_ms)> game_time;

    /// The hardware the poll function reads, and whose version says when to poll again; null without one, when an
    /// event that reads physical state is refused.
    const Sensors* sensors = nullptr;

    /**
     * The session clock a `C` record carries when it closes at device clock `local_ms`, which counts as the clock save
     * (`Device::carried`); 0 if unknown. Without it a `C` carries 0.
     */
    std::function<std::uint32_t(std::uint64_t local_ms)> clock;

    /// Whether tick firings may merge; without, each firing is its own `E` record, as tests compare.
    bool merging = true;

    std::size_t _polls = 0; ///< Calls of the poll function, for tests.

    BasicLocalPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_outbox(outbox), m_triggers(game.triggers()),
          m_members(m_triggers.size()), m_ticks(game.ticks()), m_next(m_ticks.size()) {
        if (game.abi() != 2 || game.field_count() + game.component_count() > LocalRecords::state_words)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    /**
     * Starts this device's play in `run` as `owner`, from the journal's current run (whose `S` is durable): replays its
     * records, or starts from the class's initial state. Opens the carrier and the outbox, which then holds the run's
     * unsynced requests. It may run again, as `RootPlay::open` and `NoticeFeed`'s do: everything is rebuilt from the
     * journal's current run, the same run (the same play) or a new one after a session switch (a fresh play).
     */
    void open(std::uint32_t run, std::uint32_t owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_state = m_game.initial(setup, external);
        m_sequence = 1;
        m_notices = 0;
        m_since = 0;
        m_replayed = 0;
        m_full = false;
        m_bound.fill(0);
        m_polled.reset();
        m_merge.reset();
        m_saved_clock = 0;
        std::fill(m_next.begin(), m_next.end(), 0);
        ++m_control_version;

        for (auto& members : m_members)
            members.clear();

        recover();
        publish();
    }

    /// Hardware input through the class's device adapter.
    Result input(const std::string& event, bayou::DeviceTime time) {
        Live reads(*this, time);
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
    Result due(bayou::DeviceTime time) {
        Live reads(*this, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.due(m_state, time.game, reads, m_words);
        } catch (const std::runtime_error&) {
            return Result::Refused; // A failed poll.
        }

        if (!call)
            return Result::Ignored;

        return play(*call, reads);
    }

    /**
     * The ticks whose period has come by `time.game`, each made at its period's exact game time, in order of those
     * times and then of code. A tick that missed several periods (the device was busy) fires once, at the latest; the
     * first period after a boot or a new run is the first after the game time then, so periods that passed while the
     * device was off are not made up. A firing whose guard is false, or whose poll fails, is not journaled and waits
     * for the next period. The firings of one period merge into the open run, or open one, when they may
     * (`merge`); otherwise each is its own event. Call it only while the run is active. Returns the firings applied.
     */
    std::size_t tick(bayou::DeviceTime time) {
        std::vector<std::pair<std::uint64_t, std::size_t>> due;

        for (std::size_t i = 0; i < m_ticks.size(); ++i) {
            const auto period = std::uint64_t{m_ticks[i].period};
            const auto at = time.game / period * period;

            if (m_next[i] == 0)
                m_next[i] = at + period;

            if (m_next[i] > time.game)
                continue;

            due.emplace_back(at, i);
            m_next[i] = at + period;
        }

        std::sort(due.begin(), due.end());
        std::size_t applied = 0;

        for (std::size_t first = 0, last = 0; first < due.size(); first = last) {
            while (last < due.size() && due[last].first == due[first].first)
                ++last;

            applied += fire(std::span(due).subspan(first, last - first), time.now);
        }

        return applied;
    }

    /// Notice `number` with its type and data, applied at the device's game time; only the next one is taken.
    Result notice(std::uint32_t number, std::uint8_t type, std::span<const std::uint32_t> data,
                  bayou::DeviceTime time) {
        if (number != m_notices + 1)
            return Result::Ignored;

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        Live reads(*this, time);
        const auto words = react(candidate, type, data, time.game, &reads);

        // A reaction whose requests find the outbox full waits with its notice, so replay meets the same outcome.
        if (!room(m_staged.count))
            return Result::Full;

        LocalRecords::Bytes bytes;
        const LocalRecords::Notice record{.number = number, .type = type, .game_time = time.game, .data = words};

        if (!journal(LocalRecords::encode(record, bytes), time.now))
            return Result::Full;

        ++m_notices;
        commit(candidate);
        return Result::Applied;
    }

    /**
     * Makes the `onEnter` and `onLeave` events of the neighbors that entered or left a binding of one since the last
     * call: a neighbor is in a binding while it is present, at most the binding's range away and its advertised values
     * pass the binding's `where`. Each change is its event, made for that neighbor, in the order found; an event whose
     * guard is false, or that finds the journal full, is not tried again for the same change. Call it only while the
     * run is active: a change during a pause is found at the first call after it, so a neighbor still there is entered
     * then and nothing fires late. `resumed` says the run was paused since the last call: a neighbor in a binding that
     * left and came back meanwhile is then the same visit, not a leave and an enter.
     */
    void meet(bayou::DeviceTime time, bool resumed = false) {
        const auto& table = m_carrier.neighborhood();

        for (std::size_t t = 0; t < m_triggers.size(); ++t) {
            const auto& trigger = m_triggers[t];
            auto& members = m_members[t];
            std::vector<std::uint32_t> left;

            // Leaving: no longer in the binding, or entered again since (the table dropped it, or it left unnoticed).
            std::erase_if(members, [&](Member& member) {
                const auto* neighbor = table.find(member.owner);
                const auto in = neighbor && matches(*neighbor, trigger.query, time.now);

                if (in && (neighbor->visit == member.visit || resumed)) {
                    member.visit = neighbor->visit;
                    return false;
                }

                left.push_back(member.owner);
                return true;
            });

            for (const auto owner : left) {
                if (trigger.kind == Game::Encounter::Leave)
                    encounter(trigger.code, owner, time);
            }

            for (const auto& neighbor : table.neighbors()) {
                const auto known = std::any_of(members.begin(), members.end(),
                                               [&](const Member& member) { return member.owner == neighbor.owner; });

                if (known || !matches(neighbor, trigger.query, time.now))
                    continue;

                members.push_back({.owner = neighbor.owner, .visit = neighbor.visit});

                if (trigger.kind == Game::Encounter::Enter)
                    encounter(trigger.code, neighbor.owner, time);
            }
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

    /// Whether the journal refused a record: the device takes no input until a new run; for `Node::problem()`.
    bool full() const {
        return m_full;
    }

    /// Events and notices the last `open` replayed through the class.
    std::size_t replayed() const {
        return m_replayed;
    }

    /// The game time of tick `code`'s next period, or 0 before the first `tick` call or for no tick.
    std::uint64_t next_tick(std::uint32_t code) const {
        for (std::size_t i = 0; i < m_ticks.size(); ++i) {
            if (m_ticks[i].code == code)
                return m_next[i];
        }

        return 0;
    }

    /// The physical version: the hardware's count of `update()` calls, 0 without hardware. Tick merging (not built)
    /// compares it; see tet/docs/neighborhood-interactions.md#what-a-firing-depends-on-and-its-versions.
    std::uint32_t physical_version() const {
        return sensors ? sensors->version() : 0;
    }

    /// The neighbor table's version for neighbors of class `class_index` at `now` (`Neighborhood::version`).
    std::uint32_t neighbor_version(std::size_t class_index, std::uint64_t now) {
        return m_carrier.neighbor_version(class_index, now);
    }

    /// The own-state version: it grows with every record applied, an event's or a notice's, replayed ones included.
    std::uint32_t state_version() const {
        return m_state_version;
    }

    /// The run-control version: it grows when the run opens, pauses and resumes (`control`).
    std::uint32_t control_version() const {
        return m_control_version;
    }

    /// The run paused or resumed at device clock `now`: the open run closes first.
    void control(std::uint64_t now) {
        close(now);
        ++m_control_version;
    }

    /**
     * The clock save is due at device clock `now`: the open run closes, and true if its `C` record carried the clock,
     * which is then the save. A run of one period is journaled as its `E` records instead, which carry no clock.
     */
    bool save(std::uint64_t now) {
        return close(now);
    }

    /// The firings held in the open run, applied but not yet journaled.
    std::size_t merged() const {
        return m_merge ? m_merge->count * m_merge->firings.size() : 0;
    }

    /// The newest clock a `C` record of this run carried, 0 if none: `Device::recovered_time` takes it at boot.
    std::uint32_t saved_clock() const {
        return m_saved_clock;
    }

  private:
    /// What a rule emitted while it ran: a device's requests, kept until it is applied.
    struct Staged final : bayou::Effects {
        std::size_t count = 0;
        std::array<typename Outbox::Request, Outbox::capacity> requests{};
        bool overflow = false;

        void reset() {
            count = 0;
            overflow = false;
        }

        void request(std::uint32_t type, std::span<const std::uint32_t> data) override {
            const auto made = type < 256 ? Outbox::Request::make(static_cast<std::uint8_t>(type), data) : std::nullopt;

            if (count == requests.size() || !made) {
                overflow = true;
                return;
            }

            requests[count++] = *made;
        }

        void notify(std::uint32_t, std::span<const std::uint32_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    /// What a device answers while it creates an event: what it has heard. A binding keeps the neighbor it bound last
    /// among the nearest.
    struct Live final : bayou::Reads {
        BasicLocalPlay& play;
        bayou::DeviceTime time;

        Live(BasicLocalPlay& owner, bayou::DeviceTime device_time) : play(owner), time(device_time) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto& table = play.m_carrier.lvars();
            const auto index = table.slot_of(code, slot);
            return index ? table.value(*index) : 0;
        }

        std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code) const override {
            return play.m_carrier.aggregate(aggregate, code, time.now);
        }

        std::uint32_t neighbor(const bayou::NeighborQuery& query) const override {
            const auto& table = play.m_carrier.neighborhood();
            auto& bound = play.m_bound.at(query.binding);
            const auto matches = [&](const Neighborhood::Neighbor& neighbor) { return passes(table, neighbor, query); };
            const auto* found =
                table.nearest(query.class_index, static_cast<Distance>(query.range), matches, bound, time.now);

            bound = found ? found->owner : 0;
            return bound;
        }

        std::uint32_t neighbor_value(std::uint32_t owner, std::uint32_t code, std::uint32_t absent) const override {
            const auto& table = play.m_carrier.neighborhood();
            const auto* neighbor = table.find(owner);
            return neighbor ? table.value(*neighbor, code).value_or(absent) : absent;
        }

        std::optional<std::uint32_t> heard(std::uint32_t owner) const override {
            const auto* neighbor = play.m_carrier.neighborhood().find(owner);

            if (!neighbor)
                return std::nullopt;

            return game_time(neighbor->heard_ms);
        }

        std::optional<std::uint32_t> heard(bayou::Observation, std::uint32_t code) const override {
            const auto oldest = play.m_carrier.neighborhood().oldest(code, time.now);

            if (!oldest)
                return std::nullopt;

            return game_time(*oldest);
        }

        std::uint32_t physical(std::uint32_t index) const override {
            return play.polled(index, time.now);
        }

        /// Device clock `local_ms`, not after now, in game time.
        std::uint32_t game_time(std::uint64_t local_ms) const {
            if (play.game_time)
                return std::min(play.game_time(local_ms), time.game);

            return time.game - static_cast<std::uint32_t>(
                                   std::min<std::uint64_t>(time.now - std::min(local_ms, time.now), time.game));
        }
    };

    /// One firing of an open run: its tick's code and recorded words.
    struct Firing {
        std::uint8_t code = 0;
        std::vector<std::uint32_t> words{};

        bool operator==(const Firing&) const = default;
    };

    /// An open run of merged periods: applied to the state, journaled as one `C` record when it closes.
    struct Merge {
        std::uint64_t first = 0; ///< Game time of its first period.
        std::uint32_t period = 0;
        std::uint32_t span = 0;  ///< The longest game time it may span: the least `max_merge` of its ticks.
        std::uint32_t count = 0; ///< Periods merged.
        std::uint32_t state_version = 0;
        std::uint32_t control_version = 0;
        std::vector<Firing> firings{}; ///< One period's firings, in order.
    };

    /// A neighbor in an `onEnter` or `onLeave` binding, and which time it entered.
    struct Member {
        std::uint32_t owner = 0;
        std::uint16_t visit = 0;
    };

    /// What a replaying device answers: a threshold that held stays true; recorded reads come from the record.
    struct Replayed final : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0xffffffffu;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }
    };

    /// What boot learns besides the state: requests made, and the requests the outbox holds again.
    struct Boot {
        std::optional<std::size_t> first_unsynced;        ///< Index of the run's oldest unacknowledged `R`.
        std::uint32_t made = 0;                           ///< Requests made, as replay counts them.
        std::vector<typename Outbox::Request> unsynced{}; ///< `R` records from `first_unsynced` on.
        std::vector<typename Outbox::Request> pending{};  ///< Requests replay made whose `R` record is not seen yet.
    };

    Game& m_game;
    DeviceJournal& m_journal;
    StateCarrier& m_carrier;
    Outbox& m_outbox;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    State m_state{};
    std::uint32_t m_sequence = 1;
    std::uint32_t m_notices = 0;
    std::size_t m_since = 0;    ///< Game records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Events and notices the last open replayed.
    bool m_full = false;
    std::array<std::uint32_t, Game::record_words> m_words{};
    Staged m_staged{}; ///< Reused: one record's requests while it runs.
    std::vector<typename Game::Trigger> m_triggers; ///< The class's `onEnter` and `onLeave` events.
    std::vector<std::vector<Member>> m_members;     ///< By trigger: the neighbors in its binding.
    std::array<std::uint32_t, bayou::device_limits::captures> m_bound{}; ///< By binding: the neighbor it bound last.
    std::vector<typename Game::Tick> m_ticks;                            ///< The class's ticks.
    std::vector<std::uint64_t> m_next;                    ///< By tick: its next period's game time, 0 until known.
    std::array<std::uint32_t, bayou::device_limits::fields> m_physical{}; ///< The physical values last polled.
    std::optional<std::uint32_t> m_polled;                ///< The hardware's version at the last poll, if any.
    std::uint32_t m_state_version = 0; ///< Records applied, not counting the firings of a run.
    std::uint32_t m_control_version = 0;
    std::optional<Merge> m_merge;     ///< The open run of merged tick firings, if any.
    std::uint32_t m_saved_clock = 0;  ///< The newest clock a `C` record carried.

    /// Physical field `index` for an event made at `now`: polled first unless the hardware's version is the one of the
    /// last poll. @throws std::runtime_error If there is no hardware or the poll function fails.
    std::uint32_t polled(std::uint32_t index, std::uint64_t now) {
        if (!sensors)
            throw std::runtime_error("no hardware to poll");

        const auto version = sensors->version();

        if (m_polled != version) {
            m_polled.reset();
            m_game.poll(now, *sensors, m_physical);
            m_polled = version;
            ++_polls;
        }

        return m_physical.at(index);
    }

    /// Whether `neighbor` passes the `where` tests of `query`.
    static bool passes(const Neighborhood& table, const Neighborhood::Neighbor& neighbor,
                       const bayou::NeighborQuery& query) {
        return std::all_of(query.where.begin(), query.where.end(), [&](const bayou::NeighborCondition& test) {
            const auto value = table.value(neighbor, test.code);
            return value && *value >= test.min && *value <= test.max;
        });
    }

    /// Whether `neighbor` is in the binding `query` at `now`: of its class, present, close enough and passing `where`.
    bool matches(const Neighborhood::Neighbor& neighbor, const bayou::NeighborQuery& query, std::uint64_t now) const {
        const auto& table = m_carrier.neighborhood();

        return neighbor.class_index == query.class_index && neighbor.distance <= static_cast<Distance>(query.range) &&
               table.present(neighbor, now) && passes(table, neighbor, query);
    }

    /// Makes `onEnter` or `onLeave` event `code` for neighbor `owner`.
    void encounter(std::uint32_t code, std::uint32_t owner, bayou::DeviceTime time) {
        Live reads(*this, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.encounter(code, owner, m_state, time.game, reads, m_words);
        } catch (const std::runtime_error&) {
            return; // A failed poll: refused, like a false guard.
        }

        if (call)
            play(*call, reads);
    }

    std::size_t words() const {
        return m_game.field_count() + m_game.component_count();
    }

    /// The context of the event with sequence `ahead` after the next.
    bayou::ExecutionContext context(std::uint32_t ahead = 0) const {
        return {.id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = m_sequence + ahead},
                .epoch = m_run,
                .origin_identity = m_owner,
                .owner_identity = m_owner};
    }

    /// Whether `requests` more fit the outbox's 8 unacknowledged; after a restart the journal holds the same count.
    bool room(std::size_t requests) const {
        return m_outbox.requests().size() + requests <= Outbox::capacity;
    }

    /**
     * Runs the class's reaction to a notice, if any, on `candidate`; what it sends is in `m_staged`. Applying one
     * (`live` reads), `words` are the notice's data and the reaction polls for the physical values it reads; replaying
     * one, `words` are the `N` record's, data then those values. Returns the words the `N` record holds: the data alone
     * when the class does not react or its poll failed (the reaction is then skipped, on replay too).
     */
    std::span<const std::uint32_t> react(State& candidate, std::uint8_t type, std::span<const std::uint32_t> words,
                                         std::uint32_t game_time, const bayou::Reads* live) {
        m_staged.reset();
        std::optional<Game::Call> reaction;

        try {
            reaction = m_game.reaction(type, words, game_time, m_words, live);
        } catch (const std::runtime_error&) {
            return words;
        }

        if (!reaction)
            return words;

        const Replayed replayed{};

        if (m_game.execute(candidate, *reaction, context(), live ? *live : replayed, m_staged) !=
                Game::Outcome::Applied ||
            m_staged.overflow) {
            candidate = m_state;
            m_staged.reset();
        }

        return m_game.inputs(*reaction);
    }

    Result play(const Game::Call& call, Live& reads) {
        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            return Result::Refused;

        if (!room(m_staged.count))
            return Result::Full;

        LocalRecords::Bytes bytes;
        const LocalRecords::Event record{.code = static_cast<std::uint8_t>(call.code), .words = call.words};

        if (!journal(LocalRecords::encode(record, bytes), reads.time.now))
            return Result::Full;

        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /**
     * The ticks of `group`, all due at one period's game time: merged when they may (`merge`), else each made as its
     * own event, as when nothing merges. Returns the firings applied.
     */
    std::size_t fire(std::span<const std::pair<std::uint64_t, std::size_t>> group, std::uint64_t now) {
        const bayou::DeviceTime time{.now = now, .game = static_cast<std::uint32_t>(group.front().first)};

        if (merging && !m_full) {
            if (const auto merged = merge(group, time))
                return *merged;
        }

        std::size_t applied = 0;

        for (const auto& [at, i] : group) {
            Live reads(*this, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(m_ticks[i].code, m_state, time.game, reads, m_words);
            } catch (const std::runtime_error&) {
                continue;
            }

            if (call && play(*call, reads) == Result::Applied)
                ++applied;
        }

        return applied;
    }

    /**
     * Plays one period's ticks in RAM (tet/docs/neighborhood-interactions.md#the-rule). The firings that apply extend
     * the open run when they are the run's next period, with its firings and recorded words, its versions unchanged and
     * within its merge bound; otherwise the open run closes and they open a new one. Nothing if a firing that applies
     * may not merge: the verifier did not allow it, it makes requests, contributes to an LVar or changes an advertised
     * value, its ticks' periods differ, or the run would not fit one record. Its firings are then made as events.
     * Returns the firings applied.
     */
    std::optional<std::size_t> merge(std::span<const std::pair<std::uint64_t, std::size_t>> group,
                                     bayou::DeviceTime time) {
        auto candidate = m_state;
        std::vector<Firing> firings;
        std::uint32_t period = 0;
        std::uint32_t span = UINT32_MAX;

        for (const auto& [at, i] : group) {
            const auto& tick = m_ticks[i];
            Live reads(*this, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(tick.code, candidate, time.game, reads, m_words);
            } catch (const std::runtime_error&) {
                continue;
            }

            if (!call)
                continue;

            auto after = candidate;
            m_staged.reset();

            // Refused, by its guard or its action's arithmetic: not in this period, as it would not be journaled.
            if (m_game.execute(after, *call, context(static_cast<std::uint32_t>(firings.size())), reads, m_staged) !=
                    Game::Outcome::Applied ||
                m_staged.overflow)
                continue;

            const auto alone = !tick.mergeable || m_staged.count != 0 || outward(candidate, after) ||
                               (period != 0 && tick.period != period);
            m_staged.reset();

            if (alone)
                return std::nullopt;

            candidate = after;
            period = tick.period;
            span = std::min(span, tick.max_merge);
            firings.push_back({.code = static_cast<std::uint8_t>(call->code),
                               .words = std::vector<std::uint32_t>(call->words.begin(), call->words.end())});
        }

        if (firings.empty())
            return 0;

        const auto extends = m_merge && m_merge->firings == firings && m_merge->period == period &&
                             time.game == m_merge->first + std::uint64_t{m_merge->count} * period &&
                             std::uint64_t{m_merge->count + 1} * period <= m_merge->span &&
                             m_merge->state_version == m_state_version &&
                             m_merge->control_version == m_control_version;

        if (!extends) {
            close(time.now);

            if (m_full)
                return 0;

            if (!fits(firings))
                return std::nullopt;

            m_merge = Merge{.first = time.game,
                            .period = period,
                            .span = span,
                            .state_version = m_state_version,
                            .control_version = m_control_version,
                            .firings = std::move(firings)};
        }

        ++m_merge->count;
        m_state = candidate;
        m_sequence += static_cast<std::uint32_t>(m_merge->firings.size());
        return m_merge->firings.size();
    }

    /// Whether going from `before` to `after` reaches beyond the device: an advertised value or an LVar component.
    bool outward(const State& before, const State& after) const {
        for (std::size_t i = 0; i < words(); ++i) {
            if (before[i] != after[i] && (i >= m_game.field_count() || neighborhood(i)))
                return true;
        }

        return false;
    }

    /// Whether a run of `firings` fits one `C` record, whatever its clock and count.
    static bool fits(const std::vector<Firing>& firings) {
        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : firings)
            view.push_back({.code = firing.code, .words = firing.words});

        LocalRecords::Bytes bytes;
        return LocalRecords::encode(LocalRecords::Run{.clock = UINT32_MAX, .count = UINT32_MAX, .firings = view}, bytes)
            .has_value();
    }

    /**
     * Journals the open run, if any, at device clock `now`: one `C` record carrying the clock, or for a run of one
     * period its firings' `E` records. True if a `C` carried a clock. A refusal leaves the device full; the run's
     * firings stay applied in RAM, as nothing more is journaled until a new run.
     */
    bool close(std::uint64_t now) {
        if (!m_merge)
            return false;

        const auto run = std::move(*m_merge);
        m_merge.reset();
        LocalRecords::Bytes bytes;

        if (run.count == 1) {
            for (const auto& firing : run.firings) {
                if (!append(LocalRecords::encode(LocalRecords::Event{.code = firing.code, .words = firing.words}, bytes)))
                    return false;
            }

            return false;
        }

        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : run.firings)
            view.push_back({.code = firing.code, .words = firing.words});

        const auto time = clock ? clock(now) : 0;
        const auto record = LocalRecords::encode(LocalRecords::Run{.clock = time, .count = run.count, .firings = view},
                                                 bytes);

        if (!record || !append(*record))
            return false;

        m_saved_clock = std::max(m_saved_clock, time);

        if (m_since >= snapshot_records)
            snapshot();

        return time != 0;
    }

    /**
     * Journals an `E` or `N` record durably at device clock `now`, after the open run, which closes first so that the
     * journal holds what happened in order. It reserves room in the next sector for its requests' `R` records, so a
     * record whose requests would not fit is refused whole. A refusal leaves flash unchanged and the device full.
     */
    bool journal(std::span<const std::uint8_t> bytes, std::uint64_t now) {
        std::size_t reserve = 0;

        for (std::size_t i = 0; i < m_staged.count; ++i)
            reserve += LocalRecords::max_request_bytes - Outbox::max_data_bytes + m_staged.requests[i].bytes + 3;

        close(now);
        return !m_full && append(bytes, std::min(reserve, m_journal.max_record_size()));
    }

    /// Appends a game record; a refusal leaves flash unchanged and the device full.
    bool append(std::span<const std::uint8_t> bytes, std::size_t reserve = 0) {
        if (!m_journal.append(bytes, false, reserve)) {
            m_full = true;
            return false;
        }

        ++m_since;
        return true;
    }

    void commit(const State& candidate) {
        m_state = candidate;
        ++m_state_version;
        send();
        publish();

        if (m_since >= snapshot_records)
            snapshot();
    }

    /// Journals each staged request as an `R` record pushed to be synced, then hands it to the outbox.
    void send() {
        for (std::size_t i = 0; i < m_staged.count; ++i) {
            auto request = m_staged.requests[i];
            request.sequence = m_outbox.made() + 1;
            LocalRecords::Bytes bytes;
            request.handle = m_journal.append(LocalRecords::encode(request, bytes), true);

            // Reserved with its record, so this holds; if not, the request still goes out from RAM, the device is full,
            // and a restart journals it again from replay.
            if (request.handle)
                ++m_since;
            else
                m_full = true;

            if (!m_outbox.push(request))
                throw std::runtime_error("requests overflow the outbox");
        }

        m_staged.reset();
    }

    /// Writes a `P` record of the device's own play. Only a boot shortcut: one that finds no room is skipped.
    void snapshot() {
        LocalRecords::Snapshot snapshot{.next_sequence = m_sequence,
                                        .notices = m_notices,
                                        .made = m_outbox.made(),
                                        .clock = m_saved_clock,
                                        .state_count = static_cast<std::uint8_t>(words())};
        std::copy(m_state.begin(), m_state.begin() + words(), snapshot.state.begin());
        LocalRecords::Bytes bytes;

        if (m_journal.append(LocalRecords::encode(snapshot, bytes)))
            m_since = 0;
    }

    /// Gives the carrier this device's own LVar components and its beacon.
    void publish() {
        const auto& table = m_carrier.lvars();

        for (std::size_t i = 0; i < m_game.component_count(); ++i) {
            const auto component = m_game.component(i);
            const auto slot = table.slot_of(component.code, component.slot);

            if (!slot)
                continue;

            const auto shared = component.kind == bayou::LvarKind::Flag || component.kind == bayou::LvarKind::Max;
            m_carrier.contribute(
                {.owner = shared ? 0 : m_owner, .slot = *slot, .value = m_state[m_game.field_count() + i]});
        }

        std::array<StateFrame::Value, LocalRecords::state_words> beacon{};
        std::size_t count = 0;

        for (std::size_t i = 0; i < words(); ++i) {
            if (neighborhood(i))
                beacon[count++] = {.index = static_cast<std::uint8_t>(i), .value = m_state[i]};
        }

        m_carrier.beacon(beacon_sequence(), std::span(beacon).first(count));
    }

    /**
     * The beacon's sequence: events plus notices applied, so it grows with every change, a reaction's included. Both
     * counts come back from the journal, so a restarted device beacons where it left off, never lower.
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

    /**
     * Rebuilds the device from its run: newest first to the newest `P`, then forward from it, replaying events and
     * notices through the class. The outbox gets the `R` records from the oldest unsynced one on (acks are cumulative
     * and marked in order); a request replay makes whose `R` record is missing (power cut right after its event) is
     * journaled again.
     */
    void recover() {
        Boot boot{.first_unsynced = m_journal.log().get_unsynced()};
        std::optional<std::size_t> from;

        m_journal.records(
            [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] != LocalRecords::snapshot_kind) {
                    ++m_since;
                    return true;
                }

                restore(LocalRecords::snapshot(bytes), boot);
                from = index;
                return false;
            },
            DeviceJournal::Order::NewestFirst);

        const auto after = from ? *from + 1 : 0;
        const auto start = std::min(after, boot.first_unsynced.value_or(after));
        std::array<std::uint32_t, LocalRecords::max_record_bytes> words{};
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(m_ticks.size(), 1));

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (index < start)
                    return true;

                if (bytes[0] == LocalRecords::request_kind) {
                    auto request = LocalRecords::request<typename Outbox::Request>(bytes);
                    request.handle = entry.handle;
                    std::erase_if(boot.pending, [&](const auto& made) { return made.sequence <= request.sequence; });

                    if (boot.first_unsynced && index >= *boot.first_unsynced)
                        boot.unsynced.push_back(request);

                    return true;
                }

                if (index < after)
                    return true;

                if (bytes[0] == LocalRecords::event_kind)
                    replay(LocalRecords::event(bytes, words), boot);
                else if (bytes[0] == LocalRecords::notice_kind)
                    replay(LocalRecords::notice(bytes, words), boot);
                else if (bytes[0] == LocalRecords::run_kind)
                    replay(LocalRecords::run(bytes, firings, words));
                else
                    throw std::runtime_error("an unknown record in a device's journal");

                if (bytes[0] != LocalRecords::run_kind)
                    ++m_replayed;

                return true;
            });

        for (auto& request : boot.pending) {
            LocalRecords::Bytes bytes;
            request.handle = m_journal.append(LocalRecords::encode(request, bytes), true);
            m_full = m_full || !request.handle;
            boot.unsynced.push_back(request);
        }

        const auto acked = boot.unsynced.empty() ? boot.made : boot.unsynced.front().sequence - 1;
        m_outbox.open(m_run, m_owner, boot.made, acked, &m_journal);

        for (const auto& request : boot.unsynced) {
            if (!m_outbox.restore(request))
                throw std::runtime_error("the journal's unacknowledged requests do not fit the outbox");
        }
    }

    void restore(const LocalRecords::Snapshot& snapshot, Boot& boot) {
        if (snapshot.state_count != words())
            throw std::runtime_error("partial-root snapshot does not match the class");

        m_state = {};
        std::copy(snapshot.state.begin(), snapshot.state.begin() + words(), m_state.begin());
        m_sequence = snapshot.next_sequence;
        m_notices = snapshot.notices;
        m_saved_clock = snapshot.clock;
        boot.made = snapshot.made;
    }

    /// A `C` record: its periods' firings in order, each operation re-applied as it was live, clamps included.
    void replay(const LocalRecords::Run& run) {
        Replayed reads;

        for (std::uint32_t period = 0; period < run.count; ++period) {
            for (const auto& firing : run.firings) {
                const Game::Call call{.entry = Game::Entry::Event, .code = firing.code, .words = firing.words};
                m_staged.reset();

                if (m_game.execute(m_state, call, context(), reads, m_staged) != Game::Outcome::Applied ||
                    m_staged.count != 0 || m_staged.overflow)
                    throw std::runtime_error("a journaled run no longer applies");

                ++m_sequence;
                ++m_replayed;
            }
        }

        ++m_state_version;
        m_saved_clock = std::max(m_saved_clock, run.clock);
    }

    void replay(const LocalRecords::Event& event, Boot& boot) {
        Replayed reads;
        const Game::Call call{.entry = Game::Entry::Event, .code = event.code, .words = event.words};
        m_staged.reset();

        if (m_game.execute(m_state, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            throw std::runtime_error("a journaled event no longer applies");

        ++m_sequence;
        ++m_state_version;
        made(boot);
    }

    void replay(const LocalRecords::Notice& notice, Boot& boot) {
        if (notice.number != m_notices + 1)
            throw std::runtime_error("a journaled notice is out of order");

        auto candidate = m_state;
        react(candidate, notice.type, notice.data, notice.game_time, nullptr);
        m_state = candidate;
        m_notices = notice.number;
        ++m_state_version;
        made(boot);
    }

    /// Replay sends no request again: it numbers each one and keeps it until its `R` record is seen.
    void made(Boot& boot) {
        for (std::size_t i = 0; i < m_staged.count; ++i) {
            auto request = m_staged.requests[i];
            request.sequence = ++boot.made;
            boot.pending.push_back(request);
        }

        m_staged.reset();
    }
};

using LocalPlay = BasicLocalPlay<chronicler::Chronicler>;

} // namespace bricks::tet::partial
