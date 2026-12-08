#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/interactions.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/record_uplink.hpp"
#include "bricks/tet/partial/replay.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"
#include "bricks/tet/tick_run.hpp"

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
 * every 256 records. After a restart the newest snapshot and the records after it are replayed by `Replay`,
 * never the device adapter; LVar thresholds then read as held, since a threshold that held stays true. The beacon's
 * sequence counts events and timeline events, so neighbours take a reaction's change as news. No `Replica`, window,
 * seals or commits. A neighbor binding binds the nearest matching neighbor of the carrier's table when an event is
 * made, and `meet` makes the class's `onEnter` and `onLeave` events. `tick` makes its ticks at their exact periods of
 * game time. An event that reads physical state polls the device adapter's poll function first, unless the hardware's
 * version says nothing changed since the last poll, and records what it read. Consecutive periods of the same tick
 * firings, with the same recorded values and no outward effect, are applied in RAM and journaled as one `C` record
 * (`TickRun`) when the run closes: before any other record, at a pause, at the ticks' merge bound, or when a period
 * differs. An event that starts a transaction reserves its legs in RAM as its `E` record
 * applies; offers and answers (`exchange`, `offer`, `answer`) and give-ups (`expire`) go on while the run is paused,
 * each step journaled before the frame that depends on it: a part's ending, an `R` record of type 0, which is also its
 * report to the root. A responder applies nothing until its ending: its accept is RAM, and the
 * ending applies the initiator's legs, its rule's action and its own legs at once. Open transactions live in RAM only,
 * and a boot starts with none, the reserved units still in their fields, but for a giving
 * responder's: its `H` held mark, which applies nothing, brings the part back at boot to end given up by its mode.
 *
 * A class with global fields (a game with a full root in the default mode) runs every action with `Writes::Split`: its
 * local part is final, and its global writes apply while they hold. The device adopts its global fields' committed
 * values from the root's publications (`adopt`), each adoption that changes a value journaled as a `G` record, so
 * replay shows what the device showed. Under such a root every record but a `P` is journaled to be sent to the root by
 * `uploads` (a `RecordUplink`), and a part's ending bypasses the outbox. The root's pause corrections are applied by
 * `correct`, each journaled as an `X` record. See
 * tet/docs/partial-root-games.md#local-state-and-journal and
 * tet/docs/neighborhood-interactions.md#global-state-on-the-device.
 */
template <chronicler::Journal Log> class BasicLocalPlay {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;
    using Handle = typename DeviceJournal::Handle;
    using Outbox = BasicOutbox<Log>;

    using Game = bayou::SessionGame;
    using State = Game::State;

    /**
     * What a device's open transactions reserve in its fields, by field: units still in the field
     * that it will give (`out`), and room for units it will receive when it settles (`in`). Its own rules may not spend
     * the one or fill the other; the protocol does when it settles.
     */
    struct Reserve {
        std::array<std::uint32_t, bayou::device_limits::fields> out{};
        std::array<std::uint32_t, bayou::device_limits::fields> in{};

        bool operator==(const Reserve&) const = default;
    };

    /// Applied: journaled and applied. Refused: the guard or the record is invalid. Full: the journal or outbox is full
    /// (`full()` tells the journal), try later. Ignored: a timeline event out of order, or no event due.
    enum class Result : std::uint8_t { Applied, Refused, Full, Ignored };

    /// A `P` snapshot follows this many game records.
    static constexpr std::size_t snapshot_records = 256;

    /// Whether tick firings may merge; without, each firing is its own `E` record, as tests compare.
    bool merging = true;

    /// Entries of the responder table: the devices of the setup whose classes initiate the transactions this class
    /// responds to. Set before `open`.
    std::size_t initiators = 0;

    /// A `P` snapshot follows this many game records; tests lower it to snapshot at arbitrary points.
    std::size_t snapshot_every = snapshot_records;

    /// Under a full root, where every record but a `P` goes: told of each, opened before `open`. Null otherwise.
    BasicRecordUplink<Log>* uploads = nullptr;

    BasicLocalPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_outbox(outbox), m_interactions(game, carrier) {
        if (game.abi() != 2 || game.field_count() + game.component_count() > bayou::device_limits::fields)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    /**
     * Starts this device's play in `run` as the device with 6-byte id `owner`, from the journal's current run (whose
     * `S` is durable): replays its records, or starts from the class's initial state. Opens the carrier and the outbox,
     * which then holds the run's unsynced requests. It may run again, as `RootPlay::open` does: everything is rebuilt
     * from the journal's current run, the same run (the same play) or a new one after a session switch (a fresh play).
     */
    void open(std::uint32_t run, DeviceId owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_state = m_game.initial(setup, external);
        m_sequence = 1;
        m_timeline_events = 0;
        m_since = 0;
        m_replayed = 0;
        m_adopted = 0;
        m_covered = 0;
        m_corrected = 0;
        m_full = false;
        m_interactions.reset();
        m_merge.reset();
        m_book.open(initiators);
        recover();
        publish();
    }

    /// Hardware input through the class's device adapter.
    Result input(const std::string& event, bayou::DeviceTime time) {
        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.input(event, m_state, time, reads, m_values);
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        if (!call)
            return Result::Ignored;

        return play(*call, reads);
    }

    /// The scheduled event due at this game time, if any.
    Result due(bayou::DeviceTime time) {
        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.due(m_state, time.game, reads, m_values);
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
        const auto due = m_interactions.due(time.game);
        std::size_t applied = 0;

        for (std::size_t first = 0, last = 0; first < due.size(); first = last) {
            while (last < due.size() && due[last].first == due[first].first)
                ++last;

            applied += fire(std::span(due).subspan(first, last - first), time);
        }

        return applied;
    }

    /// Timeline event `number` with its type and data, applied at the device's game time; only the next one is taken.
    Result timeline_event(std::uint32_t number, std::uint8_t type, std::span<const std::uint8_t> data,
                          bayou::DeviceTime time) {
        if (number != m_timeline_events + 1)
            return Result::Ignored;

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        Live reads(m_interactions, time);
        const auto values = react(candidate, type, data, time.game, reads);

        // A reaction whose requests find the outbox full waits with its timeline event, so replay meets the same
        // outcome.
        if (!room(m_staged.count))
            return Result::Full;

        LocalRecords::Bytes bytes;
        const LocalRecords::TimelineEvent record{.number = number,
                                                 .type = type,
                                                 .game_time = time.game,
                                                 .reacted = values.has_value(),
                                                 .data = values.value_or(data)};

        if (!journal(LocalRecords::encode(record, bytes), time.now))
            return Result::Full;

        cover(m_state, candidate, m_sequence);
        ++m_sequence;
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
        for (const auto& change : m_interactions.meet(time.now, resumed))
            encounter(change.code, change.owner, time);
    }

    /**
     * Adopts the committed values of this device's own global fields, `committed.global(code)`, that the root published
     * at `revision` (the number of the device's newest record it committed), at device clock `now`. Only a revision
     * newer than the last adopted, and covering the device's newest record that changed a global field (`covered()`),
     * so a publication that lags the device's own writes never overwrites them; a field it does not answer, or answers
     * out of range, stays. An adoption that changes a value is journaled as a `G` record, which replay applies in order
     * (tet/docs/neighborhood-interactions.md#global-state-on-the-device). Returns whether it was adopted: false also
     * when the journal is full.
     */
    bool adopt(std::uint32_t revision, const bayou::Reads& committed, std::uint64_t now) {
        if (m_full || revision <= m_adopted || revision < m_covered)
            return false;

        auto candidate = m_state;
        m_staged.reset();

        for (std::size_t i = 0; i < m_game.field_count(); ++i) {
            const auto field = m_game.field(i);
            const auto value = field.scope == bayou::FieldScope::Global ? committed.global(field.code) : std::nullopt;

            if (value && *value >= field.min && *value <= field.max)
                m_game.assign(candidate, i, *value);
        }

        if (candidate != m_state) {
            State values{};
            const LocalRecords::Adoption record{.revision = revision,
                                                .values = LocalRecords::globals(m_game, candidate, values)};
            LocalRecords::Bytes bytes;

            if (!journal(LocalRecords::encode(record, bytes), now))
                return false;
        }

        m_adopted = revision;
        commit(candidate);
        return true;
    }

    /**
     * Applies the root's pause correction `correction` at device clock `now`; `PartialRun` passes one only while the
     * run is paused at the pause it names. One newer than the last applied is journaled as an `X` record, which goes to
     * the root like any record and is its delivery, and sets the values it names
     * (tet/docs/neighborhood-interactions.md#pause-corrections). Ignored: applied already, or another device's.
     */
    Result correct(const Correction& correction, std::uint64_t now) {
        if (m_full)
            return Result::Full;

        if (correction.number <= m_corrected || correction.device != m_owner)
            return Result::Ignored;

        auto candidate = m_state;
        correction.apply(m_game, candidate);
        std::array<std::uint8_t, Correction::max_bytes> bytes{};
        const auto encoded = correction.encode(bytes);
        m_staged.reset();

        if (!encoded || !journal(*encoded, now))
            return Result::Full;

        m_corrected = correction.number;
        cover(m_state, candidate, m_sequence);
        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// The number of the newest pause correction applied.
    std::uint32_t corrected() const {
        return m_corrected;
    }

    /// The newest publication revision adopted.
    std::uint32_t adopted() const {
        return m_adopted;
    }

    /// The number of the device's newest record that changed a global field: a publication must cover it to be adopted.
    std::uint32_t covered() const {
        return m_covered;
    }

    const State& state() const {
        return m_state;
    }

    /// Value `index` of the state: a scalar field, or past them an own component (`Game::value`).
    std::uint64_t value(std::size_t index) const {
        return m_game.value(m_state, index);
    }

    /// What the device's open transactions reserve in its fields, the sum of their escrows' legs: units still in
    /// `state()` that its own rules may not spend, and room they may not fill.
    Reserve reserved() const {
        Reserve out;

        for (const auto& escrow : m_book.escrows()) {
            for (const auto& leg : side(escrow.type, escrow.role).leg_list())
                (leg.gives ? out.out : out.in)[leg.field] += leg.amount;
        }

        return out;
    }

    /// The next record's number: every record but a `G` takes one (`Replay`).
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
        return m_interactions.next_tick(code);
    }

    /// The device's bindings, ticks and physical reads: set its `game_time` and `sensors` there.
    Interactions& interactions() {
        return m_interactions;
    }

    /// The run paused or resumed at device clock `now`: the open run closes.
    void control(std::uint64_t now) {
        close(now);
    }

    /// The firings held in the open run, applied but not yet journaled.
    std::size_t merged() const {
        return m_merge ? m_merge->count * m_merge->firings.size() : 0;
    }

    /// The bytes of transaction `type`'s data, as an offer carries them, if this class takes part in it.
    std::optional<std::size_t> offer_bytes(std::uint8_t type) const {
        const auto* side = m_game.transaction(type, Role::Initiator);
        side = side ? side : m_game.transaction(type, Role::Responder);
        return side ? std::optional(side->data_bytes()) : std::nullopt;
    }

    /**
     * An offer from neighbor `offer.sender`, of class `initiator_class`, heard at `time` (step 2 of
     * tet/docs/neighborhood-interactions.md#the-transaction-protocol). One for another device, of a type this class
     * does not respond to, or from another class is ignored. A duplicate gets the stored answer, an older one stale; a
     * new initiator that finds the responder table full, or an offer that finds no room in the outbox for its report,
     * gets no answer, and the initiator sends it again. Otherwise it is accepted or refused (late, by the rule's guard
     * or action tried on a copy, without the funds for this side's legs or room for the initiator's). A part that ends
     * there (refused, or accepted without legs to give) journals its ending, which applies it, and then owes its
     * answer; an accept that gives journals its held mark, keeps an escrow in RAM that reserves its legs and room for
     * the initiator's, applies nothing until its ending and sends its
     * accept with the escrow's resends. Applied when it answered.
     */
    Result offer(std::size_t initiator_class, const OfferFrame& offer, bayou::DeviceTime time) {
        const auto initiator = offer.sender;
        const auto* side = m_game.transaction(offer.type, Role::Responder);
        const auto offered = offer.values();

        if (offer.responder != m_owner || initiator == m_owner || !side || offered.size() != side->data_bytes() ||
            side->counterpart_class != initiator_class)
            return Result::Ignored;

        if (const auto* last = m_book.last(initiator); last && offer.sequence <= last->sequence) {
            const auto kind = offer.sequence < last->sequence ? Kind::Stale
                              : last->accepted                ? Kind::Accept
                                                              : Kind::Refuse;
            m_book.owe({.counterpart = initiator, .sequence = offer.sequence, .kind = kind});
            return Result::Ignored;
        } else if ((!last && !m_book.room(time.game)) || !room(1)) {
            return Result::Ignored;
        }

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        auto accepted = false;

        if (offer.give_up > time.game) {
            Live reads(m_interactions, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.respond(offer.type, offered, m_values, &reads);
            } catch (const std::runtime_error&) {
                call.reset(); // A failed poll refuses, like a false guard.
            }

            accepted = call && admits(*call, reads, initiator) && affords(candidate, *side);

            if (accepted) {
                Replay::move(m_game, candidate, *side, false, true);
                accepted = act(candidate, *call, reads, initiator);
            }
        }

        // A new escrow takes a slot: the oldest open one is given up first, and the offer weighed again after it.
        if (accepted && side->gives() && m_book.full()) {
            if (!give_up(m_book.oldest(), time))
                return Result::Full;

            return this->offer(initiator_class, offer, time);
        }

        Report report{.transaction = offer.type,
                      .role = Role::Responder,
                      .ending = accepted ? Ending::Settled : Ending::Refused,
                      .sequence = offer.sequence,
                      .counterpart = initiator};
        std::ranges::copy(offered, report.data.begin());

        // A part that ends here (refused, or accepted without legs to give) journals its ending before it answers; one
        // that gives journals its held mark.
        const auto ends = !accepted || !side->gives();

        if (ends ? !finish(report, time) : !hold(report))
            return Result::Full;

        m_book.resolve(
            {.initiator = initiator, .sequence = offer.sequence, .give_up = offer.give_up, .accepted = accepted});

        if (ends) {
            m_book.owe(
                {.counterpart = initiator, .sequence = offer.sequence, .kind = accepted ? Kind::Accept : Kind::Refuse});
            return Result::Applied;
        }

        // Applies nothing until its ending: its escrow reserves its legs and room for the
        // initiator's, and its accept goes out with the escrow's resends.
        m_book.add(held_escrow(report, later(time.game, side->give_up_ms)));
        return Result::Applied;
    }

    /**
     * An answer from neighbor `sender` heard at `time` (steps 3 to 5). To an open offer of this device: accept settles
     * it (the responder's legs credited into the room reserved for them), refuse releases its reservations, stale
     * gives it up. An accept for one it closed gets the confirm again if it credited the responder's legs, else
     * abandoned. To this device's escrow as a responder: confirm settles it, abandoned ends it by its mode. Applied
     * when its ending was journaled.
     */
    Result answer(DeviceId sender, const AnswerFrame::Answer& answer, bayou::DeviceTime time) {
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

        if (m_full)
            return Result::Full;

        auto ending = answer.kind == Kind::Refuse ? Ending::Refused : Ending::GivenUp;

        if (answer.kind == Kind::Accept || answer.kind == Kind::Confirm)
            ending = Ending::Settled;
        else if (answer.kind == Kind::Abandoned)
            ending = Ending::Abandoned;

        return end(*escrow, ending, time) ? Result::Applied : Result::Full;
    }

    /// Gives up every open transaction whose give-up time has passed by `time.game`, settling its escrow by its mode
    /// (step 5). Returns how many.
    std::size_t expire(bayou::DeviceTime time) {
        std::size_t ended = 0;

        for (auto due = next_due(time.game); due && !m_full; due = next_due(time.game)) {
            if (!give_up(*due, time))
                break;

            ++ended;
        }

        return ended;
    }

    /**
     * Writes one `0xc6` frame of the answers owed and the accepts due again, or else one `0xc5` frame of the first
     * offer due, into `output`: an offer only for the oldest open transaction with its responder, either only while the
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

        for (auto& escrow : m_book.escrows()) {
            OfferFrame offer{.run = m_run,
                             .sender = m_owner,
                             .type = escrow.type,
                             .responder = escrow.counterpart,
                             .sequence = escrow.sequence,
                             .give_up = escrow.deadline,
                             .data_bytes = escrow.data_bytes,
                             .data = escrow.data};

            if (escrow.role != Role::Initiator || !m_book.first_with(escrow) || !due(escrow, now))
                continue;

            if (const auto written = offer.write(output.first(limit))) {
                sent(escrow, now);
                return written;
            }
        }

        return std::nullopt;
    }

    /// This device's transaction tables.
    const Transactions& transactions() const {
        return m_book;
    }

  private:
    using Role = bayou::TransactionRole;
    using Side = bayou::TransactionSide;
    using Kind = AnswerFrame::Kind;
    /// A transaction an event starts: its type, the neighbor, its data and the event's game time.
    struct Start {
        std::uint32_t type = 0;
        DeviceId owner = 0;
        std::uint32_t game_time = 0;
        std::uint8_t data_bytes = 0;
        std::array<std::uint8_t, bayou::device_limits::transaction_data_bytes> data{};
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

        void request(std::uint32_t type, std::span<const std::uint8_t> data) override {
            if (count == requests.size() || type > 0xff || data.size() > Outbox::max_data_bytes) {
                overflow = true;
                return;
            }

            requests[count++] = {.type = static_cast<std::uint8_t>(type), .data = {data.begin(), data.end()}};
        }

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}

        /// One transaction per event: a second overflows it.
        void start(std::uint32_t type, DeviceId owner, std::span<const std::uint8_t> data,
                   std::uint32_t game_time) override {
            if (started || data.size() > Start{}.data.size()) {
                overflow = true;
                return;
            }

            started = Start{.type = type,
                            .owner = owner,
                            .game_time = game_time,
                            .data_bytes = static_cast<std::uint8_t>(data.size())};
            std::copy(data.begin(), data.end(), started->data.begin());
        }
    };

    using Live = Interactions::Live;

    /// Every action splits: without global fields that is all its writes or none, as `Whole`.
    static constexpr auto split = Game::Writes::Split;

    /// One firing of an open run: its tick's code and recorded values.
    struct Firing {
        std::uint8_t code = 0;
        std::vector<std::uint8_t> values{};

        bool operator==(const Firing&) const = default;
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
    DeviceId m_owner = 0;
    State m_state{};
    std::uint32_t m_sequence = 1;
    std::uint32_t m_timeline_events = 0;
    std::size_t m_since = 0;    ///< Game records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Events and timeline events the last open replayed.
    std::uint32_t m_adopted = 0; ///< The newest publication revision adopted.
    std::uint32_t m_covered = 0; ///< The number of the newest own record that changed a global field.
    std::uint32_t m_corrected = 0; ///< The number of the newest pause correction applied.
    bool m_full = false;
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    Staged m_staged{}; ///< Reused: one record's requests while it runs.
    Interactions m_interactions;
    std::optional<TickRun<Firing>> m_merge; ///< The open run of tick firings, applied but not journaled, if any.
    std::uint32_t m_created = 0;            ///< The session clock at the open run's first period.
    Transactions m_book;              ///< Escrows, closed and resolved transactions, answers owed.
    Reserve m_reserve;                ///< What a rule run sees reserved (`context`).

    /// Makes `onEnter` or `onLeave` event `code` for neighbor `owner`.
    void encounter(std::uint32_t code, DeviceId owner, bayou::DeviceTime time) {
        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.encounter(code, owner, m_state, time.game, reads, m_values);
        } catch (const std::runtime_error&) {
            return; // A failed poll: refused, like a false guard.
        }

        if (call)
            play(*call, reads);
    }

    /// The values of the state, the scalar fields and then the own components, as records and frames carry them.
    std::size_t values() const {
        return m_game.field_count() + m_game.component_count();
    }

    /**
     * The context of the event with sequence `ahead` after the next, with `counterpart`: live, with the units and room
     * the open transactions reserve, which its result may not eat into; in replay, none, as a
     * result that did was refused live and journaled nothing.
     */
    bayou::ExecutionContext context(std::uint32_t ahead = 0, DeviceId counterpart = 0) {
        m_reserve = reserved();
        return {.id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = m_sequence + ahead},
                .epoch = m_run,
                .origin_identity = m_owner,
                .owner_identity = m_owner,
                .outgoing = std::span(m_reserve.out).first(m_game.field_count()),
                .incoming = std::span(m_reserve.in).first(m_game.field_count()),
                .counterpart = counterpart};
    }

    /**
     * Whether `requests` more fit the outbox's 8 unacknowledged; after a restart the journal holds the same count.
     * Always under a full root, where no request goes through the outbox.
     * @throws HardError With `Error::Requests` if they would number past `max_request_sequence`: a record's u16
     * sequence never wraps.
     */
    bool room(std::size_t requests) const {
        if (uploads)
            return true;

        if (m_outbox.made() + requests > max_request_sequence)
            throw HardError(Error::Requests, "the run's 65,535 requests are made");

        return m_outbox.requests().size() + requests <= Outbox::capacity;
    }

    /**
     * Runs the class's reaction to a timeline event with data `data`, if any, on `candidate`; it polls for the physical
     * values it reads, and what it sends is in `m_staged`. Returns the values the `L` record holds if the reaction
     * applied, data then those values; nothing when the class does not react, its poll failed or it was refused, and
     * the record then holds the data alone and replay skips the reaction.
     */
    std::optional<std::span<const std::uint8_t>> react(State& candidate, std::uint8_t type,
                                                       std::span<const std::uint8_t> data, std::uint32_t game_time,
                                                       const bayou::Reads& live) {
        m_staged.reset();
        std::optional<Game::Call> reaction;

        try {
            reaction = m_game.reaction(type, data, game_time, m_values, &live);
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }

        if (!reaction ||
            m_game.execute(candidate, *reaction, context(), live, m_staged, Game::Phases::Both, split) !=
                Game::Outcome::Applied ||
            m_staged.overflow) {
            candidate = m_state;
            m_staged.reset();
            return std::nullopt;
        }

        return m_game.inputs(*reaction);
    }

    /**
     * Runs an event on a copy of the state and journals it. One that starts a transaction reserves its legs as its
     * record applies (step 1): it is refused without a bound neighbor, the funds for its legs or room for the
     * responder's; when no escrow slot is free, the oldest open transaction is given up first and the event run again
     * on the state that left.
     */
    Result play(const Game::Call& call, Live& reads) {
        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged, Game::Phases::Both, split) !=
                Game::Outcome::Applied ||
            m_staged.overflow)
            return Result::Refused;

        if (!room(m_staged.count))
            return Result::Full;

        const auto started = m_staged.started;
        const auto* starts = started ? m_game.transaction(started->type, Role::Initiator) : nullptr;

        if (started && (!starts || started->owner == 0 || !affords(candidate, *starts)))
            return Result::Refused;

        // Giving up writes the outcome action's values where `call`'s may be: they are kept apart first.
        if (started && m_book.full()) {
            const std::vector<std::uint8_t> values(call.values.begin(), call.values.end());

            if (!give_up(m_book.oldest(), reads.time))
                return Result::Full;

            return play({.entry = call.entry, .code = call.code, .values = values}, reads);
        }

        LocalRecords::Bytes bytes;

        if (!journal(LocalRecords::encode(LocalRecords::Event{.code = static_cast<std::uint8_t>(call.code),
                                                              .values = call.values,
                                                              .created = created(reads.time.session)},
                                          bytes),
                     reads.time.now))
            return Result::Full;

        if (started) {
            Transactions::Escrow escrow{.type = static_cast<std::uint8_t>(started->type),
                                        .role = Role::Initiator,
                                        .initiator = m_owner,
                                        .sequence = m_sequence,
                                        .counterpart = started->owner,
                                        .deadline = later(started->game_time, starts->give_up_ms),
                                        .data_bytes = started->data_bytes,
                                        .data = started->data};
            m_book.add(escrow);
        }

        cover(m_state, candidate, m_sequence);
        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// What a pausable game's `E` and `C` records hold: the session clock when they were made.
    std::optional<std::uint32_t> created(std::uint32_t session) const {
        return m_game.records_creation() ? std::optional(session) : std::nullopt;
    }

    /// `game_time` plus `ms`, saturating.
    static std::uint32_t later(std::uint32_t game_time, std::uint32_t ms) {
        return game_time > 0xffffffffu - ms ? 0xffffffffu : game_time + ms;
    }

    /**
     * Whether `state` holds what `side` moves beyond what the open transactions reserve: the units
     * of its giving legs above each field's declared minimum, and room for its receiving legs below the maximum.
     */
    bool affords(const State& state, const Side& side) const {
        const auto reserve = reserved();

        for (const auto& leg : side.leg_list()) {
            const auto field = m_game.field(leg.field);
            const auto at = m_game.value(state, leg.field);
            const auto have = leg.gives ? at - std::min<std::uint64_t>(at, field.min)
                                        : field.max - std::min<std::uint64_t>(at, field.max);
            const auto held = leg.gives ? reserve.out[leg.field] : reserve.in[leg.field];

            if (have < std::uint64_t{held} + leg.amount)
                return false;
        }

        return true;
    }

    /// This class's side `role` of transaction `type`. @throws std::runtime_error If it takes none.
    const Side& side(std::uint8_t type, Role role) const {
        const auto* found = m_game.transaction(type, role);

        if (!found)
            throw std::runtime_error("a transaction this class does not take");

        return *found;
    }

    /// Whether the responder's rule `call` lets the offer in: its guard, on the state before the legs move.
    bool admits(const Game::Call& call, Live& reads, DeviceId initiator) {
        auto probe = m_state;
        m_staged.reset();
        return m_game.execute(probe, call, context(0, initiator), reads, m_staged, Game::Phases::Guard) ==
               Game::Outcome::Applied;
    }

    /// Runs the responder's rule's action on `state`, after the legs moved: false if it broke a bound or ate into what
    /// the open transactions reserve.
    bool act(State& state, const Game::Call& call, const bayou::Reads& reads, DeviceId initiator) {
        m_staged.reset();
        const auto applied = m_game.execute(state, call, context(0, initiator), reads, m_staged, Game::Phases::Action,
                                            split) == Game::Outcome::Applied;
        return applied && m_staged.count == 0 && !m_staged.started && !m_staged.overflow;
    }

    /**
     * What a part's ending does to `state` live at `time`. A responder's part that accepted first takes the initiator's
     * legs and runs its rule's action, polling the physical values it reads now; then the side's legs move as
     * `Replay::settle` moves them, then an initiator's `onSettled` or `onFailed` action runs, if the class has one.
     * `report.acted` says whether the action applied: one that breaks a bound or eats into a reservation is skipped,
     * the legs stay as they moved. Returns the physical values a responder's action read, which its record keeps.
     */
    std::span<const std::uint8_t> ended(State& state, Report& report, bayou::DeviceTime time) {
        const auto& legs = side(report.transaction, report.role);
        std::span<const std::uint8_t> physical;
        report.acted = false;

        if (report.role == Role::Responder && report.ending != Ending::Refused) {
            Replay::move(m_game, state, legs, false, true);
            Live reads(m_interactions, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.respond(report.transaction, std::span(report.data).first(legs.data_bytes()), m_values,
                                      &reads);
            } catch (const std::runtime_error&) {
                call.reset(); // A failed poll skips the action, like a broken bound.
            }

            if (call && conclude(state, *call, reads, report, Game::Phases::Action))
                physical = call->values.subspan(legs.data_bytes());
        }

        if (const auto call = Replay::settle(m_game, state, report, m_values))
            conclude(state, *call, Replay::Recorded{}, report, Game::Phases::Both);

        return physical;
    }

    /// Runs a part's ending's action `call` on `state`, its own escrow's legs reserving nothing as they have moved;
    /// sets `report.acted` to whether it applied.
    bool conclude(State& state, const Game::Call& call, const bayou::Reads& reads, Report& report,
                  Game::Phases phases) {
        const auto initiator = report.role == Role::Initiator ? m_owner : report.counterpart;
        const auto in_force = context(0, report.counterpart);
        auto candidate = state;

        if (m_book.find(report.role, initiator, report.sequence)) {
            for (const auto& leg : side(report.transaction, report.role).leg_list())
                (leg.gives ? m_reserve.out : m_reserve.in)[leg.field] -= leg.amount;
        }

        m_staged.reset();
        report.acted =
            m_game.execute(candidate, call, in_force, reads, m_staged, phases, split) == Game::Outcome::Applied &&
            m_staged.count == 0 && !m_staged.started && !m_staged.overflow;
        m_staged.reset();

        if (report.acted)
            state = candidate;

        return report.acted;
    }

    /**
     * Journals a part's ending `report` at `time` as an `R` record of type 0, pushed to be synced (its report to the
     * root), and applies it. False if the outbox or the journal has no room: the part stays open. The outbox takes the
     * report alone, without a responder's physical values; under a full root the record uplink carries the record,
     * numbered 0, and the outbox never sees it.
     */
    bool finish(Report report, bayou::DeviceTime time) {
        if (m_full || !room(1))
            return false;

        auto candidate = m_state;
        const auto physical = ended(candidate, report, time);
        const auto encoded = report.encode();
        typename Outbox::Request request{.sequence = uploads ? 0 : m_outbox.made() + 1,
                                         .type = Report::type,
                                         .data = {encoded.begin(), encoded.end()}};
        request.data.insert(request.data.end(), physical.begin(), physical.end());
        LocalRecords::Bytes bytes;
        request.handle = journal(LocalRecords::encode(request, bytes), time.now, true);

        if (!request.handle)
            return false;

        request.data.resize(Report::bytes);

        if (!uploads && !m_outbox.push(request))
            throw std::runtime_error("a report overflows the outbox");

        // An open escrow's `P` waits for its removal (`end`), so that no held mark of it follows its ending.
        const auto initiator = report.role == Role::Initiator ? m_owner : report.counterpart;
        cover(m_state, candidate, m_sequence);
        ++m_sequence;
        commit(candidate, !m_book.find(report.role, initiator, report.sequence));
        return true;
    }

    /**
     * Ends `escrow` live with `ending` at `time`: journals and applies its ending, then owes the answer that depends on
     * it. False if the outbox or the journal has no room.
     */
    bool end(Transactions::Escrow escrow, Ending ending, bayou::DeviceTime time) {
        if (!finish(reported(escrow, ending), time))
            return false;

        const auto initiator = escrow.role == Role::Initiator;
        m_book.remove(escrow.role, escrow.initiator, escrow.sequence);

        if (m_since >= snapshot_every)
            snapshot();

        if (initiator)
            m_book.close(
                {.counterpart = escrow.counterpart, .sequence = escrow.sequence, .settled = ending == Ending::Settled});

        // The responder holds its legs in escrow until the initiator says whether it took them.
        if (initiator && side(escrow.type, escrow.role).receives() &&
            (ending == Ending::Settled || ending == Ending::Abandoned))
            m_book.owe({.counterpart = escrow.counterpart,
                        .sequence = escrow.sequence,
                        .kind = ending == Ending::Settled ? Kind::Confirm : Kind::Abandoned});

        return true;
    }

    /// `escrow`'s part as its ending `ending` reports it.
    static Report reported(const Transactions::Escrow& escrow, Ending ending) {
        Report report{.transaction = escrow.type,
                      .role = escrow.role,
                      .ending = ending,
                      .sequence = escrow.sequence,
                      .counterpart = escrow.counterpart};
        std::ranges::copy(escrow.values(), report.data.begin());
        return report;
    }

    /// The escrow of a giving responder's part `report`, which gives up at game time `deadline`.
    Transactions::Escrow held_escrow(const Report& report, std::uint32_t deadline) const {
        return {.type = report.transaction,
                .role = Role::Responder,
                .initiator = report.counterpart,
                .sequence = report.sequence,
                .counterpart = report.counterpart,
                .deadline = deadline,
                .data_bytes = static_cast<std::uint8_t>(side(report.transaction, Role::Responder).data_bytes()),
                .data = report.data};
    }

    /**
     * Journals a giving responder's accepted part `report` as held, an `H` record, before its accept leaves:
     * it applies and shows nothing, and is neither synced nor sent, so the root never sees
     * half a part; a boot that finds no ending after it ends the part given up (`recover`). False if the journal
     * refused it, which leaves the device full.
     */
    bool hold(const Report& report) {
        if (m_full)
            return false;

        std::array<std::uint8_t, 1 + Report::bytes> bytes{LocalRecords::held_kind};
        const auto encoded = report.encode();
        std::ranges::copy(encoded, bytes.begin() + 1);
        m_full = !m_journal.append(bytes);
        return !m_full;
    }

    /// Gives `escrow` up at `time`, settling it by its mode. False if there is no room.
    bool give_up(const Transactions::Escrow& escrow, bayou::DeviceTime time) {
        return end(escrow, Ending::GivenUp, time);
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
        const auto counterpart_class = side(escrow.type, escrow.role).counterpart_class;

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
     * The ticks of `group`, all due at one period's game time by `now`: merged when they may (`merge`), else each made
     * as its own event, as when nothing merges. Each is made at its period's game time and session clock. Returns the
     * firings applied.
     */
    std::size_t fire(std::span<const std::pair<std::uint64_t, std::size_t>> group, bayou::DeviceTime now) {
        const auto game = static_cast<std::uint32_t>(group.front().first);
        const bayou::DeviceTime time{
            .now = now.now, .game = game, .session = now.session - std::min(now.session, now.game - game)};

        if (merging && !m_full) {
            if (const auto merged = merge(group, time))
                return *merged;
        }

        std::size_t applied = 0;

        for (const auto& [at, i] : group) {
            Live reads(m_interactions, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(m_interactions.ticks()[i].code, m_state, time.game, reads, m_values);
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
     * the open run when they are the run's next period, with its firings and recorded values and within its merge bound
     * (`TickRun::extends`); otherwise the open run closes and they open a new one. Nothing if a firing that applies has
     * an outward effect: it makes requests, starts a transaction, contributes to an LVar or changes an advertised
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
            const auto& tick = m_interactions.ticks()[i];
            Live reads(m_interactions, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(tick.code, candidate, time.game, reads, m_values);
            } catch (const std::runtime_error&) {
                continue;
            }

            if (!call)
                continue;

            auto after = candidate;
            m_staged.reset();

            // Refused, by its guard or its action's arithmetic: not in this period, as it would not be journaled.
            if (m_game.execute(after, *call, context(static_cast<std::uint32_t>(firings.size())), reads, m_staged,
                               Game::Phases::Both, split) != Game::Outcome::Applied ||
                m_staged.overflow)
                continue;

            const auto alone = m_staged.count != 0 || m_staged.started || outward(candidate, after) ||
                               (period != 0 && tick.period != period);
            m_staged.reset();

            if (alone)
                return std::nullopt;

            candidate = after;
            period = tick.period;
            span = std::min(span, tick.max_merge);
            firings.push_back({.code = static_cast<std::uint8_t>(call->code),
                               .values = std::vector<std::uint8_t>(call->values.begin(), call->values.end())});
        }

        if (firings.empty())
            return 0;

        if (!m_merge || !m_merge->extends(firings, period, time.game) || m_merge->count == LocalRecords::max_periods) {
            close(time.now);

            if (m_full)
                return 0;

            if (!fits(firings))
                return std::nullopt;

            m_merge =
                TickRun<Firing>{.first = time.game, .period = period, .span = span, .firings = std::move(firings)};
            m_created = time.session;
        }

        ++m_merge->count;
        cover(m_state, candidate, m_sequence + static_cast<std::uint32_t>(m_merge->firings.size()) - 1);
        m_state = candidate;
        m_sequence += static_cast<std::uint32_t>(m_merge->firings.size());
        return m_merge->firings.size();
    }

    /// Whether going from `before` to `after` reaches beyond the device: an advertised value or an LVar component.
    bool outward(const State& before, const State& after) const {
        for (std::size_t i = 0; i < values(); ++i) {
            if ((i >= m_game.field_count() || neighborhood(i)) && m_game.value(before, i) != m_game.value(after, i))
                return true;
        }

        return false;
    }

    /// Whether a run of `firings` fits one `C` record, whatever its count, and so one uplink event, as which a device
    /// under a full root sends it to the root.
    bool fits(const std::vector<Firing>& firings) const {
        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : firings)
            view.push_back({.code = firing.code, .values = firing.values});

        LocalRecords::Bytes bytes;
        const LocalRecords::Run worst{.count = LocalRecords::max_periods, .firings = view, .created = created(0)};
        const auto encoded = LocalRecords::encode(worst, bytes);
        return encoded && encoded->size() <= UplinkFrame::max_event_bytes;
    }

    /**
     * Journals the open run, if any, at device clock `now`: one `C` record, or for a run of one period its firings' `E`
     * records. A refusal leaves the device full; the run's firings stay applied in RAM, as nothing more is journaled
     * until a new run.
     */
    void close(std::uint64_t now) {
        if (!m_merge)
            return;

        const auto run = std::move(*m_merge);
        m_merge.reset();
        LocalRecords::Bytes bytes;

        if (run.count == 1) {
            for (const auto& firing : run.firings) {
                const LocalRecords::Event event{
                    .code = firing.code, .values = firing.values, .created = created(m_created)};

                if (!append(LocalRecords::encode(event, bytes)))
                    return;
            }

            return;
        }

        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : run.firings)
            view.push_back({.code = firing.code, .values = firing.values});

        const auto record = LocalRecords::encode(
            LocalRecords::Run{.count = run.count, .firings = view, .created = created(m_created)}, bytes);

        if (!record || !append(*record))
            return;

        if (m_since >= snapshot_every)
            snapshot();
    }

    /**
     * Journals a record durably at device clock `now`, after the open run, which closes first so that the journal holds
     * what happened in order; `sync` pushes it to be synced (an `R`). It reserves room in the next sector for its
     * requests' `R` records, so a record whose requests would not fit is refused whole. A refusal leaves flash
     * unchanged and the device full.
     */
    std::optional<Handle> journal(std::span<const std::uint8_t> bytes, std::uint64_t now, bool sync = false) {
        std::size_t reserve = 0;

        for (std::size_t i = 0; i < m_staged.count; ++i)
            reserve += LocalRecords::max_request_bytes - Outbox::max_data_bytes + m_staged.requests[i].data.size() + 3;

        close(now);

        if (m_full)
            return std::nullopt;

        return append(bytes, sync, std::min(reserve, m_journal.max_record_size()));
    }

    /// Appends a game record; a refusal leaves flash unchanged and the device full.
    std::optional<Handle> append(std::span<const std::uint8_t> bytes, bool sync = false, std::size_t reserve = 0) {
        const auto handle = upload(bytes, sync, reserve);

        if (!handle)
            m_full = true;
        else
            ++m_since;

        return handle;
    }

    /// Appends a record, to be synced if `sync` or under a full root, which is then told of it (`uploads`).
    std::optional<Handle> upload(std::span<const std::uint8_t> bytes, bool sync, std::size_t reserve = 0) {
        const auto handle = m_journal.append(bytes, sync || uploads, reserve);

        if (handle && uploads)
            uploads->appended(handle->entry_id);

        return handle;
    }

    /// Notes record `number` as the newest own record that changed a global field, if going from `before` to `after`
    /// changed one.
    void cover(const State& before, const State& after, std::uint32_t number) {
        if (Replay::global_changed(m_game, before, after))
            m_covered = number;
    }

    /// Makes `candidate` the state, sends its requests and, if due and `snapshots`, writes a `P`.
    void commit(const State& candidate, bool snapshots = true) {
        m_state = candidate;
        send();
        publish();

        if (snapshots && m_since >= snapshot_every)
            snapshot();
    }

    /// Journals each staged request as an `R` record pushed to be synced, then hands it to the outbox.
    void send() {
        for (std::size_t i = 0; i < m_staged.count; ++i) {
            auto request = m_staged.requests[i];
            request.sequence = m_outbox.made() + 1;
            LocalRecords::Bytes bytes;
            request.handle = upload(LocalRecords::encode(request, bytes), true);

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
     * Writes a `P` record of the device's own play: its apparent state, without its transaction tables,
     * also while transactions are open, since a reservation changes no field. Each part
     * still open as a giving responder has its held mark journaled again after it, as boot reads none before the
     * newest `P`. Only a boot shortcut: one that finds no room is skipped.
     */
    void snapshot() {
        LocalRecords::Snapshot snapshot{.next_sequence = m_sequence,
                                        .timeline_events = m_timeline_events,
                                        .made = m_outbox.made(),
                                        .adopted = m_adopted,
                                        .covered = m_covered,
                                        .uploads = uploads ? uploads->journaled() : 0,
                                        .corrected = m_corrected,
                                        .state = std::span(m_state).first(m_game.state_bytes())};
        std::array<std::uint8_t, LocalRecords::max_snapshot_bytes> bytes{};
        const auto encoded = LocalRecords::encode(snapshot, bytes);
        const auto handle = encoded ? m_journal.append(*encoded) : std::nullopt;

        if (!handle)
            return;

        m_since = 0;

        if (uploads)
            uploads->snapshotted(handle->entry_id);

        for (const auto& escrow : m_book.escrows()) {
            if (escrow.role == Role::Responder)
                hold(reported(escrow, Ending::GivenUp));
        }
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
            // At most a u32 (`LvarTable::width`); a Flag or Max at its generation, so a raise after a correction lands.
            m_carrier.contribute({.owner = shared ? table.generation(*slot) : m_owner,
                                  .slot = *slot,
                                  .value = static_cast<std::uint32_t>(value(m_game.field_count() + i))});
        }

        // The beacon: each neighborhood value in `value` order at its width, as the package lists them.
        std::array<std::uint8_t, StateFrame::max_beacon_bytes> beacon{};
        std::uint16_t size = 0;

        for (std::size_t i = 0; i < values(); ++i) {
            if (!neighborhood(i))
                continue;

            const auto width = m_game.placement(i).width;
            bayou::store_value(beacon, {.offset = size, .width = width}, value(i));
            size = static_cast<std::uint16_t>(size + width);
        }

        m_carrier.beacon(beacon_sequence(), std::span(beacon).first(size));
    }

    /**
     * The beacon's sequence: events, transaction records and timeline events applied, so it grows with every change, a
     * reaction's and a transaction's included. The counts come back from the journal, so a restarted device beacons
     * where it left off, never lower.
     */
    std::uint32_t beacon_sequence() const {
        return m_sequence + m_timeline_events;
    }

    /// Whether value `index` is a neighborhood field or a neighborhood LVar's own component.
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
     * Rebuilds the device from its run: newest first to the newest `P`, then forward from it, replaying its records
     * through the class as `Replay` does, guards included, with no reservations. The outbox
     * gets the `R` records from the oldest unsynced one on (acks are cumulative and marked in order); a request replay
     * makes whose `R` record is missing (power cut right after its event) is journaled again. A boot restores no open
     * transaction, and its reserved units stay in its fields, but for a giving responder's: each
     * `H` after the newest `P` with no ending after it is ended given up, by its mode, at the first `expire`.
     * The responder table is rebuilt from the responders' endings and held marks after the
     * newest `P`, so a resent offer is answered from it, not accepted afresh; their give-up times are unknown, so a
     * new initiator may take their entries first.
     */
    void recover() {
        Boot boot{.first_unsynced = m_journal.log().get_unsynced()};
        std::vector<Report> held;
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
        const Replay replay(m_game, m_run, m_owner, m_staged, m_values);
        Replay::Played played{.state = m_state,
                              .sequence = m_sequence,
                              .timeline_events = m_timeline_events,
                              .adopted = m_adopted,
                              .covered = m_covered,
                              .corrected = m_corrected};

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (index < start)
                    return true;

                if (bytes[0] == LocalRecords::held_kind) {
                    const auto report = Report::decode(bytes.subspan(1));

                    if (!report)
                        throw std::runtime_error("a malformed held mark");

                    if (index >= after)
                        held.push_back(*report);

                    return true;
                }

                if (bytes[0] == LocalRecords::request_kind) {
                    auto request = LocalRecords::request<typename Outbox::Request>(bytes);
                    request.handle = entry.handle;

                    // The outbox takes a part's ending as its report alone, without a responder's physical values.
                    if (request.type == Report::type)
                        request.data.resize(Report::bytes);

                    std::erase_if(boot.pending, [&](const auto& made) { return made.sequence <= request.sequence; });
                    boot.made = std::max(boot.made, request.sequence);

                    if (boot.first_unsynced && index >= *boot.first_unsynced)
                        boot.unsynced.push_back(request);

                    if (index >= after) {
                        replay.apply(played, bytes);
                        resolved(request, held);
                    }

                    return true;
                }

                if (index >= after) {
                    replay.apply(played, bytes);
                    made(boot);
                }

                return true;
            });

        // Every record replayed but a `G` took a number.
        m_replayed = played.sequence - m_sequence;
        m_state = played.state;
        m_sequence = played.sequence;
        m_timeline_events = played.timeline_events;
        m_adopted = played.adopted;
        m_covered = played.covered;
        m_corrected = played.corrected;

        // A held part ends at the first `expire`: its give-up time has passed.
        for (const auto& report : held) {
            m_book.resolve({.initiator = report.counterpart, .sequence = report.sequence, .accepted = true});
            m_book.add(held_escrow(report, 0));
        }

        for (auto& request : boot.pending) {
            LocalRecords::Bytes bytes;
            request.handle = upload(LocalRecords::encode(request, bytes), true);
            m_full = m_full || !request.handle;
            boot.unsynced.push_back(request);
        }

        // Under a full root the record uplink sends what is unsynced.
        if (uploads)
            return;

        const auto acked = boot.unsynced.empty() ? boot.made : boot.unsynced.front().sequence - 1;
        m_outbox.open(m_run, m_owner, boot.made, acked, &m_journal);

        for (const auto& request : boot.unsynced) {
            if (!m_outbox.restore(request))
                throw std::runtime_error("the journal's unacknowledged requests do not fit the outbox");
        }
    }

    /// A replayed request: a responder's ending goes into the responder table and ends its held mark, if any.
    void resolved(const typename Outbox::Request& request, std::vector<Report>& held) {
        const auto report = request.type == Report::type ? Report::decode(request.data) : std::nullopt;

        if (!report || report->role != Role::Responder)
            return;

        std::erase_if(held, [&](const Report& open) {
            return open.counterpart == report->counterpart && open.sequence == report->sequence;
        });

        if (m_book.capacity() != 0)
            m_book.resolve({.initiator = report->counterpart,
                            .sequence = report->sequence,
                            .accepted = report->ending != Ending::Refused});
    }

    void restore(const LocalRecords::Snapshot& snapshot, Boot& boot) {
        if (snapshot.state.size() != m_game.state_bytes())
            throw std::runtime_error("partial-root snapshot does not match the class");

        m_state = {};
        std::copy(snapshot.state.begin(), snapshot.state.end(), m_state.begin());
        m_sequence = snapshot.next_sequence;
        m_timeline_events = snapshot.timeline_events;
        m_adopted = snapshot.adopted;
        m_covered = snapshot.covered;
        m_corrected = snapshot.corrected;
        boot.made = snapshot.made;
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
