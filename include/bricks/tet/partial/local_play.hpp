#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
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
 * See tet/docs/partial-root-games.md#local-state-and-journal.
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

    BasicLocalPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_outbox(outbox) {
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
        recover();
        publish();
    }

    /// Hardware input through the class's device adapter.
    Result input(const std::string& event, bayou::DeviceTime time) {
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
    Result due(bayou::DeviceTime time) {
        Live reads(*this, time.now);
        const auto call = m_game.due(m_state, time.game, reads, m_words);

        if (!call)
            return Result::Ignored;

        return play(*call, reads);
    }

    /// Notice `number` with its type and data, applied at the device's game time; only the next one is taken.
    Result notice(std::uint32_t number, std::uint8_t type, std::span<const std::uint32_t> data,
                  bayou::DeviceTime time) {
        if (number != m_notices + 1)
            return Result::Ignored;

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        Live reads(*this, time.now);
        react(candidate, type, data, time.game, reads);

        // A reaction whose requests find the outbox full waits with its notice, so replay meets the same outcome.
        if (!room(m_staged.count))
            return Result::Full;

        LocalRecords::Bytes bytes;
        const LocalRecords::Notice record{.number = number, .type = type, .game_time = time.game, .data = data};

        if (!journal(LocalRecords::encode(record, bytes)))
            return Result::Full;

        ++m_notices;
        commit(candidate);
        return Result::Applied;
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

    /// What a device answers while it creates an event: what it has heard.
    struct Live final : bayou::Reads {
        const BasicLocalPlay& play;
        std::uint64_t now;

        Live(const BasicLocalPlay& owner, std::uint64_t local_ms) : play(owner), now(local_ms) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto& table = play.m_carrier.lvars();
            const auto index = table.slot_of(code, slot);
            return index ? table.value(*index) : 0;
        }

        std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code) const override {
            return play.m_carrier.aggregate(aggregate, code, now);
        }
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

    std::size_t words() const {
        return m_game.field_count() + m_game.component_count();
    }

    bayou::ExecutionContext context() const {
        return {.id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = m_sequence},
                .epoch = m_run,
                .origin_identity = m_owner,
                .owner_identity = m_owner};
    }

    /// Whether `requests` more fit the outbox's 8 unacknowledged; after a restart the journal holds the same count.
    bool room(std::size_t requests) const {
        return m_outbox.requests().size() + requests <= Outbox::capacity;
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

        if (!journal(LocalRecords::encode(record, bytes)))
            return Result::Full;

        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /**
     * Journals an `E` or `N` record durably, reserving room in the next sector for its requests' `R` records, so a
     * record whose requests would not fit is refused whole. A refusal leaves flash unchanged and the device full.
     */
    bool journal(std::span<const std::uint8_t> bytes) {
        std::size_t reserve = 0;

        for (std::size_t i = 0; i < m_staged.count; ++i)
            reserve += LocalRecords::max_request_bytes - Outbox::max_data_bytes + m_staged.requests[i].bytes + 3;

        if (!m_journal.append(bytes, false, std::min(reserve, m_journal.max_record_size()))) {
            m_full = true;
            return false;
        }

        ++m_since;
        return true;
    }

    void commit(const State& candidate) {
        m_state = candidate;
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
                else
                    throw std::runtime_error("an unknown record in a device's journal");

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
        boot.made = snapshot.made;
    }

    void replay(const LocalRecords::Event& event, Boot& boot) {
        Replayed reads;
        const Game::Call call{.entry = Game::Entry::Event, .code = event.code, .words = event.words};
        m_staged.reset();

        if (m_game.execute(m_state, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            throw std::runtime_error("a journaled event no longer applies");

        ++m_sequence;
        made(boot);
    }

    void replay(const LocalRecords::Notice& notice, Boot& boot) {
        if (notice.number != m_notices + 1)
            throw std::runtime_error("a journaled notice is out of order");

        Replayed reads;
        auto candidate = m_state;
        react(candidate, notice.type, notice.data, notice.game_time, reads);
        m_state = candidate;
        m_notices = notice.number;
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
