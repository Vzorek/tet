#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"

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
 * timeline event applied in order is an `L` record, then the class's reaction, if any. A small `P` snapshot follows
 * every 256 records. After a restart the newest snapshot and the records after it are replayed through the same class,
 * never the device adapter; LVar thresholds then read as held, since a threshold that held stays true. The beacon's
 * sequence counts events and timeline events, so neighbours take a reaction's change as news. No `Replica`, window,
 * seals or commits. A neighbor binding binds the nearest matching neighbor of the carrier's table when an event is
 * made, and `meet` makes the class's `onEnter` and `onLeave` events. `tick` makes its ticks at their exact periods of
 * game time. An event that reads physical state polls the device adapter's poll function first, unless the hardware's
 * version says nothing changed since the last poll, and records what it read. Consecutive periods whose tick firings
 * the verifier allows to merge, with the same recorded words and no outward effect, are applied in RAM and journaled as
 * one `C` record when the run closes: before any other record, at the clock save (`save`), at a pause, at the ticks'
 * merge bound, or when a period differs. An event that starts a transaction reserves its legs in its own `E` record;
 * offers and answers (`exchange`, `offer`, `answer`) and give-ups (`expire`) go on while the run is paused, each step
 * journaled (`A`, `O`, `F`) before the frame that depends on it, and each side's ending is reported to the root as a
 * request of type 0 once its record is durable. See tet/docs/partial-root-games.md#local-state-and-journal and
 * tet/docs/neighborhood-interactions.md.
 */
template <chronicler::Journal Log> class BasicLocalPlay {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;
    using Outbox = BasicOutbox<Log>;

    using Game = bayou::SessionGame;
    using State = Game::State;

    /**
     * What a device's open transactions reserve in its fields, by field: units still in the field
     * that it will give (`out`), and room for units it will receive when it settles (`in`). Its own rules may not spend
     * the one or fill the other; the protocol does when it settles. Derived from the escrows (`reservations`).
     */
    struct Reserve {
        State out{};
        State in{};

        bool operator==(const Reserve&) const = default;
    };

    /// Applied: journaled and applied. Refused: the guard or the record is invalid. Full: the journal or outbox is full
    /// (`full()` tells the journal), try later. Ignored: a timeline event out of order, or no event due.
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

    /// Entries of the responder table: the devices of the setup whose classes initiate the transactions this class
    /// responds to. Set before `open`.
    std::size_t initiators = 0;

    std::size_t _polls = 0;     ///< Calls of the poll function, for tests.
    std::size_t _oversized = 0; ///< Snapshots skipped because they outgrew one record, for tests.

    BasicLocalPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_outbox(outbox), m_triggers(game.triggers()),
          m_members(m_triggers.size()), m_ticks(game.ticks()), m_next(m_ticks.size()) {
        if (game.abi() != 2 || game.field_count() + game.component_count() > LocalRecords::state_words)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    /**
     * Starts this device's play in `run` as `owner`, from the journal's current run (whose `S` is durable): replays its
     * records, or starts from the class's initial state. Opens the carrier and the outbox, which then holds the run's
     * unsynced requests. It may run again, as `RootPlay::open` does: everything is rebuilt from the
     * journal's current run, the same run (the same play) or a new one after a session switch (a fresh play).
     */
    void open(std::uint32_t run, std::uint32_t owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_state = m_game.initial(setup, external);
        m_reserved = {};
        m_sequence = 1;
        m_timeline_events = 0;
        m_since = 0;
        m_replayed = 0;
        m_full = false;
        m_bound.fill(0);
        m_polled.reset();
        m_merge.reset();
        m_saved_clock = 0;
        m_exchanges = 0;
        m_book.open(initiators);
        m_reports.clear();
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

    /// Timeline event `number` with its type and data, applied at the device's game time; only the next one is taken.
    Result timeline_event(std::uint32_t number, std::uint8_t type, std::span<const std::uint32_t> data,
                          bayou::DeviceTime time) {
        if (number != m_timeline_events + 1)
            return Result::Ignored;

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        Live reads(*this, time);
        const auto words = react(candidate, type, data, time.game, &reads);

        // A reaction whose requests find the outbox full waits with its timeline event, so replay meets the same
        // outcome.
        if (!room(m_staged.count))
            return Result::Full;

        LocalRecords::Bytes bytes;
        const LocalRecords::TimelineEvent record{.number = number, .type = type, .game_time = time.game, .data = words};

        if (!journal(LocalRecords::encode(record, bytes), time.now))
            return Result::Full;

        ++m_timeline_events;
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

    /// What the device's open transactions reserve in its fields: units still in `state()` that its own rules may not
    /// spend, and room they may not fill.
    const Reserve& reserved() const {
        return m_reserved;
    }

    /// Whether the reservations kept as records applied are those the open escrows add up to, for tests.
    bool reservations_consistent() const {
        return m_reserved == reservations();
    }

    /// The next local event's sequence.
    std::uint32_t sequence() const {
        return m_sequence;
    }

    /// Timeline events applied.
    std::uint32_t timeline_events() const {
        return m_timeline_events;
    }

    /// Whether the journal refused a record: the device takes no input until a new run; for `Node::problem()`.
    bool full() const {
        return m_full;
    }

    /// Events and timeline events the last `open` replayed through the class.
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

    /// The own-state version: it grows with every record applied, an event's or a timeline event's, replayed ones
    /// included.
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

    /**
     * An offer from neighbor `initiator`, of class `initiator_class`, heard at `time` (step 2 of
     * tet/docs/neighborhood-interactions.md#the-transaction-protocol). One for another device, of a type this class
     * does not respond to, or from another class is ignored. A duplicate gets the stored answer, an older one stale; a
     * new initiator that finds the responder table full gets busy. Otherwise the `A` record is journaled, accepted or
     * refused (late, by the rule's guard or action, without the funds for this side's legs, without room for the
     * initiator's), and on accept this side's legs are reserved, the initiator's credited and the rule's action run;
     * only then is the answer owed. Applied when an `A` record was journaled.
     */
    Result offer(std::uint32_t initiator, std::size_t initiator_class, const OfferFrame::Offer& offer,
                 bayou::DeviceTime time) {
        const auto* side = m_game.transaction(offer.type, Role::Responder);

        if (offer.responder != m_owner || initiator == m_owner || !side || side->counterpart_class != initiator_class ||
            offer.data_count != side->data_count)
            return Result::Ignored;

        if (const auto* last = m_book.last(initiator); last && offer.sequence <= last->sequence) {
            const auto kind = offer.sequence < last->sequence ? Kind::Stale
                              : last->accepted                ? Kind::Accept
                                                              : Kind::Refuse;
            m_book.owe({.counterpart = initiator, .sequence = offer.sequence, .kind = kind});
            return Result::Ignored;
        } else if ((!last && !m_book.room(time.game)) || !room(reports_owed() + 1)) {
            m_book.owe({.counterpart = initiator, .sequence = offer.sequence, .kind = Kind::Busy});
            return Result::Ignored;
        }

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        auto reserved = m_reserved;
        auto words = offer.words();
        auto verdict = Verdict::Late;

        if (offer.give_up > time.game) {
            Live reads(*this, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.respond(offer.type, offer.words(), m_words, &reads);
            } catch (const std::runtime_error&) {
                call.reset(); // A failed poll refuses, like a false guard.
            }

            if (call)
                words = call->words;

            verdict = !call || !admits(*call, reads)            ? Verdict::Refused
                      : !reserve(candidate, reserved, *side)    ? Verdict::Broke
                      : !credit(candidate, reserved, *side)     ? Verdict::NoRoom
                      : !act(candidate, reserved, *call, reads) ? Verdict::Refused
                                                                : Verdict::Accepted;
        }

        const auto accepted = verdict == Verdict::Accepted;

        // A new escrow takes a slot: the oldest open one is given up first, and the offer weighed again after it.
        if (accepted && side->gives() && m_book.full()) {
            if (!give_up(m_book.oldest(), time.now))
                return Result::Full;

            return this->offer(initiator, initiator_class, offer, time);
        }

        const LocalRecords::Answer record{.initiator = initiator,
                                          .sequence = offer.sequence,
                                          .type = offer.type,
                                          .give_up = offer.give_up,
                                          .verdict = verdict,
                                          .deadline = later(time.game, side->give_up_ms),
                                          .words = words};
        LocalRecords::Bytes bytes;
        const auto encoded = LocalRecords::encode(record, bytes);
        m_staged.reset();

        if (!encoded || !journal(*encoded, time.now))
            return Result::Full;

        answered(record, *side);

        // Queued before the commit, so no snapshot falls between the final record and its report's.
        if (!accepted || !side->gives())
            m_reports.push_back(TransactionReport::of(*side, accepted ? Ending::Settled : Ending::Refused, initiator,
                                                      offer.sequence, initiator));

        if (accepted)
            m_reserved = reserved;

        commit(accepted ? candidate : m_state);

        if (!accepted || !side->gives())
            m_book.owe(
                {.counterpart = initiator, .sequence = offer.sequence, .kind = accepted ? Kind::Accept : Kind::Refuse});

        flush();
        return Result::Applied;
    }

    /**
     * An answer from neighbor `sender` heard at `time` (steps 3 to 5). To an open offer of this device: accept settles
     * it (`O`, the responder's legs credited into the room reserved for them), refuse releases its reservations,
     * stale gives it up, busy keeps it waiting. An accept for one it closed gets the confirm again if it credited the
     * responder's legs, else abandoned. To this device's escrow as a responder: confirm closes it (`F`), abandoned
     * settles it by its mode. Applied when a record was journaled.
     */
    Result answer(std::uint32_t sender, const AnswerFrame::Answer& answer, bayou::DeviceTime time) {
        if (answer.counterpart != m_owner || sender == m_owner)
            return Result::Ignored;

        const auto responder = answer.kind == Kind::Confirm || answer.kind == Kind::Abandoned;
        const auto initiator = responder ? sender : m_owner;
        const auto* escrow = m_book.find(responder ? Role::Responder : Role::Initiator, initiator, answer.sequence);

        if (!escrow || escrow->counterpart != sender) {
            if (answer.kind == Kind::Accept) {
                const auto settled = m_book.settled(sender, answer.sequence).value_or(false);
                m_book.owe({.counterpart = sender,
                            .sequence = answer.sequence,
                            .kind = settled ? Kind::Confirm : Kind::Abandoned});
            }

            return Result::Ignored;
        }

        if (answer.kind == Kind::Busy)
            return Result::Ignored;

        if (m_full)
            return Result::Full;

        auto ending = answer.kind == Kind::Refuse ? Ending::Refused : Ending::GivenUp;

        if (answer.kind == Kind::Accept || answer.kind == Kind::Confirm)
            ending = Ending::Settled;
        else if (answer.kind == Kind::Abandoned)
            ending = Ending::Abandoned;

        return end(*escrow, ending, time.now) ? Result::Applied : Result::Full;
    }

    /// Gives up every open transaction whose give-up time has passed by `time.game`, settling its escrow by its mode
    /// (step 5). Returns how many.
    std::size_t expire(bayou::DeviceTime time) {
        std::size_t ended = 0;

        for (auto due = next_due(time.game); due && !m_full; due = next_due(time.game)) {
            if (!give_up(*due, time.now))
                break;

            ++ended;
        }

        return ended;
    }

    /**
     * Writes one `0xc6` frame of the answers owed and the accepts due again, or else one `0xc5` frame of the offers due,
     * into `output`: an offer only for the oldest open transaction with its responder, either only while the
     * counterpart is a neighbor, each sent again after 1 s, doubling to 8 s. Nothing if none is due.
     */
    std::optional<std::size_t> exchange(std::uint64_t now, std::span<std::uint8_t> output) {
        const auto limit = std::min(output.size(), frame_bytes);
        AnswerFrame answers{.run = m_run, .sender = m_owner};
        std::size_t owed = 0;

        for (const auto& answer : m_book.owed()) {
            if (answers.bytes() + AnswerFrame::bytes(answer) > limit || !answers.add(answer))
                break;

            ++owed;
        }

        for (auto& escrow : m_book.escrows()) {
            const AnswerFrame::Answer accept{
                .counterpart = escrow.initiator, .sequence = escrow.sequence, .kind = Kind::Accept};

            if (escrow.role != Role::Responder || !due(escrow, now))
                continue;

            if (answers.bytes() + AnswerFrame::bytes(accept) > limit || !answers.add(accept))
                break;

            sent(escrow, now);
        }

        if (answers.count) {
            m_book.sent(owed);
            return answers.write(output);
        }

        OfferFrame offers{.run = m_run, .sender = m_owner};

        for (auto& escrow : m_book.escrows()) {
            const OfferFrame::Offer offer{.responder = escrow.counterpart,
                                          .sequence = escrow.sequence,
                                          .type = escrow.type,
                                          .give_up = escrow.deadline,
                                          .data_count = escrow.data_count,
                                          .data = escrow.data};

            if (escrow.role != Role::Initiator || !m_book.first_with(escrow) || !due(escrow, now))
                continue;

            if (offers.bytes() + OfferFrame::bytes(offer) > limit || !offers.add(offer))
                break;

            sent(escrow, now);
        }

        return offers.count ? offers.write(output) : std::nullopt;
    }

    /// Journals the reports waiting for room in the outbox, oldest first, as `R` records pushed to be synced.
    void flush() {
        while (!m_reports.empty() && !m_full && room(1)) {
            auto request = *Outbox::Request::make(TransactionReport::type, m_reports.front().encode());
            request.sequence = m_outbox.made() + 1;
            LocalRecords::Bytes bytes;
            request.handle = m_journal.append(LocalRecords::encode(request, bytes), true);

            if (!request.handle) {
                m_full = true;
                return;
            }

            ++m_since;
            m_reports.erase(m_reports.begin());

            if (!m_outbox.push(request))
                throw std::runtime_error("a report overflows the outbox");
        }
    }

    /// This device's transaction tables.
    const Transactions& transactions() const {
        return m_book;
    }

    /// Reports of endings waiting for room in the outbox.
    std::span<const TransactionReport> reports() const {
        return m_reports;
    }

    /// `A`, `O` and `F` records applied.
    std::uint32_t exchanges() const {
        return m_exchanges;
    }

  private:
    using Role = bayou::TransactionRole;
    using Side = bayou::TransactionSide;
    using Kind = AnswerFrame::Kind;
    /// A transaction an event starts: its type, the neighbor, its data and the event's game time.
    struct Start {
        std::uint32_t type = 0;
        std::uint32_t owner = 0;
        std::uint32_t game_time = 0;
        std::uint8_t data_count = 0;
        std::array<std::uint32_t, bayou::device_limits::transaction_data_words> data{};
    };

    /// What a rule emitted while it ran: a device's requests and the transaction it starts, kept until it is applied.
    struct Staged final : bayou::Effects {
        std::size_t count = 0;
        std::array<typename Outbox::Request, Outbox::capacity> requests{};
        std::optional<Start> started;
        bool overflow = false;

        void reset() {
            count = 0;
            started.reset();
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

        void push_timeline_event(std::uint32_t, std::span<const std::uint32_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}

        /// One transaction per event: a second overflows it.
        void start(std::uint32_t type, std::uint32_t owner, std::span<const std::uint32_t> data,
                   std::uint32_t game_time) override {
            if (started || data.size() > Start{}.data.size()) {
                overflow = true;
                return;
            }

            started = Start{.type = type,
                            .owner = owner,
                            .game_time = game_time,
                            .data_count = static_cast<std::uint8_t>(data.size())};
            std::copy(data.begin(), data.end(), started->data.begin());
        }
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
        std::vector<TransactionReport> reports{};         ///< Endings replay reported whose `R` record is not seen yet.
    };

    Game& m_game;
    DeviceJournal& m_journal;
    StateCarrier& m_carrier;
    Outbox& m_outbox;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    State m_state{};
    Reserve m_reserved; ///< What its open escrows reserve (`reservations`), kept as each record applies.
    std::uint32_t m_sequence = 1;
    std::uint32_t m_timeline_events = 0;
    std::size_t m_since = 0;    ///< Game records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Events and timeline events the last open replayed.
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
    Transactions m_book;              ///< Escrows, closed and resolved transactions, answers owed.
    std::uint32_t m_exchanges = 0;    ///< `A`, `O` and `F` records applied: the beacon counts them.
    std::vector<TransactionReport> m_reports; ///< Endings to report, waiting for room in the outbox.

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
        return context(m_reserved, ahead);
    }

    /// The context of a rule run while `reserved` is reserved: units it may not spend, room it may not fill.
    bayou::ExecutionContext context(const Reserve& reserved, std::uint32_t ahead = 0) const {
        return {.id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = m_sequence + ahead},
                .epoch = m_run,
                .origin_identity = m_owner,
                .owner_identity = m_owner,
                .outgoing = std::span(reserved.out).first(m_game.field_count()),
                .incoming = std::span(reserved.in).first(m_game.field_count())};
    }

    /// Whether `requests` more fit the outbox's 8 unacknowledged; after a restart the journal holds the same count.
    bool room(std::size_t requests) const {
        return m_outbox.requests().size() + requests <= Outbox::capacity;
    }

    /**
     * Runs the class's reaction to a timeline event, if any, on `candidate`; what it sends is in `m_staged`. Applying
     * one (`live` reads), `words` are the timeline event's data and the reaction polls for the physical values it
     * reads; replaying one, `words` are the `L` record's, data then those values. Returns the words the `L` record
     * holds: the data alone when the class does not react or its poll failed (the reaction is then skipped, on replay
     * too).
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

    /**
     * Runs an event on a copy of the state and journals it. One that starts a transaction reserves its legs in the
     * same record (step 1): it is refused without a bound neighbor, the funds for its legs or room for the
     * responder's; when no escrow slot is free, the oldest open transaction is given up first and the event run again
     * on the state that left.
     */
    Result play(const Game::Call& call, Live& reads) {
        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        auto reserved = m_reserved;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            return Result::Refused;

        if (!room(m_staged.count))
            return Result::Full;

        const auto started = m_staged.started;

        if (started && !room(m_staged.count + reports_owed() + 1))
            return Result::Full;

        if (started && !escrowed(candidate, reserved, *started))
            return Result::Refused;

        // Giving up writes the outcome action's words where `call`'s may be: they are kept apart first.
        if (started && m_book.full()) {
            const std::vector<std::uint32_t> words(call.words.begin(), call.words.end());

            if (!give_up(m_book.oldest(), reads.time.now))
                return Result::Full;

            return play({.entry = call.entry, .code = call.code, .words = words}, reads);
        }

        LocalRecords::Bytes bytes;
        const LocalRecords::Event record{.code = static_cast<std::uint8_t>(call.code), .words = call.words};

        if (!journal(LocalRecords::encode(record, bytes), reads.time.now))
            return Result::Full;

        if (started)
            m_book.add(escrow(*started));

        m_reserved = reserved;
        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// The initiator's side of `start`, if this class takes it.
    const Side* initiating(const Start& start) const {
        return m_game.transaction(start.type, Role::Initiator);
    }

    /// Reserves the legs of the transaction `start` begins on `state`, its own and room for the other side's: false
    /// without a neighbor, the funds for this side's legs or room for the other's.
    bool escrowed(const State& state, Reserve& reserved, const Start& start) const {
        const auto* side = initiating(start);
        return side && start.owner != 0 && reserve(state, reserved, *side) && make_room(state, reserved, *side);
    }

    /// The escrow of the transaction `start` begins as the next event, which names it.
    Transactions::Escrow escrow(const Start& start) const {
        return {.type = static_cast<std::uint8_t>(start.type),
                .role = Role::Initiator,
                .initiator = m_owner,
                .sequence = m_sequence,
                .counterpart = start.owner,
                .deadline = later(start.game_time, initiating(start)->give_up_ms),
                .data_count = start.data_count,
                .data = start.data};
    }

    /// `game_time` plus `ms`, saturating.
    static std::uint32_t later(std::uint32_t game_time, std::uint32_t ms) {
        return game_time > 0xffffffffu - ms ? 0xffffffffu : game_time + ms;
    }

    /**
     * Reserves the units `side` gives: false if a field's value, less its declared minimum and
     * what is already reserved to give, holds fewer. The value does not change: the units leave only when it settles.
     */
    bool reserve(const State& state, Reserve& reserved, const Side& side) const {
        for (const auto& leg : side.leg_list()) {
            const auto min = m_game.field(leg.field).min;
            auto& out = reserved.out[leg.field];

            if (!leg.gives)
                continue;

            if (state[leg.field] < min || state[leg.field] - min < out || state[leg.field] - min - out < leg.amount)
                return false;

            out += leg.amount;
        }

        return true;
    }

    /// Reserves room for the units `side` receives when it settles: false if a field's room, less what is already
    /// reserved, is smaller.
    bool make_room(const State& state, Reserve& reserved, const Side& side) const {
        for (const auto& leg : side.leg_list()) {
            const auto max = m_game.field(leg.field).max;
            auto& in = reserved.in[leg.field];

            if (leg.gives)
                continue;

            if (state[leg.field] > max || max - state[leg.field] < in || max - state[leg.field] - in < leg.amount)
                return false;

            in += leg.amount;
        }

        return true;
    }

    /// Takes the units `side` reserved to give out of `state`, with their reservation: they went to the other side,
    /// or vanish.
    void spend(State& state, Reserve& reserved, const Side& side) const {
        for (const auto& leg : side.leg_list()) {
            if (leg.gives) {
                state[leg.field] -= leg.amount;
                reserved.out[leg.field] -= leg.amount;
            }
        }
    }

    /// Drops the reservation of the units `side` gives: they never left the field, so nothing is added back.
    void release(Reserve& reserved, const Side& side) const {
        for (const auto& leg : side.leg_list()) {
            if (leg.gives)
                reserved.out[leg.field] -= leg.amount;
        }
    }

    /// Adds the units `side` receives into the room reserved for them, or only frees that room (`take` false).
    void fill(State& state, Reserve& reserved, const Side& side, bool take) const {
        for (const auto& leg : side.leg_list()) {
            if (leg.gives)
                continue;

            reserved.in[leg.field] -= leg.amount;

            if (take)
                state[leg.field] += leg.amount;
        }
    }

    /// Adds the units `side` receives to `state` at once (a responder's accept): false if a field would pass its
    /// declared maximum less the room its open transactions reserve.
    bool credit(State& state, const Reserve& reserved, const Side& side) const {
        for (const auto& leg : side.leg_list()) {
            const auto max = m_game.field(leg.field).max;
            const auto in = reserved.in[leg.field];

            if (leg.gives)
                continue;

            if (state[leg.field] > max || max - state[leg.field] < in || max - state[leg.field] - in < leg.amount)
                return false;

            state[leg.field] += leg.amount;
        }

        return true;
    }

    /// What the open escrows reserve, by field: their giving legs, and an initiator's receiving legs. A `P` snapshot's
    /// escrows give it back.
    Reserve reservations() const {
        Reserve out;

        for (const auto& escrow : m_book.escrows()) {
            for (const auto& leg : side(escrow).leg_list()) {
                if (leg.gives)
                    out.out[leg.field] += leg.amount;
                else if (escrow.role == Role::Initiator)
                    out.in[leg.field] += leg.amount;
            }
        }

        return out;
    }

    /// The side `escrow` holds.
    const Side& side(const Transactions::Escrow& escrow) const {
        const auto* found = m_game.transaction(escrow.type, escrow.role);

        if (!found)
            throw std::runtime_error("an escrow of a transaction this class does not take");

        return *found;
    }

    /// Whether the responder's rule `call` lets the offer in: its guard, on the state before the legs move.
    bool admits(const Game::Call& call, Live& reads) {
        auto probe = m_state;
        m_staged.reset();
        return m_game.execute(probe, call, context(), reads, m_staged, Game::Phases::Guard) == Game::Outcome::Applied;
    }

    /// Runs the responder's rule's action on `state`, after the legs moved, with `reserved` reserved: false if it broke
    /// a bound or spent reserved units.
    bool act(State& state, const Reserve& reserved, const Game::Call& call, const bayou::Reads& reads) {
        m_staged.reset();
        const auto applied = m_game.execute(state, call, context(reserved), reads, m_staged, Game::Phases::Action) ==
                             Game::Outcome::Applied;
        return applied && m_staged.count == 0 && !m_staged.started && !m_staged.overflow;
    }

    /// The table changes an `A` record makes, live and in replay: the initiator's last transaction, and on accept an
    /// escrow of this side's legs, sent at once.
    void answered(const LocalRecords::Answer& record, const Side& side) {
        const auto accepted = record.verdict == Verdict::Accepted;
        m_book.resolve(
            {.initiator = record.initiator, .sequence = record.sequence, .give_up = record.give_up, .accepted = accepted});

        if (accepted && side.gives()) {
            Transactions::Escrow escrow{.type = record.type,
                                        .role = Role::Responder,
                                        .initiator = record.initiator,
                                        .sequence = record.sequence,
                                        .counterpart = record.initiator,
                                        .deadline = record.deadline,
                                        .data_count = static_cast<std::uint8_t>(side.data_count)};
            std::copy_n(record.words.begin(), side.data_count, escrow.data.begin());
            m_book.add(escrow);
        }

        ++m_exchanges;
    }

    /**
     * What ending `escrow` with `ending` does to `state` and `reserved`, live and in replay. An initiator: settled
     * spends its reserved legs, now the responder's, and fills the room reserved for the responder's; refused releases
     * both; given up releases its legs in doubling mode and spends them (the units vanish) in loss mode, and frees the
     * room; abandoned, which it no longer decides itself, spends its legs and frees the room. Then its `onSettled` or
     * `onFailed` action, if the class has one; one that breaks a bound is skipped, the legs stay settled. A responder:
     * settled spends its reserved legs, now the initiator's; abandoned and given up release them in doubling mode and
     * spend them in loss mode.
     */
    void ended(State& state, Reserve& reserved, const Transactions::Escrow& escrow, Ending ending) {
        const auto& legs = side(escrow);
        const auto doubling = legs.mode == bayou::TransactionMode::Doubling;

        if (ending == Ending::Refused || (ending != Ending::Settled && doubling &&
                                          (ending == Ending::GivenUp || escrow.role == Role::Responder)))
            release(reserved, legs);
        else
            spend(state, reserved, legs);

        if (escrow.role == Role::Responder)
            return;

        fill(state, reserved, legs, ending == Ending::Settled);

        const auto entry = ending == Ending::Settled ? Game::Entry::Settled : Game::Entry::Failed;
        const auto call = m_game.outcome(entry, escrow.type, escrow.words(), m_words);

        if (!call)
            return;

        auto candidate = state;
        const Replayed reads{};
        m_staged.reset();

        if (m_game.execute(candidate, *call, context(reserved), reads, m_staged) == Game::Outcome::Applied &&
            m_staged.count == 0 && !m_staged.started && !m_staged.overflow)
            state = candidate;

        m_staged.reset();
    }

    /// The table changes ending `escrow` makes, live and in replay.
    void closed(const Transactions::Escrow& escrow, Ending ending) {
        if (escrow.role == Role::Initiator)
            m_book.close({.counterpart = escrow.counterpart,
                          .sequence = escrow.sequence,
                          .settled = ending == Ending::Settled});

        m_book.remove(escrow.role, escrow.initiator, escrow.sequence);
        ++m_exchanges;
    }

    /**
     * Ends `escrow` live with `ending` at device clock `now`: journals its `O` (initiator) or `F` (responder) record,
     * applies it, then owes the answer that depends on it and reports the ending. False if the journal is full.
     */
    bool end(Transactions::Escrow escrow, Ending ending, std::uint64_t now) {
        LocalRecords::Bytes bytes;
        const auto initiator = escrow.role == Role::Initiator;
        const auto record =
            initiator ? LocalRecords::encode(LocalRecords::Outcome{.sequence = escrow.sequence, .ending = ending}, bytes)
                      : LocalRecords::encode(LocalRecords::Close{.initiator = escrow.initiator,
                                                                 .sequence = escrow.sequence,
                                                                 .ending = ending},
                                             bytes);
        m_staged.reset();

        if (!journal(record, now))
            return false;

        const auto& legs = side(escrow);
        auto candidate = m_state;
        ended(candidate, m_reserved, escrow, ending);
        closed(escrow, ending);

        // Queued before the commit, so no snapshot falls between the final record and its report's.
        m_reports.push_back(TransactionReport::of(legs, ending, escrow.initiator, escrow.sequence, escrow.counterpart));
        commit(candidate);

        // The responder holds its legs in escrow until the initiator says whether it took them.
        if (initiator && legs.receives() && (ending == Ending::Settled || ending == Ending::Abandoned))
            m_book.owe({.counterpart = escrow.counterpart,
                        .sequence = escrow.sequence,
                        .kind = ending == Ending::Settled ? Kind::Confirm : Kind::Abandoned});

        flush();
        return true;
    }

    /// Gives `escrow` up at device clock `now`, settling it by its mode. False if the journal is full.
    bool give_up(const Transactions::Escrow& escrow, std::uint64_t now) {
        return end(escrow, Ending::GivenUp, now);
    }

    /// The first open escrow whose give-up time has passed by `game_time`.
    std::optional<Transactions::Escrow> next_due(std::uint32_t game_time) const {
        for (const auto& escrow : m_book.escrows()) {
            if (escrow.deadline <= game_time)
                return escrow;
        }

        return std::nullopt;
    }

    /// Whether `escrow`'s offer or accept is due at `now`: its wait passed, and its counterpart a neighbor, as far as
    /// this device's table tells.
    bool due(const Transactions::Escrow& escrow, std::uint64_t now) const {
        if (escrow.next_ms > now)
            return false;

        const auto& table = m_carrier.neighborhood();
        const auto counterpart_class = side(escrow).counterpart_class;

        if (!table.leave_ms(counterpart_class))
            return true;

        const auto* neighbor = table.find(escrow.counterpart);
        return neighbor && table.present(*neighbor, now);
    }

    /// Notes that `escrow` went out at `now`: the next time waits twice as long, up to 8 s.
    static void sent(Transactions::Escrow& escrow, std::uint64_t now) {
        escrow.next_ms = now + escrow.backoff_ms;
        escrow.backoff_ms = std::min(escrow.backoff_ms * 2, Transactions::last_backoff_ms);
    }

    /**
     * Reports this device still owes the root: those waiting for the outbox and one for each open escrow. A new
     * transaction needs room in the outbox for all of them and its own, so reports never wait for more than the
     * outbox holds.
     */
    std::size_t reports_owed() const {
        return m_reports.size() + m_book.escrows().size();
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

            const auto alone = !tick.mergeable || m_staged.count != 0 || m_staged.started ||
                               outward(candidate, after) || (period != 0 && tick.period != period);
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
     * Journals an `E` or `L` record durably at device clock `now`, after the open run, which closes first so that the
     * journal holds what happened in order. It reserves room in the next sector for its requests' `R` records, so a
     * record whose requests would not fit is refused whole. A refusal leaves flash unchanged and the device full.
     */
    bool journal(std::span<const std::uint8_t> bytes, std::uint64_t now) {
        std::size_t reserve = 0;

        for (std::size_t i = 0; i < m_staged.count; ++i)
            reserve += LocalRecords::max_request_bytes - Outbox::max_data_bytes + m_staged.requests[i].data.size() + 3;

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

    /**
     * Writes a `P` record of the device's own play, its transaction tables included. Only a boot shortcut: one that
     * finds no room is skipped, and so is one while reports wait for the outbox, which replay alone finds again; one
     * that would not fit one record is skipped until 256 more records, and boot replays from an older one.
     */
    void snapshot() {
        if (!m_reports.empty())
            return;

        LocalRecords::Snapshot snapshot{.next_sequence = m_sequence,
                                        .timeline_events = m_timeline_events,
                                        .made = m_outbox.made(),
                                        .clock = m_saved_clock,
                                        .exchanges = m_exchanges,
                                        .state_count = static_cast<std::uint8_t>(words())};
        std::copy(m_state.begin(), m_state.begin() + words(), snapshot.state.begin());
        snapshot.escrows.assign(m_book.escrows().begin(), m_book.escrows().end());
        snapshot.closed.assign(m_book.closed().begin(), m_book.closed().end());
        snapshot.resolved.assign(m_book.resolved().begin(), m_book.resolved().end());
        std::vector<std::uint8_t> bytes(m_journal.max_record_size());
        const auto encoded = LocalRecords::encode(snapshot, bytes);

        if (!encoded) {
            ++_oversized;
            m_since = 0;
            return;
        }

        if (m_journal.append(*encoded))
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
     * The beacon's sequence: events, timeline events and transaction records applied, so it grows with every change, a
     * reaction's and a transaction's included. The counts come back from the journal, so a restarted device beacons
     * where it left off, never lower.
     */
    std::uint32_t beacon_sequence() const {
        return m_sequence + m_timeline_events + m_exchanges;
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
     * timeline events through the class. The outbox gets the `R` records from the oldest unsynced one on (acks are
     * cumulative and marked in order); a request replay makes whose `R` record is missing (power cut right after its
     * event) is journaled again.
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
        std::array<std::uint32_t, LocalRecords::max_record_words> words{};
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(m_ticks.size(), 1));

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (index < start)
                    return true;

                if (bytes[0] == LocalRecords::request_kind) {
                    auto request = LocalRecords::request<typename Outbox::Request>(bytes);
                    request.handle = entry.handle;
                    std::erase_if(boot.pending, [&](const auto& made) { return made.sequence <= request.sequence; });

                    // A report is made live once its ending is durable, so it numbers the requests that follow.
                    if (request.type == TransactionReport::type) {
                        std::array<std::uint32_t, TransactionReport::words> data{};
                        const auto report = request.words == data.size()
                                                ? TransactionReport::decode(request.decode(data))
                                                : std::nullopt;
                        const auto known = report ? std::ranges::find(boot.reports, *report) : boot.reports.end();

                        if (known != boot.reports.end())
                            boot.reports.erase(known);

                        boot.made = std::max(boot.made, request.sequence);
                    }

                    if (boot.first_unsynced && index >= *boot.first_unsynced)
                        boot.unsynced.push_back(request);

                    return true;
                }

                if (index < after)
                    return true;

                if (bytes[0] == LocalRecords::event_kind)
                    replay(LocalRecords::event(bytes, words), boot);
                else if (bytes[0] == LocalRecords::timeline_event_kind)
                    replay(LocalRecords::timeline_event(bytes, words), boot);
                else if (bytes[0] == LocalRecords::run_kind)
                    replay(LocalRecords::run(bytes, firings, words));
                else if (bytes[0] == LocalRecords::answer_kind)
                    replay(LocalRecords::answer(bytes, words), boot);
                else if (bytes[0] == LocalRecords::outcome_kind)
                    replay(LocalRecords::outcome(bytes), boot);
                else if (bytes[0] == LocalRecords::close_kind)
                    replay(LocalRecords::close(bytes), boot);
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

        // Endings whose report a power cut kept from the journal are reported again.
        m_reports = std::move(boot.reports);
        flush();
    }

    void restore(const LocalRecords::Snapshot& snapshot, Boot& boot) {
        if (snapshot.state_count != words())
            throw std::runtime_error("partial-root snapshot does not match the class");

        m_state = {};
        std::copy(snapshot.state.begin(), snapshot.state.begin() + words(), m_state.begin());
        m_sequence = snapshot.next_sequence;
        m_timeline_events = snapshot.timeline_events;
        m_saved_clock = snapshot.clock;
        m_exchanges = snapshot.exchanges;
        m_book.restore(snapshot.escrows, snapshot.closed, snapshot.resolved);
        m_reserved = reservations();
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
        auto candidate = m_state;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            throw std::runtime_error("a journaled event no longer applies");

        if (const auto started = m_staged.started) {
            if (!escrowed(candidate, m_reserved, *started) || m_book.full())
                throw std::runtime_error("a journaled transaction start no longer applies");

            m_book.add(escrow(*started));
        }

        m_state = candidate;
        ++m_sequence;
        ++m_state_version;
        made(boot);
    }

    /// An `A` record: the verdict as it was live; on accept the legs and the rule's action again, from its words.
    void replay(const LocalRecords::Answer& answer, Boot& boot) {
        const auto* side = m_game.transaction(answer.type, Role::Responder);

        if (!side || answer.words.size() < side->data_count)
            throw std::runtime_error("a journaled answer names a transaction this class does not answer");

        auto candidate = m_state;
        auto reserved = m_reserved;

        if (answer.verdict == Verdict::Accepted) {
            const auto call = m_game.respond(answer.type, answer.words, m_words);
            const Replayed reads{};

            if (!call || !reserve(candidate, reserved, *side) || !credit(candidate, reserved, *side) ||
                !act(candidate, reserved, *call, reads) || (side->gives() && m_book.full()))
                throw std::runtime_error("a journaled answer no longer applies");
        }

        answered(answer, *side);
        m_state = candidate;
        m_reserved = reserved;
        ++m_state_version;

        if (answer.verdict != Verdict::Accepted || !side->gives())
            boot.reports.push_back(TransactionReport::of(*side,
                                                         answer.verdict == Verdict::Accepted ? Ending::Settled
                                                                                             : Ending::Refused,
                                                         answer.initiator, answer.sequence, answer.initiator));
    }

    /// An `O` record: the initiator's open transaction ends as it did live.
    void replay(const LocalRecords::Outcome& outcome, Boot& boot) {
        replay(Role::Initiator, m_owner, outcome.sequence, outcome.ending, boot);
    }

    /// An `F` record: the responder's escrow ends as it did live.
    void replay(const LocalRecords::Close& close, Boot& boot) {
        replay(Role::Responder, close.initiator, close.sequence, close.ending, boot);
    }

    void replay(Role role, std::uint32_t initiator, std::uint32_t sequence, Ending ending, Boot& boot) {
        const auto* open = m_book.find(role, initiator, sequence);

        if (!open)
            throw std::runtime_error("a journaled ending names no open transaction");

        const auto escrow = *open;
        auto candidate = m_state;
        ended(candidate, m_reserved, escrow, ending);
        closed(escrow, ending);
        m_state = candidate;
        ++m_state_version;
        boot.reports.push_back(
            TransactionReport::of(side(escrow), ending, escrow.initiator, escrow.sequence, escrow.counterpart));
    }

    void replay(const LocalRecords::TimelineEvent& timeline_event, Boot& boot) {
        if (timeline_event.number != m_timeline_events + 1)
            throw std::runtime_error("a journaled timeline event is out of order");

        auto candidate = m_state;
        react(candidate, timeline_event.type, timeline_event.data, timeline_event.game_time, nullptr);
        m_state = candidate;
        m_timeline_events = timeline_event.number;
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
