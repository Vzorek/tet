#pragma once

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/interactions.hpp"
#include "bricks/tet/partial/late_entries.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/record_uplink.hpp"
#include "bricks/tet/partial/replay.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"
#include "bricks/tet/shared/gossip.hpp"
#include "bricks/tet/shared/held.hpp"
#include "bricks/tet/tick_run.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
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
 * (`TickRun`) when the run closes: before any other record, at a pause, or once nothing can extend it, at the ticks'
 * merge bound or when its next period's firings differ or there are none. An event that starts a transaction reserves its request's changes in RAM as its `E` record
 * applies; offers and answers (`exchange`, `offer`, `answer`) and give-ups (`expire`) go on while the session is paused,
 * each step journaled before the frame that depends on it: a part's ending, an `R` record of type 0, which is also its
 * report to the root. A responder applies nothing until its ending: its accept is RAM, and the
 * ending applies its rule's action. Open transactions live in RAM only,
 * and a boot starts with none, the reserved units still in their fields, but for a holding
 * responder's (its response writes, or the initiator may decline): its `H` held mark, which applies nothing, holds the
 * offer and what the response read, from which the boot makes the part's changes again, and brings the part back to end
 * given up by its mode: `assumeFailed` makes none of it, `assumeSucceeded` all of it (`Replay::lands`).
 *
 * A class with global fields (a game with a full root in the default mode) is their only writer, as of every other
 * field: an action applies all its writes or none, each clamping to its bounds, and nothing from the root
 * overwrites them. Under such a root every
 * record but a `P` is journaled to be sent to the root by `uploads` (a `RecordUplink`). A part's ending stays on the
 * device: it never goes through the outbox. The root's pause corrections are applied by `correct`, each journaled as an
 * `X` record. See
 * docs/storage.md and docs/full-root.md.
 */
template <chronicler::Journal Log> class BasicLocalPlay final : public bayou::Host::Own, public shared::Store {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;
    using Handle = typename DeviceJournal::Handle;
    using Outbox = BasicOutbox<Log>;

    using Game = bayou::SessionGame;
    using State = Game::State;
    using Guest = bayou::Host::Guest;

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

    /// The root's answer to writes is saved this far apart.
    static constexpr std::uint32_t save_ms = 300'000;

    /// An event happens after the writes it heard, but at most this much after its own clock.
    static constexpr std::uint32_t clock_ms = 1000;

    /// Whether tick firings may merge; without, each firing is its own `E` record, as tests compare.
    bool merging = true;

    /// Entries of the responder table: the devices of the setup whose classes initiate the transactions this class
    /// responds to. Set before `open`.
    std::size_t initiators = 0;

    /// A `P` snapshot follows this many game records; tests lower it to snapshot at arbitrary points.
    std::size_t snapshot_every = snapshot_records;

    /// Under a full root, where every record but a `P` goes: told of each, opened before `open`. Null otherwise.
    BasicRecordUplink<Log>* uploads = nullptr;

    /// What this device does with a pause it hears late, and with a timeline event of each type (`late`;
    /// docs/sessions.md#late-entries). Set before `open`.
    Late late_pause = Late::Now;
    std::function<Late(std::uint8_t type)> late_event{};

    /// A late entry is placed only if the records from the play before it take at most this many bytes of RAM.
    static constexpr std::size_t late_bytes = 64 * 1024;

    BasicLocalPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, Outbox& outbox)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_outbox(outbox), m_interactions(game, carrier) {
        if (game.abi() != format_version ||
            game.field_count() + game.component_count() > bayou::device_limits::fields)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    /**
     * Starts this device's play in `session` as the device with 6-byte id `owner`, from the journal's current session (whose
     * `S` is durable): replays its records, or starts from the class's initial state. Opens the carrier and the outbox,
     * which then holds the session's unsynced requests. It may run again, as `RootPlay::open` does: everything is rebuilt
     * from the journal's current session, the same session (the same play) or a new one after a session switch (a fresh play).
     */
    void open(std::uint32_t session, DeviceId owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_session = session;
        m_owner = owner;
        m_carrier.open(session, owner);
        m_state = m_game.initial(setup, external);
        m_initial = m_state;
        m_sequence = 1;
        m_timeline_events = 0;
        m_ends = 0;
        m_ongoing.clear();
        m_since = 0;
        m_replayed = 0;
        m_corrected = 0;
        m_full = false;
        m_held.reset();
        m_written = 0;
        m_written_at = 0;
        m_own.clear();
        m_saved_at.reset();
        m_interactions.shared_values = nullptr;
        m_interactions.reset();
        m_merge.reset();
        m_book.open(initiators);
        m_event_waits = false;
        recover();
        publish();
        m_late.reset();
    }

    /**
     * Places at their time the timeline entries this device heard late, as its game says (docs/sessions.md#late-entries):
     * when `timeline` or the timeline events applied changed since the last call, it judges the pauses in which its own
     * records since then were made and the timeline events applied since then (`LateEntries::judge`). What it places it
     * journals as a `U` record and rebuilds its state with, then writes a `P`. It waits while a transaction is open or the
     * journal is full. Entries heard before `open` are not judged.
     */
    void late(const Timeline& timeline, bayou::DeviceTime time) {
        const Seen seen{.entries = timeline._entries.size(), .events = m_timeline_events, .ends = m_ends};

        if (!m_late) {
            m_late = Judging{.seen = seen, .judged = newest_entry()};
            return;
        }

        if (m_late->seen == seen || (late_pause == Late::Now && !late_event) || m_full || !m_book.escrows().empty())
            return;

        close();
        const auto previous = std::exchange(*m_late, Judging{.seen = seen, .judged = newest_entry()});
        auto gathered = gather(timeline, previous);

        if (!gathered)
            return;

        std::vector<std::span<const std::uint8_t>> records(gathered->records.begin(), gathered->records.end());
        std::vector<std::uint32_t> events;

        for (auto number = previous.seen.events + 1; number <= m_timeline_events; ++number)
            events.push_back(number);

        const std::function<Late(std::uint8_t)> now = [](std::uint8_t) { return Late::Now; };
        std::optional<LateEntries::Judged> judged;

        try {
            judged = LateEntries::judge(m_game, m_session, m_owner, m_values, timeline, late_pause,
                                        late_event ? late_event : now, gathered->base, records, gathered->fresh, events,
                                        gathered->floor, time.session);
        } catch (const HardError&) {
            throw;
        } catch (const std::runtime_error&) {
            return; // The records do not replay from there: the journal lost some.
        }

        if (!judged || judged->played.sequence != m_sequence || judged->played.timeline_events != m_timeline_events)
            return;

        std::array<std::uint8_t, LocalRecords::max_record_bytes> bytes{};
        const auto encoded = judged->record.encode(bytes);

        if (!encoded || !journal(*encoded))
            return;

        m_state = judged->played.state;
        m_ongoing = judged->played.ongoing;
        ++m_sequence;
        m_late->judged = newest_entry();
        publish();
        snapshot();
    }

    /// Hardware input through the class's device adapter: of a branched event's arms, the first whose guard holds.
    Result input(const std::string& event, bayou::DeviceTime time, EventParameters parameters = {}) {
        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.input(event, m_state, time, reads, m_values, std::nullopt, parameters);

            if (call)
                call = first_arm(*call, m_state, time.game, reads);
        } catch (const HardError&) {
            throw; // An arm's logic failed, not its poll.
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        if (!call)
            return Result::Ignored;

        return play(*call, reads, reads.time);
    }

    /// A visit's guest sends its requests as this device's own, reads what this device reads at `time` and records
    /// its values here.
    Turn begin(bayou::DeviceTime time) override {
        m_candidates.clear();
        m_sent.requests.clear();
        m_visit.emplace(m_interactions, time);
        return {.reads = *m_visit, .values = m_values};
    }

    std::uint64_t value(std::uint32_t code, std::uint32_t absent) const override {
        return bayou::Host::Visiting::value(m_game, current(), code, absent);
    }

    bool take(const bayou::Host::Held& sent, Guest& guest) override {
        if (!fits(sent) || (!sent.starts.empty() && !respond(sent.starts.front(), guest)))
            return false;

        m_sent.requests.insert(m_sent.requests.end(), sent.requests.begin(), sent.requests.end());
        return true;
    }

    /**
     * Runs this device's `onEnter` for a visit's guest on a candidate of its state, and the transaction it starts
     * with the guest, kept for `journal`: of its arms, in order, the first whose guard holds, applied or refused.
     */
    bool enter(Guest& guest, bayou::DeviceTime time) override {
        Candidate record{.made = time.session, .state = current()};
        std::optional<Game::Call> call;

        for (const auto& trigger : m_game.triggers()) {
            if (trigger.kind != Game::Encounter::Enter || trigger.query.class_index != guest.class_index)
                continue;

            try {
                call = m_game.encounter(trigger.code, guest.card, record.state, time.game, *m_visit, m_values);
            } catch (const std::runtime_error&) {
                call.reset(); // A failed poll: like a false guard.
            }

            if (call && holds(record.state, *call, context(ahead()), *m_visit))
                break;

            call.reset();
        }

        if (!call ||
            m_game.execute(record.state, *call, context(ahead()), *m_visit, record.sent) !=
                Game::Outcome::Applied ||
            !fits(record.sent))
            return false;

        record.code = static_cast<std::uint8_t>(call->code);
        record.values.assign(call->values.begin(), call->values.end());
        const auto starts = record.sent.starts;
        m_candidates.push_back(std::move(record));

        if (starts.empty() || initiate(starts.front(), guest))
            return true;

        m_candidates.pop_back(); // Refused like an event that starts a transaction it cannot afford.
        return false;
    }

    /**
     * Journals a visit whose card committed, as this device's own: each of its records in the order they ran, the `E`
     * of its `onEnter` or a transaction's ending, an `R` record, and then the requests it sent; then the guest's
     * requests; under a full root the `V` record last, so that the root learns the card's state only with this
     * device's side. The guest then is in this device's neighborhood until `leave`.
     */
    bool journal(const bayou::Host::Visit& visit, std::uint64_t) override {
        const LocalRecords::Visit record{.card = visit.card_id,
                                         .class_index = static_cast<std::uint8_t>(visit.class_id - 1),
                                         .number = visit.number,
                                         .state = std::span(visit.slot.state).first(visit.game->state_bytes())};
        LocalRecords::Bytes bytes;
        close();

        for (const auto& candidate : m_candidates) {
            m_staged.reset();
            candidate.sent.pass(m_staged);
            // One time for both, as in `play`.
            const auto made = std::max({m_written_at, candidate.made, heard(candidate.made)});
            const LocalRecords::Event event{
                .code = candidate.code, .values = candidate.values, .made = made, .write = linked()};
            m_staged.write.event = candidate.code;
            m_staged.write.when = made;

            if (m_full || (candidate.code && !journal(LocalRecords::encode(event, bytes))))
                return false;

            // The state moves past a record only once it and its requests are written; an ending is its `R` record.
            send();

            if (m_full)
                return false;

            ++m_sequence;
            m_state = candidate.state;
        }

        m_staged.reset();
        m_sent.pass(m_staged);
        send();

        // Also a device that may place a late entry at its time keeps it: a visit involves another (`LateEntries`).
        const auto kept = uploads || late_pause != Late::Now || late_event;

        if (m_full || (kept && !journal(LocalRecords::encode(record, bytes))))
            return false;

        commit(m_state);
        return true;
    }

    /// Plays this device's `onLeave` for the guest's class: of its arms, in order, the first whose guard holds.
    void leave(const bayou::Host::Leaving& guest, bayou::DeviceTime time) override {
        Live reads(m_interactions, time);

        for (const auto& trigger : m_game.triggers()) {
            if (trigger.kind != Game::Encounter::Leave || trigger.query.class_index != guest.class_index)
                continue;

            std::optional<Game::Call> call;

            try {
                call = m_game.encounter(trigger.code, guest.card, m_state, time.game, reads, m_values);
            } catch (const std::runtime_error&) {
                continue; // A failed poll: like a false guard.
            }

            if (call && holds(m_state, *call, context(), reads)) {
                play(*call, reads, time);
                return;
            }
        }
    }

    /// The shared values as this device holds them, or null in a game without any.
    shared::Held* shared() const {
        return m_held.get();
    }

    /**
     * Takes a write heard from another device; false if it is not held. One of this device's own, from before it lost
     * its journal, goes into its journal again.
     */
    bool take(const shared::Write& write, std::uint32_t) override {
        if (write.device != m_owner)
            return m_held->hold(write);

        LocalRecords::Bytes bytes;

        if (write.number != m_held->heard(m_owner) + 1 || !m_journal.append(LocalRecords::encode(write, bytes)))
            return false;

        wrote(write);
        return true;
    }

    /// Takes the root's answer to everyone's writes.
    void take(const shared::Confirmation& answer, std::uint32_t session) override {
        const auto before = m_held->number();
        m_held->confirm(answer);

        if (m_held->number() == before)
            return;

        if (m_held->heard(m_owner) < m_written)
            retake();

        if (!m_saved_at || session - *m_saved_at >= save_ms) {
            m_saved_at = session;
            save();
        }
    }

    std::uint32_t number() const override {
        return m_held->number();
    }

    shared::Confirmation answer(std::uint32_t) override {
        return m_held->confirmation();
    }

    std::vector<shared::Counter> uncounted() const override {
        return m_held->uncounted();
    }

    shared::WriteNumber heard(DeviceId device) const override {
        return m_held->heard(device);
    }

    shared::WriteNumber counted(DeviceId device) const override {
        return m_held->counted(device);
    }

    /// This device's own is in its journal if `Held` combined it.
    std::optional<shared::Write> held(DeviceId device, shared::WriteNumber number) const override {
        auto out = m_held->write(device, number);

        if (out || device != m_owner || number > m_written || number <= m_held->counted(m_owner))
            return out;

        m_journal.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] == LocalRecords::write_kind) {
                if (auto write = LocalRecords::write(bytes, m_owner); write.number == number)
                    out = std::move(write);
            }

            return !out;
        });

        return out;
    }

    /**
     * Tries the rule of the first timer that ran out by this game time, if any, once, as an input's. If it is refused,
     * for whatever reason, the class's event that spends the timer follows (docs/rules.md#timers). A full journal stops
     * the device instead.
     */
    Result due(bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        const auto due = m_game.due(m_state, time.game);

        if (!due)
            return Result::Ignored;

        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.scheduled(*due, m_state, time.game, reads, m_values);

            if (call)
                call = first_arm(*call, m_state, time.game, reads);
        } catch (const HardError&) {
            throw; // An arm's logic failed, not its poll.
        } catch (const std::runtime_error&) {
            call.reset(); // A failed poll: refused, like a false guard.
        }

        if (call && play(*call, reads, reads.time) == Result::Applied)
            return Result::Applied;

        if (const auto spending = m_game.spending(*due); spending && !m_full) {
            if (const auto spent = m_game.scheduled(*spending, m_state, time.game, reads, m_values))
                play(*spent, reads, reads.time);
        }

        return m_full ? Result::Full : Result::Refused;
    }

    /**
     * The ticks whose period has come by `time.game`, each made at its period's exact game time, in order of those
     * times and then of code. A tick that missed several periods (the device was busy) fires once, at the latest; the
     * first period after a boot or a new session is the first after the game time then, so periods that passed while the
     * device was off are not made up. A firing whose guard is false, or whose poll fails, is not journaled and waits
     * for the next period. The firings of one period merge into the open run, or open one, when they may
     * (`merge`); otherwise each is its own event. Call it only while the session is active. Returns the firings applied.
     */
    std::size_t tick(bayou::DeviceTime time) {
        const auto due = m_interactions.due(time.game);
        std::size_t applied = 0;

        for (std::size_t first = 0, last = 0; first < due.size(); first = last) {
            while (last < due.size() && due[last].first == due[first].first)
                ++last;

            applied += fire(std::span(due).subspan(first, last - first), time);
        }

        own(time);
        return applied;
    }

    /**
     * Timeline event `number` with its type and data, applied at the device's game time; only the next one is taken. A
     * lasting one starts, and is underway until it ends (`end`); one `pending`, prepared for later, is held with no
     * reaction until it begins (`begin`). docs/sessions.md#lasting-events.
     */
    Result timeline_event(std::uint32_t number, std::uint8_t type, std::span<const std::uint8_t> data,
                          bayou::DeviceTime time, bool pending = false) {
        if (number != m_timeline_events + 1)
            return Result::Ignored;

        using Kind = LocalRecords::TimelineEvent::Kind;
        return apply_timeline(number, type, data, time, pending ? Kind::Pending : Kind::Apply);
    }

    /// The timeline events underway: lasting ones started and not ended, and prepared ones not yet begun.
    const bayou::OngoingEvents& ongoing() const {
        return m_ongoing;
    }

    /// The pending timeline event `number` begins: its time came, at game time `time.game` (`timeline_event`).
    Result begin(std::uint32_t number, bayou::DeviceTime time) {
        const auto held = std::ranges::find(m_ongoing, number, &bayou::Ongoing::number);

        if (held == m_ongoing.end() || held->started)
            return Result::Ignored;

        const auto data = held->data;
        return apply_timeline(number, held->type, data, time, LocalRecords::TimelineEvent::Kind::Begin);
    }

    /// The pending timeline event `number` is dropped: its entry was cancelled before its time.
    Result drop(std::uint32_t number, bayou::DeviceTime time) {
        const auto held = std::ranges::find(m_ongoing, number, &bayou::Ongoing::number);

        if (held == m_ongoing.end() || held->started)
            return Result::Ignored;

        const auto data = held->data;
        return apply_timeline(number, held->type, data, time, LocalRecords::TimelineEvent::Kind::Dropped);
    }

    /// The lasting timeline event `number` ends, at game time `time.game`: the class reacts to its end.
    Result end(std::uint32_t number, bayou::DeviceTime time) {
        const auto held = std::ranges::find(m_ongoing, number, &bayou::Ongoing::number);
        const auto lasting = held == m_ongoing.end() ? std::nullopt : m_game.lasting(held->type);

        if (!lasting || !held->started)
            return Result::Ignored;

        const auto data = held->data;
        return apply_timeline(number, lasting->end, data, time, LocalRecords::TimelineEvent::Kind::End);
    }

  private:
    /**
     * An `L` record of `kind` for timeline event `number`, its reaction to `type` run unless pending. As replay does
     * (`Replay::timeline_event`), the events underway change first, so the reaction reads a lasting event as underway at
     * its start and no longer at its end.
     */
    Result apply_timeline(std::uint32_t number, std::uint8_t type, std::span<const std::uint8_t> data,
                          bayou::DeviceTime time, LocalRecords::TimelineEvent::Kind kind) {
        using Kind = LocalRecords::TimelineEvent::Kind;

        if (m_full)
            return Result::Full;

        const auto before = m_ongoing;
        Replay::hold(m_ongoing, m_game, number, type, data, kind);
        auto candidate = m_state;
        Live reads(m_interactions, time);
        const auto values = kind == Kind::Pending || kind == Kind::Dropped ? std::nullopt : react(candidate, type, data, time.game, reads);

        // One that only what an open transaction holds back keeps from reacting waits until it ends.
        const bool held = !values && !m_book.escrows().empty() && reacts(type, data, time.game, reads);

        // A reaction whose requests find the outbox full waits with its timeline event, so replay meets the same
        // outcome.
        m_event_waits = held || !room(m_staged.count);

        if (m_event_waits) {
            m_ongoing = before;
            return Result::Full;
        }

        LocalRecords::Bytes bytes;
        const LocalRecords::TimelineEvent record{.number = number,
                                                 .type = type,
                                                 .game_time = time.game,
                                                 .reacted = values.has_value(),
                                                 .data = values.value_or(data),
                                                 .kind = kind};

        if (!journal(LocalRecords::encode(record, bytes))) {
            m_ongoing = before;
            return Result::Full;
        }

        ++m_sequence;

        if (record.numbered())
            ++m_timeline_events;

        if (kind == LocalRecords::TimelineEvent::Kind::End)
            ++m_ends;

        commit(candidate);
        return Result::Applied;
    }

  public:

    /**
     * Makes the `onEnter` and `onLeave` events of the neighbors that entered or left a binding of one since the last
     * call: a neighbor is in a binding while it is present, at most the binding's range away and its advertised values
     * pass the binding's `where`. Each change is its event, made for that neighbor, in the order found; an event whose
     * guard is false, or that finds the journal full, is not tried again for the same change. Call it only while the
     * session is active: a change during a pause is found at the first call after it, so a neighbor still there is entered
     * then and nothing fires late. `resumed` says the session was paused since the last call: a neighbor in a binding that
     * left and came back meanwhile is then the same visit, not a leave and an enter.
     */
    void meet(bayou::DeviceTime time, bool resumed = false) {
        for (const auto& change : m_interactions.meet(time.now, resumed)) {
            // The first arm of the binding whose guard holds runs, and no other.
            for (const auto code : change.codes) {
                if (encounter(code, change.owner, time))
                    break;
            }
        }
    }

    /**
     * Applies the root's correction `correction`; `PartialSession` passes one of a pause only while the session is
     * paused at it, a live one at once. One newer than the last applied is journaled as an `X` record, which goes to the
     * root like any record and is its delivery, and sets the values it names, or runs the merge it names on this
     * device's own state (docs/full-root.md). An open run of ticks is journaled first, so that the root replays both in
     * the same order. Ignored: applied already, or another device's.
     */
    Result correct(const Correction& correction) {
        if (m_full)
            return Result::Full;

        if (correction.number <= m_corrected || correction.device != m_owner)
            return Result::Ignored;

        close();

        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        correction.apply(m_game, candidate);

        if (correction.event)
            Replay::run_merge(m_game, m_session, m_owner, {.sequence = m_sequence}, candidate, correction);

        std::array<std::uint8_t, Correction::max_bytes> bytes{};
        const auto encoded = correction.encode(bytes);
        m_staged.reset();

        if (!encoded || !journal(*encoded))
            return Result::Full;

        m_corrected = correction.number;
        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// The number of the newest correction applied.
    std::uint32_t corrected() const {
        return m_corrected;
    }

    const State& state() const {
        return m_state;
    }

    /// Value `index` of the state: a scalar field, or past them an own component (`Game::value`).
    std::uint64_t value(std::size_t index) const {
        return m_game.value(m_state, index);
    }

    /// What the device's open transactions reserve in its fields, the sum of the changes they hold back: units still in
    /// `state()` that its own rules may not spend, and room they may not fill.
    Reserve reserved() const {
        Reserve out;

        for (const auto& escrow : m_book.escrows())
            reserve(out, escrow.changes, true);

        return out;
    }

    /// The next record's number, which `E`, each firing of a `C`, `L`, an ending and `X` take (`Replay`).
    std::uint32_t sequence() const {
        return m_sequence;
    }

    /// Timeline events applied.
    std::uint32_t timeline_events() const {
        return m_timeline_events;
    }

    /// Whether the journal refused a record: the device takes no input until a new session; for `Node::problem()`.
    bool full() const {
        return m_full;
    }

    /**
     * Parts of trades this device gave up since it booted, settled by their mode as `onPart` says, by `TransactionMode`:
     * trades that ended in doubt, for the simulator (`tet test --explore`, docs/tet.md#tet-test-folder---explore).
     */
    std::uint32_t given_up(bayou::TransactionMode mode) const {
        return m_given_up[static_cast<std::size_t>(mode)];
    }

    /// Trades this device started that failed since it booted, and the last of them, for the render (docs/screens.md).
    std::uint32_t failures() const {
        return m_failures;
    }

    std::optional<FailedTrade> last_failure() const {
        return m_failure;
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

    /// The session paused or resumed: the open run closes.
    void control() {
        close();
    }

    /// The firings held in the open run, applied but not yet journaled.
    std::size_t merged() const {
        return m_merge ? m_merge->count * m_merge->firings.size() : 0;
    }

    /// The bytes of transaction `type`'s data and offer, as an offer carries them, if this class takes part in it.
    std::optional<std::size_t> offer_bytes(std::uint8_t type) const {
        const auto* side = m_game.transaction(type, Role::Initiator);
        side = side ? side : m_game.transaction(type, Role::Responder);
        return side ? std::optional(side->sent_bytes()) : std::nullopt;
    }

    /**
     * An offer from neighbor `initiator`, the mesh's origin, to `responder`, the mesh's one target, of class
     * `initiator_class`, heard at `time` (see
     * docs/architecture.md). One for another device, of a type this class
     * does not respond to, or from another class is ignored. A duplicate gets the stored answer, an older one stale; a
     * new initiator that finds the responder table full or a timeline event waiting, or an accept that finds every
     * escrow slot taken, gets no answer, and the initiator sends it again; so does a duplicate of an accepted one whose
     * answer this device no longer holds. Otherwise it makes the type's answer, if it declares one, and is accepted or
     * refused (late, by the rule's guard or action tried on a copy, a write past a field's bounds or into what open
     * transactions reserve, or an answer it cannot make). A refused part journals nothing and owes its refuse; one accepted
     * holding nothing back journals its ending, which applies it, and then owes its accept; an accept that holds its part back (its response writes, or the initiator may decline) journals its held mark, keeps
     * an escrow in RAM that reserves its changes, applies nothing until its ending and sends
     * its accept, with its answer, with the escrow's resends. Applied when it answered.
     */
    Result offer(DeviceId initiator, DeviceId responder, std::size_t initiator_class, const OfferFrame& offer,
                 bayou::DeviceTime time) {
        const auto* side = m_game.transaction(offer.type, Role::Responder);
        const auto offered = offer.values();

        if (responder != m_owner || initiator == m_owner || !side || offered.size() != side->sent_bytes() ||
            side->counterpart_class != initiator_class)
            return Result::Ignored;

        if (const auto* last = m_book.last(initiator); last && offer.sequence <= last->sequence) {
            const auto kind = offer.sequence < last->sequence ? Kind::Stale
                              : last->accepted                ? Kind::Accept
                                                              : Kind::Refuse;

            // An open escrow resends its accept with its answer; once it ended, the answer is gone.
            if (kind != Kind::Accept || !side->checked())
                m_book.owe({.counterpart = initiator, .sequence = offer.sequence, .kind = kind, .type = offer.type});

            return Result::Ignored;
        } else if ((!last && !m_book.room(time.game)) || m_event_waits) {
            return Result::Ignored;
        }

        if (m_full)
            return Result::Full;

        auto accepted = false;
        auto candidate = m_state;
        std::vector<std::uint8_t> words(offered.begin(), offered.end());
        std::vector<std::uint8_t> physical; // What the response read of the device: its held mark keeps it.
        Writes writes;                      // What it writes of values that are not amounts.

        if (offer.give_up > time.game) {
            Live reads(m_interactions, time);
            std::optional<Game::Call> call;

            try {
                call = m_game.respond(offer.type, offered, m_values, &reads, time.game);
            } catch (const std::runtime_error&) {
                call.reset(); // A failed poll refuses, like a false guard.
            }

            const auto answer = answered(m_game, m_state, *side, offered, context(0, initiator));
            accepted = answer && call;

            if (accepted) {
                words.insert(words.end(), answer->begin(), answer->end());
                accepted = decide(m_game, candidate, *call, context(0, initiator), reads, &writes);
            }

            if (accepted) {
                const auto read = call->values.subspan(side->sent_bytes());
                physical.assign(read.begin(), read.end());
            }
        }

        // A new escrow needs a slot: with none free the offer goes unanswered, and the initiator sends it again.
        if (accepted && Replay::holds(*side) && m_book.full())
            return Result::Ignored;

        Report report{.transaction = offer.type,
                      .role = Role::Responder,
                      .ending = accepted ? Ending::Settled : Ending::Refused,
                      .sequence = offer.sequence,
                      .counterpart = initiator};
        std::ranges::copy(accepted ? std::span<const std::uint8_t>(words) : offered, report.data.begin());

        // A refused part did not happen: it journals nothing. An accepted part that holds nothing back journals its
        // ending before it answers; one that holds its part back journals its held mark.
        const auto ends = !accepted || !Replay::holds(*side);
        const auto held = ends ? Part{} : Part{.changes = Changes::between(m_game, m_state, candidate), .writes = writes};

        if (accepted && (ends ? !finish(report, held, time) : !hold(report, physical)))
            return Result::Full;

        m_book.resolve(
            {.initiator = initiator, .sequence = offer.sequence, .give_up = offer.give_up, .accepted = accepted});

        if (ends) {
            m_book.owe({.counterpart = initiator,
                        .sequence = offer.sequence,
                        .kind = accepted ? Kind::Accept : Kind::Refuse,
                        .type = offer.type});
            return Result::Applied;
        }

        // Applies nothing until its ending: its escrow holds its changes back, and its
        // accept goes out with the escrow's resends.
        m_book.add(held_escrow(report, held, later(time.game, side->give_up_ms)));
        return Result::Applied;
    }

    /**
     * An answer from neighbor `sender` heard at `time` (steps 3 to 5), with `values`, an accept's answer. To an open
     * offer of this device: accept settles it, but for
     * a type whose request tests the answer, which it tests again on `values` first: if it fails, the part ends
     * declined, as if it had not happened; refuse releases its reservations, stale gives it up. An accept for one it
     * closed gets the confirm again, a decline for one refused or declined, and else abandoned. To this device's escrow as a responder: confirm settles
     * it, decline ends it declined, abandoned ends it by its mode. Applied when its ending was journaled.
     */
    Result answer(DeviceId sender, const AnswerFrame::Answer& answer, bayou::DeviceTime time,
                  std::span<const std::uint8_t> values = {}) {
        if (answer.counterpart != m_owner || sender == m_owner)
            return Result::Ignored;

        const auto responder =
            answer.kind == Kind::Confirm || answer.kind == Kind::Abandoned || answer.kind == Kind::Decline;
        const auto initiator = responder ? sender : m_owner;
        const auto* escrow = m_book.find(responder ? Role::Responder : Role::Initiator, initiator, answer.sequence);

        if (!escrow || escrow->counterpart != sender) {
            if (answer.kind == Kind::Accept) {
                const auto ended = m_book.ended(sender, answer.sequence);
                m_book.owe({.counterpart = sender,
                            .sequence = answer.sequence,
                            .kind = ended == Ending::Settled ? Kind::Confirm
                                    : ended == Ending::Refused || ended == Ending::Declined ? Kind::Decline
                                                                                            : Kind::Abandoned});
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
        else if (answer.kind == Kind::Decline)
            ending = Ending::Declined;

        auto ended = *escrow;
        const auto& part = side(ended.type, ended.role);

        // The second part of the request's test, on the answer.
        if (answer.kind == Kind::Accept && part.checked()) {
            if (values.size() != part.answer_bytes())
                return Result::Ignored;

            std::ranges::copy(values, ended.data.begin() + static_cast<std::ptrdiff_t>(part.sent_bytes()));
            ended.data_bytes = static_cast<std::uint8_t>(part.word_bytes());

            if (!tested(m_game, m_state, part, ended.type, std::span(ended.data).first(ended.data_bytes),
                        context(0, sender)))
                ending = Ending::Declined;

            // Amounts from the answer are made now, in the step that settles, on the fields as they are, beside what
            // its other open transactions reserve: what it cannot pay declines.
            if (ending == Ending::Settled && part.late) {
                const auto in_force = context(0, sender);
                reserve(m_reserve, escrow->changes, false);
                const auto changes = requested(m_game, m_state, reported(ended, Ending::Settled), in_force);

                if (changes)
                    ended.changes = *changes;
                else
                    ending = Ending::Declined;
            }
        }

        return end(ended, ending, time) ? Result::Applied : Result::Full;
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

    /// A frame `exchange` wrote: its bytes, and the devices it is for, which the mesh's header names.
    struct Exchanged {
        std::size_t bytes = 0;
        std::span<const DeviceId> to;
    };

    /**
     * Writes one `0xc6` frame of the answers owed and the accepts due again, to up to `AnswerFrame::max_targets`
     * neighbours at once, or else one `0xc5` frame of the first offer due, to its responder, into `output`: an offer
     * only for the oldest open transaction with its responder, either only while the counterpart is a neighbor, each
     * sent again after 1 s, doubling to 8 s. Nothing if none is due. The devices it is for stay valid until the next.
     */
    std::optional<Exchanged> exchange(std::uint64_t now, std::span<std::uint8_t> output) {
        const auto limit = std::min(output.size(), frame_bytes);
        AnswerFrame answers{.session = m_session};
        std::size_t owed = 0;

        for (const auto& answer : m_book.owed()) {
            if (!answers.fits(answer, limit) || !answers.add(answer))
                break;

            ++owed;
        }

        for (auto& escrow : m_book.escrows()) {
            if (escrow.role != Role::Responder || !due(escrow, now))
                continue;

            // Its answer follows the data and the offer in its words.
            const auto& part = side(escrow.type, escrow.role);
            const auto answer = std::span(escrow.data).subspan(part.sent_bytes(), part.answer_bytes());
            const AnswerFrame::Answer accept{.counterpart = escrow.initiator,
                                             .sequence = escrow.sequence,
                                             .kind = Kind::Accept,
                                             .type = escrow.type,
                                             .value_bytes = static_cast<std::uint8_t>(answer.size())};

            if (!answers.fits(accept, limit) || !answers.add(accept, answer))
                break;

            sent(escrow, now);
        }

        if (answers.count) {
            m_book.sent(owed);
            const auto written = answers.write(output.first(limit));

            if (!written)
                return std::nullopt;

            std::ranges::copy(answers.to(), m_exchange_to.begin());
            return Exchanged{.bytes = *written, .to = std::span(m_exchange_to).first(answers.to().size())};
        }

        for (auto& escrow : m_book.escrows()) {
            OfferFrame offer{.session = m_session,
                             .class_index = m_carrier.class_index(),
                             .type = escrow.type,
                             .sequence = escrow.sequence,
                             .give_up = escrow.deadline};

            if (escrow.role != Role::Initiator || !m_book.first_with(escrow) || !due(escrow, now))
                continue;

            // The data and the offer.
            offer.data_bytes = static_cast<std::uint8_t>(side(escrow.type, escrow.role).sent_bytes());
            std::copy_n(escrow.data.begin(), offer.data_bytes, offer.data.begin());

            if (const auto written = offer.write(output.first(limit))) {
                sent(escrow, now);
                m_exchange_to[0] = escrow.counterpart;
                return Exchanged{.bytes = *written, .to = std::span(m_exchange_to).first(1)};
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
    /// A transaction an event starts: its type, the neighbor, its data and offer, and the event's game time.
    struct Start {
        std::uint32_t type = 0;
        DeviceId owner = 0;
        std::uint32_t game_time = 0;
        std::uint8_t data_bytes = 0;
        std::array<std::uint8_t, bayou::device_limits::transaction_word_bytes> data{}; ///< Its data, then its offer.
    };

    /// What a rule emitted while it ran: a device's requests, the transaction it starts and what it changes in shared
    /// values (`write`, its event and time set once it applies), kept until it is applied.
    struct Staged final : bayou::Effects {
        std::size_t count = 0;
        std::array<typename Outbox::Request, Outbox::capacity> requests{};
        std::optional<Start> started;
        shared::Write write;
        bool overflow = false;

        void reset() {
            count = 0;
            started.reset();
            write.event = 0;
            write.when = 0;
            write.parts.clear();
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

        void share(const shared::Part& part) override {
            // The build counts an action's; a callback's that does more stops the game. The device's own values follow
            // (`stage`), within the rest of `max_parts`.
            if (write.parts.size() == shared::Write::max_game_parts)
                throw std::runtime_error("an event changes too many shared values");

            write.parts.push_back(part);
        }
    };

    using Live = Interactions::Live;


    /// One firing of an open run: its tick's code and recorded values.
    struct Firing {
        std::uint8_t code = 0;
        std::vector<std::uint8_t> values{};

        bool operator==(const Firing&) const = default;
    };


    /// What boot learns besides the state: requests made, and the requests the outbox holds again.
    struct Boot {
        std::optional<std::size_t> first_unsynced;        ///< Index of the session's oldest unacknowledged `R`.
        std::uint32_t made = 0;                           ///< Requests made, as replay counts them.
        std::vector<typename Outbox::Request> unsynced{}; ///< `R` records from `first_unsynced` on.
        std::vector<typename Outbox::Request> pending{};  ///< Requests replay made whose `R` record is not seen yet.
        shared::Write unwritten{}; ///< The write of the last event whose `W` is not seen yet; numbered 0 if none.
    };

    /// What `late` last saw: the timeline's entries and the timeline events applied.
    struct Seen {
        std::size_t entries = 0;
        std::uint32_t events = 0;
        std::uint32_t ends = 0; ///< Lasting events ended (`m_ends`): an end heard late is judged too.

        bool operator==(const Seen&) const = default;
    };

    struct Judging {
        Seen seen{};
        std::uint32_t judged = 0; ///< The id of the newest record judged: those after it are new.
    };

    /// Records for `LateEntries::judge`: from a play before the first that may change, after the newest `U`.
    struct Gathered {
        Replay::Played base{};
        std::vector<std::vector<std::uint8_t>> records{};
        std::size_t fresh = 0;   ///< The first record not judged before, in `records`.
        std::uint32_t floor = 0; ///< The newest `U`'s time.
    };

    Game& m_game;
    DeviceJournal& m_journal;
    StateCarrier& m_carrier;
    Outbox& m_outbox;
    std::uint32_t m_session = 0;
    DeviceId m_owner = 0;
    State m_state{};
    State m_initial{}; ///< The class's initial state in this session.
    std::optional<Judging> m_late; ///< Late entries judged so far; none before the first `late` after `open`.
    std::uint32_t m_sequence = 1;
    std::uint32_t m_timeline_events = 0;
    std::uint32_t m_ends = 0; ///< Lasting events this device ended since it opened the session, for `late`.
    /// The timeline events underway, as replay's `Played::ongoing`: what `.active()` reads, and what ends or begins by
    /// the device's clock (`ended`, `begin`, `end`).
    bayou::OngoingEvents m_ongoing{};
    std::size_t m_since = 0;    ///< Game records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Events and timeline events the last open replayed.
    std::uint32_t m_corrected = 0; ///< The number of the newest pause correction applied.
    bool m_full = false;
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    Staged m_staged{}; ///< Reused: one record's requests while it runs.
    std::unique_ptr<shared::Held> m_held; ///< The shared values, in a game with any.
    std::vector<std::int32_t> m_own;    ///< The values of this device that `all` reads, as it last wrote them.
    shared::WriteNumber m_written = 0;  ///< The number of this device's newest write,
    std::uint32_t m_written_at = 0;     ///< and when it happened.
    std::optional<std::uint32_t> m_saved_at; ///< When the root's answer was last saved.

    /**
     * One of this device's records in a visit, until the visit is journaled: the `E` of its `onEnter` (`code` not 0),
     * or a transaction's ending, its `R` record the one request in `sent`; `state` after it.
     */
    struct Candidate {
        std::uint8_t code = 0;
        std::vector<std::uint8_t> values{};
        std::uint32_t made = 0;
        State state{};
        bayou::Host::Held sent{};
    };

    std::vector<Candidate> m_candidates;
    bayou::Host::Held m_sent;                  ///< The requests a visit's guest sent.
    Interactions m_interactions;
    std::optional<Interactions::Live> m_visit; ///< What this device reads in a visit, from `begin`.
    std::optional<TickRun<Firing>> m_merge; ///< The open run of tick firings, applied but not journaled, if any.
    std::uint32_t m_made = 0;               ///< The session clock at the open run's first period.
    Transactions m_book;              ///< Escrows, closed and resolved transactions, answers owed.
    std::array<DeviceId, AnswerFrame::max_targets> m_exchange_to{}; ///< The devices the last exchanged frame is for.

    /**
     * The outcomes a live rule's tests must also hold on (`bayou::Outcomes`): of the open parts that hold back writes
     * of values that are not amounts, each combination of them settled, those writes made in the parts' order on the
     * state; numbers are bounded by their reservation instead. Replay has none: a rule whose test held on every outcome
     * held on the state. At most `escrows` parts, so 2^4 − 1 outcomes besides the state.
     */
    class HeldOutcomes final : public bayou::Outcomes {
      public:
        HeldOutcomes(const Game& game, const Transactions& book) : m_game(game), m_book(book) {}

        std::size_t count() const override {
            return (std::size_t{1} << parts()) - 1;
        }

        void make(std::size_t index, std::span<std::uint8_t> state) const override {
            const auto settled = index + 1;
            std::size_t part = 0;
            State made{};
            std::ranges::copy(state.first(made.size()), made.begin());

            for (const auto& escrow : m_book.escrows()) {
                if (escrow.writes.empty())
                    continue;

                if ((settled >> part++) & 1)
                    escrow.writes.apply(m_game, made);
            }

            std::ranges::copy(made, state.begin());
        }

      private:
        static_assert(bayou::device_limits::escrows <= 4, "a test holds on at most 16 outcomes");

        const Game& m_game;
        const Transactions& m_book;

        std::size_t parts() const {
            return static_cast<std::size_t>(std::ranges::count_if(
                m_book.escrows(), [](const Transactions::Escrow& escrow) { return !escrow.writes.empty(); }));
        }
    };

    HeldOutcomes m_outcomes{m_game, m_book}; ///< What `context` gives a live rule's tests besides the state.
    Reserve m_reserve;                ///< What a rule run sees reserved (`context`).
    bool m_event_waits = false;       ///< The next timeline event waits for the open transactions: none is added.
    std::uint32_t m_failures = 0;           ///< Trades this device started that failed (`failures`).
    std::array<std::uint32_t, 2> m_given_up{}; ///< Parts given up, by mode (`given_up`).
    std::optional<FailedTrade> m_failure; ///< The last of them.

    /// A trade of type `type` this device started ended with `ending` without settling: tells the render.
    void failed(std::uint8_t type, Ending ending) {
        ++m_failures;
        m_failure = FailedTrade{.type = type,
                                .why = ending == Ending::Refused    ? FailedTrade::Why::Refused
                                       : ending == Ending::Declined ? FailedTrade::Why::Declined
                                                                    : FailedTrade::Why::NoAnswer};
    }

    /**
     * Whether what a run of a visit sent fits after what the visit holds: valid requests that, with the ending of the
     * one transaction it may start, fit the outbox.
     */
    bool fits(const bayou::Host::Held& sent) {
        auto count = m_sent.requests.size() + sent.requests.size();

        // A part's ending stays on this device.
        for (const auto& candidate : m_candidates)
            count += static_cast<std::size_t>(std::ranges::count_if(
                candidate.sent.requests, [](const auto& request) { return request.first != Report::type; }));

        m_staged.reset();
        sent.pass(m_staged);
        const auto valid = !m_full && !m_staged.overflow && sent.starts.size() <= 1;
        m_staged.reset();
        return valid && room(count);
    }

    /// This device's state after the visit's records so far.
    const State& current() const {
        return m_candidates.empty() ? m_state : m_candidates.back().state;
    }

    /// The visit's records so far, which come before the next.
    std::uint32_t ahead() const {
        return static_cast<std::uint32_t>(m_candidates.size());
    }

    /// Stages the ending of this device's part `report` of a transaction with a visit's guest, which makes `changes`,
    /// reading `reads`, as its next record.
    void stage(Report report, const Part& part, const bayou::Reads& reads) {
        Candidate ending{.state = current()};
        report.visit = true;
        const auto rest = ended(ending.state, report, part, reads, ahead());
        const auto encoded = report.encode();
        std::vector<std::uint8_t> data(encoded.begin(), encoded.end());
        data.insert(data.end(), rest.begin(), rest.end());
        ending.sent.request(Report::type, data);
        m_candidates.push_back(std::move(ending));
    }

    /**
     * The guest's run started transaction `start` with this device: resolved whole at once (docs/cards.md), this
     * device making its answer and deciding as a responder does, reading the guest, the guest testing its request on
     * the answer, and this device ending its part as its next record, and the guest's part ending with it in its slot.
     * A refused trade, or a request that fails on the answer, which declines, did not happen: neither side records or
     * changes anything. False, refusing the run, if the start names
     * another device or the guest cannot make its request's changes.
     */
    bool respond(const bayou::Host::Held::Start& start, Guest& guest) {
        const auto* side = m_game.transaction(start.type, Role::Responder);
        const auto* theirs = guest.game.transaction(start.type, Role::Initiator);

        if (start.owner != m_owner || !side || !theirs || start.data.size() != side->sent_bytes())
            return false;

        auto trial = current();
        auto data = start.data;
        const auto own = context(ahead(), guest.card);
        const auto card = guest.context();

        const auto sent = data;
        const auto answer = answered(m_game, trial, *side, sent, own);
        if (answer)
            data.insert(data.end(), answer->begin(), answer->end());

        Report report{.transaction = static_cast<std::uint8_t>(start.type), .counterpart = m_owner};
        std::ranges::copy(data, report.data.begin());

        // What the guest pays: amounts from the answer are known within the visit.
        const auto changes = requested(guest.game, guest.slot.state, report, card);

        if (!changes && !theirs->late)
            return false;

        std::optional<Game::Call> call;

        try {
            call = m_game.respond(start.type, sent, m_values, &*m_visit, m_visit->time.game);
        } catch (const std::runtime_error&) {
            call.reset(); // A failed poll refuses, like a false guard.
        }

        Writes writes;
        auto accepted = answer && call && decide(m_game, trial, *call, own, *m_visit, &writes);
        const auto declined = accepted && (!changes || !tested(guest.game, guest.slot.state, *theirs, start.type, data,
                                                               guest.context(m_owner)));
        accepted = accepted && !declined;

        // A refused or declined trade did not happen: neither side records or changes anything.
        if (!accepted)
            return true;

        report.role = Role::Responder;
        report.ending = Ending::Settled;
        report.sequence = guest.slot.events;
        report.counterpart = guest.card;
        stage(report,
              Replay::holds(*side) ? Part{.changes = Changes::between(m_game, current(), trial), .writes = writes}
                                   : Part{},
              *m_visit);

        // The guest's part takes the next card event number, as any run of its logic.
        changes->apply(guest.game, guest.slot.state);
        ++guest.slot.events;
        return true;
    }

    /**
     * This device's `onEnter` started transaction `start` with the guest: resolved whole at once, the guest making its
     * answer and deciding on its card state as a responder does, its accepted part taking a card event number, this
     * device testing its request on the answer, and its part ending after its `E`, as its next record. A refused trade,
     * or a request that fails on the answer, which declines, did not happen: neither side records or changes anything,
     * and the render hears of it. False if the start names another device, or this device lacks
     * the funds for its changes.
     */
    bool initiate(const bayou::Host::Held::Start& start, Guest& guest) {
        const auto* side = m_game.transaction(start.type, Role::Initiator);
        const auto* theirs = guest.game.transaction(start.type, Role::Responder);

        if (start.owner != guest.card || !side || !theirs || start.data.size() != side->sent_bytes())
            return false;

        auto data = start.data;
        const auto own = context();
        const auto card = guest.context(m_owner);

        const auto sent = data;
        const auto answer = answered(guest.game, guest.slot.state, *theirs, sent, card);
        if (answer)
            data.insert(data.end(), answer->begin(), answer->end());

        Report report{.transaction = static_cast<std::uint8_t>(start.type),
                      .role = Role::Responder,
                      .ending = Ending::Settled,
                      .sequence = m_sequence + ahead() - 1,
                      .counterpart = guest.card};
        std::ranges::copy(data, report.data.begin());

        const auto changes = requested(m_game, current(), report, own);

        if (!changes && !side->late)
            return false;

        report.counterpart = m_owner;
        auto state = guest.slot.state;
        std::optional<Game::Call> call;

        try {
            call = guest.game.respond(start.type, sent, m_values, &guest.reads);
        } catch (const std::runtime_error&) {
            call.reset();
        }

        auto accepted = answer && call && decide(guest.game, state, *call, card, guest.reads);
        const auto declined =
            accepted && (!changes || !tested(m_game, current(), *side, start.type, data, context(0, guest.card)));
        accepted = accepted && !declined;

        // A refused or declined trade did not happen: nothing is recorded, and the render hears of it.
        if (!accepted) {
            failed(static_cast<std::uint8_t>(start.type), declined ? Ending::Declined : Ending::Refused);
            return true;
        }

        guest.slot.state = state;
        ++guest.slot.events;
        report.role = Role::Initiator;
        report.ending = Ending::Settled;
        report.counterpart = guest.card;
        stage(report, {.changes = *changes}, *m_visit);
        return true;
    }

    /// Makes `onEnter` or `onLeave` arm `code` for neighbor `owner`, applied or refused; false if its guard is false.
    bool encounter(std::uint32_t code, DeviceId owner, bayou::DeviceTime time) {
        Live reads(m_interactions, time);
        std::optional<Game::Call> call;

        try {
            call = m_game.encounter(code, owner, m_state, time.game, reads, m_values);
        } catch (const std::runtime_error&) {
            return false; // A failed poll: refused, like a false guard.
        }

        if (!call || !holds(m_state, *call, context(), reads))
            return false;

        play(*call, reads, reads.time);
        return true;
    }

    /**
     * Of the arms of `call`'s branched event or tick, the first whose guard holds on `state`, in `m_values`; the first
     * arm when none does (docs/rules.md). `call` when its event does not branch.
     */
    std::optional<Game::Call> first_arm(const Game::Call& call, const State& state, std::uint32_t game_time,
                                        const bayou::Reads& reads,
                                        std::optional<bayou::ExecutionContext> at = std::nullopt) {
        const auto checked = at ? *at : context();
        return m_game.first_arm(call, state, game_time, reads, m_values,
                                [&](const Game::Call& arm) { return holds(state, arm, checked, reads); });
    }

    /// Whether `call`'s guard holds on `state`; nothing changes.
    bool holds(const State& state, const Game::Call& call, const bayou::ExecutionContext& context,
               const bayou::Reads& reads) {
        auto probe = state;
        bayou::Host::Held sent;
        return m_game.execute(probe, call, context, reads, sent, Game::Phases::Guard) == Game::Outcome::Applied;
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
                .epoch = m_session,
                .origin_identity = m_owner,
                .owner_identity = m_owner,
                .outgoing = std::span(m_reserve.out).first(m_game.field_count()),
                .incoming = std::span(m_reserve.in).first(m_game.field_count()),
                .counterpart = counterpart,
                .outcomes = m_outcomes.count() ? &m_outcomes : nullptr,
                .ongoing = &m_ongoing};
    }

    /**
     * Whether `requests` more fit the outbox's 64 unacknowledged; after a restart the journal holds the same count.
     * Always under a full root, where no request goes through the outbox. A part's ending never takes room.
     * @throws HardError With `Error::Requests` if they would number past `max_request_sequence`: a sequence never
     * wraps.
     */
    bool room(std::size_t requests) const {
        if (uploads)
            return true;

        if (requests > max_request_sequence - m_outbox.made())
            throw HardError(Error::Requests, "the session's 4,294,967,295 requests are made");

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

        if (!reaction || m_game.execute(candidate, *reaction, context(), live, m_staged) != Game::Outcome::Applied ||
            m_staged.overflow) {
            candidate = m_state;
            m_staged.reset();
            return std::nullopt;
        }

        return m_game.inputs(*reaction);
    }

    /// Whether the class would react to a timeline event with data `data` if nothing were reserved.
    bool reacts(std::uint8_t type, std::span<const std::uint8_t> data, std::uint32_t game_time,
                const bayou::Reads& live) {
        auto trial = m_state;
        bayou::Host::Held sent;
        auto free = context();
        free.outgoing = {};
        free.incoming = {};
        free.outcomes = nullptr;

        try {
            const auto reaction = m_game.reaction(type, data, game_time, m_values, &live);
            return reaction && m_game.execute(trial, *reaction, free, live, sent) == Game::Outcome::Applied;
        } catch (const std::runtime_error&) {
            return false; // A failed poll.
        }
    }

    /**
     * Runs an event on a copy of the state and journals it. One that starts a transaction runs its request on a copy of
     * what it left and holds back the difference (step 1): it is refused without a bound neighbor or if the request
     * cannot apply; when no escrow slot is free, the oldest open transaction is given up first and the event run again on
     * the state that left.
     */
    Result play(const Game::Call& call, const bayou::Reads& reads, bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        auto candidate = m_state;
        m_staged.reset();

        if (m_game.execute(candidate, call, context(), reads, m_staged) != Game::Outcome::Applied || m_staged.overflow)
            return Result::Refused;

        // None starts while a timeline event waits.
        if (!room(m_staged.count) || (m_staged.started && m_event_waits))
            return Result::Full;

        m_staged.write.event = static_cast<std::uint8_t>(call.code);
        stage(candidate, m_staged.write);
        // One time for both its records, no earlier than the last write's: the session clock may step back.
        const auto made = std::max({m_written_at, time.session, heard(time.session)});
        m_staged.write.when = made;
        auto started = m_staged.started;
        const auto* starts = started ? m_game.transaction(started->type, Role::Initiator) : nullptr;

        if (started && (!starts || started->owner == 0))
            return Result::Refused;

        // One at a time of a rule with a neighbor, so that a tick or a held button does not pay again and again for an
        // answer that does not come.
        if (started && std::ranges::any_of(m_book.escrows(), [&](const Transactions::Escrow& open) {
                return open.role == Role::Initiator && open.type == started->type &&
                       open.counterpart == started->owner;
            }))
            return Result::Refused;

        std::optional<Changes> changes;

        if (started) {
            // The fields its offer passes on, with its other open transactions' reservations applied.
            pass_on(m_game, candidate, starts->offer_list(), starts->data_bytes(), started->data, context());
            Report report{.transaction = static_cast<std::uint8_t>(started->type), .counterpart = started->owner};
            report.data = started->data;
            // What it knows now: amounts from the answer at their entries' minimums, made true at the accept.
            least(*starts, report.data);
            changes = requested(m_game, candidate, report, context());

            if (!changes)
                return Result::Refused;
        }

        // Giving up writes the outcome action's values where `call`'s may be: they are kept apart first.
        if (started && m_book.full()) {
            const std::vector<std::uint8_t> values(call.values.begin(), call.values.end());

            if (!give_up(m_book.oldest(), time))
                return Result::Full;

            return play({.entry = call.entry, .code = call.code, .values = values}, reads, time);
        }

        LocalRecords::Bytes bytes;

        if (!journal(LocalRecords::encode(LocalRecords::Event{.code = static_cast<std::uint8_t>(call.code),
                                                              .values = call.values,
                                                              .made = made,
                                                              .write = linked()},
                                          bytes)))
            return Result::Full;

        if (started) {
            Transactions::Escrow escrow{.type = static_cast<std::uint8_t>(started->type),
                                        .role = Role::Initiator,
                                        .initiator = m_owner,
                                        .sequence = m_sequence,
                                        .counterpart = started->owner,
                                        .deadline = later(started->game_time, starts->give_up_ms),
                                        .data_bytes = started->data_bytes,
                                        .data = started->data,
                                        .changes = *changes};
            m_book.add(escrow);
        }

        ++m_sequence;
        commit(candidate);
        return Result::Applied;
    }

    /// `game_time` plus `ms`, saturating.
    static std::uint32_t later(std::uint32_t game_time, std::uint32_t ms) {
        return game_time > 0xffffffffu - ms ? 0xffffffffu : game_time + ms;
    }

    /// This class's side `role` of transaction `type`. @throws std::runtime_error If it takes none.
    const Side& side(std::uint8_t type, Role role) const {
        const auto* found = m_game.transaction(type, role);

        if (!found)
            throw std::runtime_error("a transaction this class does not take");

        return *found;
    }

    /**
     * Whether a responder of `game` on `state`, a trial, accepts with its rule `call` and `context`: its guard, then its
     * action, within its fields' bounds and what `context` reserves. If so `state` is what it left.
     */
    static bool decide(Game& game, State& state, const Game::Call& call, const bayou::ExecutionContext& context,
                       const bayou::Reads& reads, Writes* writes = nullptr) {
        auto probe = state;
        bayou::Host::Held sent;

        if (game.execute(probe, call, context, reads, sent, Game::Phases::Guard) != Game::Outcome::Applied)
            return false;

        auto exact = context;
        exact.exact = true;
        return conclude(game, state, call, exact, reads, Game::Phases::Action, writes);
    }

    /**
     * What the part `report` of an initiator of `game` changes if the other side agrees: its request run once, on a copy
     * of `state`, its event's result. Nothing if that cannot apply: a write past a field's bounds, or of
     * what other open transactions reserve.
     * @throws HardError With `Error::Logic` if it writes a value that is not an amount (a JS callback's, which the build
     * does not see): a request's changes are amounts only.
     */
    static std::optional<Changes> requested(Game& game, const State& state, const Report& report,
                                            bayou::ExecutionContext context) {
        const auto& side = *game.transaction(report.transaction, Role::Initiator);
        // All its words: the request reads no answer (the build refuses it), which is zeros until one comes.
        const auto data = std::span(report.data).first(side.word_bytes());
        std::vector<std::uint8_t> values(Game::max_record_bytes);
        auto after = state;
        context.counterpart = report.counterpart;
        context.exact = true;

        const auto call = game.outcome(Game::Entry::Settled, report.transaction, data,
                                       Game::RecordBytes(values.data(), values.size()));

        Writes writes;

        if (call && !conclude(game, after, *call, context, Replay::Recorded{}, Game::Phases::Both, &writes))
            return std::nullopt;

        if (!writes.empty())
            throw HardError(Error::Logic, "a transaction holds back a change that is no number's");

        return Changes::between(game, state, after);
    }

    /// Writes each answer entry of `side` at its minimum into `words`, after the data and the offer.
    static void least(const Side& side, std::span<std::uint8_t> words) {
        auto offset = side.sent_bytes();

        for (const auto& entry : side.answer_list()) {
            const auto width = bayou::value_width(entry.max);

            if (offset + width <= words.size())
                bayou::store_value(words, {.offset = static_cast<std::uint16_t>(offset), .width = width}, entry.min);

            offset += width;
        }
    }

    /**
     * The values of the entries of `list` (at `offset` in `words`) that pass a field of `state` on, as the sender's
     * other open transactions would leave them if they settled (`context`'s reservations applied), each within its
     * entry's range.
     */
    static void pass_on(const Game& game, const State& state, std::span<const Side::Datum> list, std::size_t offset,
                        std::span<std::uint8_t> words, const bayou::ExecutionContext& context) {
        for (const auto& entry : list) {
            const auto width = bayou::value_width(entry.max);

            if (entry.field && entry.field <= game.field_count() && offset + width <= words.size()) {
                const auto field = static_cast<std::size_t>(entry.field - 1);
                const auto out = field < context.outgoing.size() ? context.outgoing[field] : 0;
                const auto in = field < context.incoming.size() ? context.incoming[field] : 0;
                const auto at = game.value(state, field);
                const auto applied = (at > out ? at - out : 0) + in;
                bayou::store_value(words, {.offset = static_cast<std::uint16_t>(offset), .width = width},
                                   std::clamp<std::uint64_t>(applied, entry.min, entry.max));
            }

            offset += width;
        }
    }

    /**
     * The answer a responder of `game` on `state` makes to an offer of `side`'s type carrying `offered` (data, then
     * offer): its answer entry run on a copy, the fields it passes on with `context`'s reservations applied. Empty if
     * the type declares no answer; nothing if it cannot be made (an entry outside its range, a failed poll), or if it
     * is not the same on every outcome of the open held parts (`context.outcomes`), as a test that holds on some and
     * not others refuses: an `event.flag` of a field a held part writes, say.
     */
    static std::optional<std::vector<std::uint8_t>> answered(Game& game, const State& state, const Side& side,
                                                             std::span<const std::uint8_t> offered,
                                                             const bayou::ExecutionContext& context) {
        if (!side.checked())
            return std::vector<std::uint8_t>{};

        std::vector<std::uint8_t> values(Game::max_record_bytes);
        const auto call = game.outcome(Game::Entry::Answer, side.type, offered,
                                       Game::RecordBytes(values.data(), values.size()));
        auto alone = context;
        alone.outcomes = nullptr;
        const auto made = [&](const State& on) -> std::optional<std::vector<std::uint8_t>> {
            auto copy = on;
            bayou::Host::Held held;

            try {
                if (!call || game.execute(copy, *call, alone, Replay::Recorded{}, held, Game::Phases::Both) !=
                                 Game::Outcome::Applied || !held.replied || held.answer.size() != side.answer_bytes())
                    return std::nullopt;
            } catch (const std::runtime_error&) {
                return std::nullopt;
            }

            return held.answer;
        };
        auto answer = made(state);

        for (std::size_t i = 0; answer && context.outcomes && i < context.outcomes->count(); ++i) {
            auto outcome = state;
            context.outcomes->make(i, outcome);

            if (made(outcome) != answer)
                return std::nullopt;
        }

        if (answer)
            pass_on(game, state, side.answer_list(), 0, *answer, context);

        return answer;
    }

    /**
     * The second part of the request's test of an initiator of `game` on `state`, for transaction `type` whose words
     * (data, offer and the accept's answer) are `words`: true if it holds, or if the type has no test of the answer.
     */
    static bool tested(Game& game, const State& state, const Side& side, std::uint8_t type,
                       std::span<const std::uint8_t> words, const bayou::ExecutionContext& context) {
        std::vector<std::uint8_t> values(Game::max_record_bytes);
        const auto call =
            game.outcome(Game::Entry::Check, type, words, Game::RecordBytes(values.data(), values.size()));

        if (!call || !side.checked())
            return true;

        auto probe = state;
        bayou::Host::Held sent;
        return game.execute(probe, *call, context, Replay::Recorded{}, sent, Game::Phases::Guard) ==
               Game::Outcome::Applied;
    }

    /// Adds what `changes` reserve to `out`, or takes it away.
    void reserve(Reserve& out, const Changes& changes, bool add) const {
        for (const auto& change : changes.list()) {
            if (change.value < m_game.field_count())
                (change.gives ? out.out : out.in)[change.value] += add ? +change.units : -change.units;
        }
    }

    /**
     * What a part's ending does to `state` live, reading `reads`, as the `ahead`th record after the next. A side that
     * held its part back (`Replay::holds`) makes its `changes` as the ending says (`Replay::made`); a responder that
     * held nothing runs its rule's action, polling the
     * physical values it reads now. `report.acted` says whether an action applied: one that breaks a bound or eats
     * into a reservation is skipped. Returns what its record holds after the report.
     */
    std::vector<std::uint8_t> ended(State& state, Report& report, const Part& held, const bayou::Reads& reads,
                                    std::uint32_t ahead = 0) {
        const auto& part = side(report.transaction, report.role);
        const auto data = std::span(report.data).first(part.sent_bytes());
        const auto in_force = context(ahead, report.counterpart);
        report.acted = false;

        if (Replay::holds(part)) {
            const auto made = Replay::made(part, held, report.ending);
            made.apply(m_game, state);

            // Its own escrow reserves nothing for its action, as its part has ended: what it reserved, which an
            // initiator that took amounts from the answer made anew.
            if (const auto* open = m_book.find(report.role, report.role == Role::Initiator ? m_owner : report.counterpart,
                                               report.sequence))
                reserve(m_reserve, open->changes, false);

            return made.encode();
        }

        if (report.ending != Ending::Settled)
            return {};

        std::optional<Game::Call> call;

        try {
            call = m_game.respond(report.transaction, data, m_values, &reads);
        } catch (const std::runtime_error&) {
            call.reset(); // A failed poll skips the action, like a broken bound.
        }

        report.acted = call && conclude(m_game, state, *call, in_force, reads, Game::Phases::Action);

        if (!report.acted)
            return {};

        const auto physical = call->values.subspan(part.sent_bytes());
        return {physical.begin(), physical.end()};
    }

    /// Runs action `call` of `game` on `state` with `context`: applied only if it keeps its bounds and sends nothing.
    static bool conclude(Game& game, State& state, const Game::Call& call, const bayou::ExecutionContext& context,
                         const bayou::Reads& reads, Game::Phases phases, Writes* writes = nullptr) {
        auto after = state;
        bayou::Host::Held sent;

        if (game.execute(after, call, context, reads, sent, phases) != Game::Outcome::Applied ||
            !sent.requests.empty() || !sent.starts.empty())
            return false;

        if (writes)
            *writes = Writes::of(game, sent.writes);

        state = after;
        return true;
    }

    /**
     * Journals a part's ending `report` at `time` as an `R` record of type 0, numbered 0, and applies it. False if the
     * journal has no room: the part stays open. It stays on this device: the outbox never sees it, and under a full
     * root the record uplink carries the record.
     */
    bool finish(Report report, const Part& part, bayou::DeviceTime time) {
        if (m_full)
            return false;

        m_staged.reset();
        auto candidate = m_state;
        Live reads(m_interactions, time);
        const auto rest = ended(candidate, report, part, reads);
        const auto encoded = report.encode();
        typename Outbox::Request request{.type = Report::type, .data = {encoded.begin(), encoded.end()}};
        request.data.insert(request.data.end(), rest.begin(), rest.end());
        LocalRecords::Bytes bytes;

        if (!journal(LocalRecords::encode(request, bytes)))
            return false;

        // An open escrow's `P` waits for its removal (`end`), so that no held mark of it follows its ending.
        const auto initiator = report.role == Role::Initiator ? m_owner : report.counterpart;
        ++m_sequence;
        commit(candidate, !m_book.find(report.role, initiator, report.sequence));
        return true;
    }

    /**
     * Ends `escrow` live with `ending` at `time`: journals and applies its ending, then owes the answer that depends on
     * it. An initiator's part that was refused or declined did not happen: it releases what it reserved and journals
     * nothing; a held responder's decline journals its ending, which changes nothing, to end its held mark. An
     * initiator's failed part is told to the render. False if the outbox or the journal has no room.
     */
    bool end(Transactions::Escrow escrow, Ending ending, bayou::DeviceTime time) {
        const auto initiator = escrow.role == Role::Initiator;

        const auto trace = !initiator || (ending != Ending::Refused && ending != Ending::Declined);

        if (!trace)
            reserve(m_reserve, escrow.changes, false);
        else if (!finish(reported(escrow, ending), {.changes = escrow.changes, .writes = escrow.writes}, time))
            return false;

        m_book.remove(escrow.role, escrow.initiator, escrow.sequence);

        if (ending == Ending::GivenUp)
            ++m_given_up[static_cast<std::size_t>(side(escrow.type, escrow.role).mode)];

        if (trace && m_since >= snapshot_every)
            snapshot();

        if (initiator)
            m_book.close({.counterpart = escrow.counterpart, .sequence = escrow.sequence, .ending = ending});

        if (initiator && ending != Ending::Settled && ending != Ending::Abandoned)
            failed(escrow.type, ending);

        // A responder that holds its part back waits for the initiator to say whether it settled.
        if (initiator && side(escrow.type, escrow.role).responder_holds() &&
            (ending == Ending::Settled || ending == Ending::Abandoned || ending == Ending::Declined))
            m_book.owe({.counterpart = escrow.counterpart,
                        .sequence = escrow.sequence,
                        .kind = ending == Ending::Settled    ? Kind::Confirm
                                : ending == Ending::Declined ? Kind::Decline
                                                             : Kind::Abandoned});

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

    /**
     * What a held responder's part `report` changes, made again at boot from its `H` record on `state`, as record
     * `sequence`: its response's action on the offer and the `physical` values it read, as it ran when it accepted.
     * @throws std::runtime_error If it no longer applies.
     */
    Part remade(const State& state, std::uint32_t sequence, const Report& report,
                   std::span<const std::uint8_t> physical) {
        const auto& part = side(report.transaction, Role::Responder);
        std::vector<std::uint8_t> values(report.data.begin(),
                                         report.data.begin() + static_cast<std::ptrdiff_t>(part.sent_bytes()));
        values.insert(values.end(), physical.begin(), physical.end());
        const auto call = m_game.respond(report.transaction, values, m_values);
        const bayou::ExecutionContext in_force{
            .id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = sequence},
            .epoch = m_session,
            .origin_identity = m_owner,
            .owner_identity = m_owner,
            .counterpart = report.counterpart};
        auto after = state;
        bayou::Host::Held sent;

        if (!call || m_game.execute(after, *call, in_force, Replay::Recorded{}, sent, Game::Phases::Action) !=
                         Game::Outcome::Applied)
            throw std::runtime_error("a held part no longer applies");

        return {.changes = Changes::between(m_game, state, after), .writes = Writes::of(m_game, sent.writes)};
    }

    /// The escrow of a responder's part `report` that holds it back, which gives up at game time `deadline`.
    Transactions::Escrow held_escrow(const Report& report, const Part& part, std::uint32_t deadline) const {
        return {.type = report.transaction,
                .role = Role::Responder,
                .initiator = report.counterpart,
                .sequence = report.sequence,
                .counterpart = report.counterpart,
                .deadline = deadline,
                .data_bytes = static_cast<std::uint8_t>(side(report.transaction, Role::Responder).word_bytes()),
                .data = report.data,
                .changes = part.changes,
                .writes = part.writes};
    }

    /// The forms of an `H` record, the byte after its report: the response's reads, or its changes past a snapshot.
    static constexpr std::uint8_t held_reads = 0, held_changes = 1;

    /**
     * Journals a holding responder's accepted part `report` as held, an `H` record, before its accept leaves: the offer
     * (and answer) its report carries and the `physical` values its response read, from which a boot makes its changes
     * again (`remade`), as every record is replayed from what happened rather than what it changed. It applies and shows
     * nothing, and is neither synced nor sent, so the root never sees half a part; a boot that finds no ending after it
     * ends the part given up (`recover`). False if the journal refused it, which leaves the device full.
     */
    bool hold(const Report& report, std::span<const std::uint8_t> physical) {
        std::vector<std::uint8_t> bytes{held_reads};
        bytes.insert(bytes.end(), physical.begin(), physical.end());
        return append_held(report, bytes);
    }

    /**
     * Journals a held part again after a snapshot, with the `changes` it holds: the state its response read is behind
     * the snapshot, which a boot no longer replays, so recomputing them there would read a later state.
     */
    bool hold(const Report& report, const Part& part) {
        std::vector<std::uint8_t> bytes{held_changes};
        const auto encoded = part.encode();
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        return append_held(report, bytes);
    }

    /// Appends an `H` record of `report` and `rest`. False if the journal refused it, which leaves the device full.
    bool append_held(const Report& report, std::span<const std::uint8_t> rest) {
        if (m_full)
            return false;

        std::vector<std::uint8_t> bytes{LocalRecords::held_kind};
        const auto encoded = report.encode();
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        bytes.insert(bytes.end(), rest.begin(), rest.end());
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
     * as its own event, as when nothing merges. Each is made at its period's game time. Returns the firings applied.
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
            reads.ticking = true;
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(m_interactions.ticks()[i].code, m_state, time.game, reads, m_values);

                if (call)
                    call = first_arm(*call, m_state, time.game, reads);
            } catch (const HardError&) {
                throw; // An arm's logic failed, not its poll.
            } catch (const std::runtime_error&) {
                continue;
            }

            if (call && play(*call, reads, reads.time) == Result::Applied)
                ++applied;
        }

        return applied;
    }

    /**
     * Plays one period's ticks in RAM (docs/rules.md). The firings that apply extend
     * the open run when they are the run's next period, with its firings and recorded values and within its merge bound
     * (`TickRun::extends`); otherwise the open run closes and they open a new one. Nothing if a firing that applies has
     * an outward effect: it makes requests, starts a transaction, contributes to an LVar or changes an advertised
     * value, its ticks' periods differ, or the session would not fit one record. Its firings are then made as events.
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
            reads.ticking = true;
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(tick.code, candidate, time.game, reads, m_values);

                if (call)
                    call = first_arm(*call, candidate, time.game, reads,
                                     context(static_cast<std::uint32_t>(firings.size())));
            } catch (const HardError&) {
                throw; // An arm's logic failed, not its poll.
            } catch (const std::runtime_error&) {
                continue;
            }

            if (!call)
                continue;

            auto after = candidate;
            m_staged.reset();

            // Refused, by its guard or its action's arithmetic: not in this period, as it would not be journaled.
            if (m_game.execute(after, *call, context(static_cast<std::uint32_t>(firings.size())), reads, m_staged,
                               Game::Phases::Both) != Game::Outcome::Applied ||
                m_staged.overflow)
                continue;

            const auto alone = m_staged.count != 0 || m_staged.started || !m_staged.write.parts.empty() ||
                               outward(candidate, after) || owns(candidate, after) ||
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

        if (firings.empty()) {
            if (m_merge && !m_merge->open(time.game))
                close();

            return 0;
        }

        if (!m_merge || !m_merge->extends(firings, period, time.game) || m_merge->count == LocalRecords::max_periods) {
            close();

            if (m_full)
                return 0;

            if (!fits(firings))
                return std::nullopt;

            m_merge =
                TickRun<Firing>{.first = time.game, .period = period, .span = span, .firings = std::move(firings)};
            m_made = time.session;
        }

        ++m_merge->count;
        m_state = candidate;
        const auto applied = m_merge->firings.size();
        m_sequence += static_cast<std::uint32_t>(applied);

        if (!m_merge->room())
            close();

        return applied;
    }

    /// Whether going from `before` to `after` reaches beyond the device: an advertised value or an LVar component.
    bool outward(const State& before, const State& after) const {
        for (std::size_t i = 0; i < values(); ++i) {
            if ((i >= m_game.field_count() || neighborhood(i)) && m_game.value(before, i) != m_game.value(after, i))
                return true;
        }

        return false;
    }

    /// Whether a session of `firings` fits one `C` record, whatever its count, and so one uplink event, as which a device
    /// under a full root sends it to the root.
    bool fits(const std::vector<Firing>& firings) const {
        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : firings)
            view.push_back({.code = firing.code, .values = firing.values});

        LocalRecords::Bytes bytes;
        const LocalRecords::Run worst{.count = LocalRecords::max_periods, .firings = view};
        const auto encoded = LocalRecords::encode(worst, bytes);
        return encoded && encoded->size() <= UplinkFrame::max_event_bytes;
    }

    /**
     * Journals the open run, if any: one `C` record, or for a run of one period its firings' `E`
     * records. A refusal leaves the device full; the run's firings stay applied in RAM, as nothing more is journaled
     * until a new session.
     */
    void close() {
        if (!m_merge)
            return;

        const auto run = std::move(*m_merge);
        m_merge.reset();
        LocalRecords::Bytes bytes;

        if (run.count == 1) {
            for (const auto& firing : run.firings) {
                // Firings that change a shared value do not merge.
                const LocalRecords::Event event{.code = firing.code,
                                                .values = firing.values,
                                                .made = m_made,
                                                .write = m_held ? std::optional<shared::WriteNumber>(0) : std::nullopt};

                if (!append(LocalRecords::encode(event, bytes)))
                    return;
            }

            return;
        }

        std::vector<LocalRecords::Firing> view;

        for (const auto& firing : run.firings)
            view.push_back({.code = firing.code, .values = firing.values});

        const auto record =
            LocalRecords::encode(LocalRecords::Run{.count = run.count, .firings = view, .made = m_made}, bytes);

        if (!record || !append(*record))
            return;

        if (m_since >= snapshot_every)
            snapshot();
    }

    /**
     * Journals a record durably, after the open run, which closes first so that the journal holds
     * what happened in order; `sync` pushes it to be synced (an `R`). It reserves room in the next sector for its
     * requests' `R` records and its `W`, so a record whose others would not fit is refused whole. A refusal leaves
     * flash unchanged and the device full.
     */
    std::optional<Handle> journal(std::span<const std::uint8_t> bytes, bool sync = false) {
        std::size_t reserve = 0;

        for (std::size_t i = 0; i < m_staged.count; ++i)
            reserve += LocalRecords::max_request_bytes - Outbox::max_data_bytes + m_staged.requests[i].data.size() + 3;

        if (const auto parts = m_staged.write.parts.size())
            reserve += 1 + shared::Write::own_fixed_bytes + parts * shared::Write::part_bytes + 3;

        close();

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

    /// Makes `candidate` the state, sends its requests and, if due and `snapshots`, writes a `P`.
    void commit(const State& candidate, bool snapshots = true) {
        m_state = candidate;
        send();
        publish();

        if (snapshots && m_since >= snapshot_every)
            snapshot();
    }

    /// Journals the staged write as a `W` record, then each staged request as an `R` record pushed to be synced, which
    /// it hands to the outbox. A visit's transaction ending, numbered 0, stays on this device (`finish`).
    void send() {
        write(m_staged.write);

        for (std::size_t i = 0; i < m_staged.count; ++i) {
            auto request = m_staged.requests[i];
            const auto ending = request.type == Report::type;
            request.sequence = uploads || ending ? 0 : m_outbox.made() + 1;
            LocalRecords::Bytes bytes;
            request.handle = upload(LocalRecords::encode(request, bytes), !ending);

            // Reserved with its record, so this holds; if not, the request still goes out from RAM, the device is full,
            // and a restart journals it again from replay.
            if (request.handle)
                ++m_since;
            else
                m_full = true;

            if (!uploads && !ending && !m_outbox.push(request))
                throw std::runtime_error("requests overflow the outbox");
        }

        m_staged.reset();
    }

    /// The number of this device's next write: past every one that anyone has been heard to hold.
    shared::WriteNumber next_write() {
        if (m_held->heard(m_owner) < m_written)
            retake();

        const auto last = std::max(m_written, m_held->heard(m_owner));

        if (last == shared::max_write)
            throw HardError(Error::Requests, "the session's 4,294,967,295 writes to shared values are made");

        return last + 1;
    }

    /// What the record of the event that staged a write says of it (`LocalRecords::Event::write`).
    std::optional<shared::WriteNumber> linked() {
        if (!m_held)
            return std::nullopt;

        return m_staged.write.parts.empty() ? shared::WriteNumber{0} : next_write();
    }

    /**
     * Journals `write`, if it changes anything, and shows it. It happened no earlier than the last, as the session
     * clock may step back. Reserved with its event's record, so there is room.
     */
    void write(shared::Write& write) {
        if (write.parts.empty() || !m_held)
            return;

        write.device = m_owner;
        write.number = next_write();
        write.when = std::max(m_written_at, write.when);
        LocalRecords::Bytes bytes;

        if (m_journal.append(LocalRecords::encode(write, bytes)))
            wrote(write);
        else
            m_full = true;
    }

    /**
     * When an event made at session clock `session` happens: after every write this device has heard, so that the root
     * puts it after them too, but at most `clock_ms` later, as another's clock may be ahead (docs/full-root.md).
     */
    std::uint32_t heard(std::uint32_t session) const {
        return m_held ? std::min(m_held->latest() + 1, session + clock_ms) : 0;
    }

    /// The values of this device that `all` reads (docs/full-root.md): their codes, and how many.
    std::pair<std::size_t, std::size_t> owned() const {
        return m_held ? m_held->devices().of(static_cast<std::uint8_t>(m_game.class_id() - 1))
                      : std::pair<std::size_t, std::size_t>{};
    }

    /// This device's value of field `code` in `state`.
    std::int32_t own(const State& state, std::size_t code) const {
        return static_cast<std::int32_t>(m_game.value(state, m_held->devices().fields[code].index));
    }

    /// Whether going from `before` to `after` changes a value of this device that `all` reads.
    bool owns(const State& before, const State& after) const {
        const auto [first, count] = owned();

        for (auto code = first; code < first + count; ++code) {
            if (own(before, code) != own(after, code))
                return true;
        }

        return false;
    }

    /// Adds to `write`, of the event that leaves `state`, each value of this device that `all` reads and that it has not
    /// written as it is there.
    void stage(const State& state, shared::Write& write) {
        const auto [first, count] = owned();
        m_own.resize(count, shared::absent);

        for (std::size_t i = 0; i < count; ++i) {
            const auto value = own(state, first + i);

            if (value != m_own[i])
                write.parts.push_back(
                    {.operation = shared::Operation::Own, .slot = static_cast<std::uint8_t>(first + i), .amount = value});
        }
    }

    /// Writes, at `time`, the values of this device that `all` reads and that its state has otherwise than it wrote:
    /// all of them as it joins, then those that a record without a write of its own changed.
    void own(bayou::DeviceTime time) {
        if (!owned().second || m_full)
            return;

        shared::Write write{.when = time.session, .parts = {}};
        stage(m_state, write);
        this->write(write);
    }

    /// This device's `write` is in the journal: shows it. @throws std::runtime_error If one before it is missing.
    void wrote(const shared::Write& write) {
        m_written = write.number;
        m_written_at = std::max(m_written_at, write.when);
        const auto [first, count] = owned();
        m_own.resize(count, shared::absent);

        for (const auto& part : write.parts) {
            if (part.operation == shared::Operation::Own && part.slot >= first && part.slot - first < m_own.size())
                m_own[part.slot - first] = part.amount;
        }

        if (!m_held->hold(write))
            throw std::runtime_error("a write of this device is missing from its journal");
    }

    /// Saves the root's answer as `A` records, a page each, for a reboot; one that finds no room is skipped.
    void save() {
        const auto answer = m_held->confirmation();
        const auto starts = LocalRecords::pages(answer);
        std::optional<std::uint32_t> first;

        for (std::size_t page = 0; page < starts.size(); ++page) {
            LocalRecords::Bytes bytes;
            const auto handle = m_journal.append(LocalRecords::encode(answer, starts, page, bytes));

            if (!handle)
                return;

            first = first.value_or(handle->entry_id);
        }

        if (uploads)
            uploads->answered(*first, m_held->counted(m_owner));
    }

    /// Holds this device's writes again from its journal, once the root has counted into those that `Held` combined.
    void retake() {
        m_journal.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] == LocalRecords::write_kind)
                m_held->hold(LocalRecords::write(bytes, m_owner));

            return true;
        });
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
                                        .uploads = uploads ? uploads->journaled() : 0,
                                        .corrected = m_corrected,
                                        .written_at = m_written_at,
                                        .ongoing = m_ongoing,
                                        .state = std::span(m_state).first(m_game.state_bytes())};
        std::array<std::uint8_t, LocalRecords::max_snapshot_bytes> bytes{};
        const auto encoded = LocalRecords::encode(snapshot, bytes);
        const auto handle = encoded ? m_journal.append(*encoded) : std::nullopt;

        if (!handle)
            return;

        m_since = 0;

        if (uploads)
            uploads->snapshotted(handle->entry_id);

        // What the records before it say moves on with them, or they would keep the journal from being overwritten.
        if (m_held && m_held->number())
            save();

        for (const auto& escrow : m_book.escrows()) {
            if (escrow.role == Role::Responder)
                hold(reported(escrow, Ending::GivenUp), {.changes = escrow.changes, .writes = escrow.writes});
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

            // At most a u32 (`LvarTable::width`).
            m_carrier.contribute({.owner = table.shared(*slot) ? 0 : m_owner,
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
     * Rebuilds the device from its session: newest first to the newest `P`, then forward from it, replaying its records
     * through the class as `Replay` does, guards included, with no reservations. The outbox
     * gets the `R` records from the oldest unsynced one on (acks are cumulative and marked in order); a request replay
     * makes whose `R` record is missing (power cut right after its event) is journaled again, and so is a write whose
     * `W` is, with the device's own values that its event changed; every `W` of the session is held again. What follows a
     * `U` ran on the state it rebuilt, and replays on it (`rebuilt`). A boot restores no open
     * transaction, and its reserved units stay in its fields, but for a giving responder's: each
     * `H` after the newest `P` with no ending after it is ended given up, by its mode, at the first `expire`.
     * The responder table is rebuilt from the responders' endings and held marks after the
     * newest `P`, so a resent offer is answered from it, not accepted afresh; their give-up times are unknown, so a
     * new initiator may take their entries first.
     */
    void recover() {
        Boot boot{.first_unsynced = m_journal.log().get_unsynced()};
        std::vector<Transactions::Escrow> held;
        std::optional<std::size_t> from;

        if (m_game.shares()) {
            m_held = std::make_unique<shared::Held>(m_game.shared(), m_owner, m_game.devices());
            shared::Pages pages;
            m_journal.records(
                [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                    const auto answer = bytes[0] == LocalRecords::answer_kind ? pages.take(LocalRecords::answer(bytes))
                                                                               : std::nullopt;

                    if (answer)
                        m_held->confirm(*answer);

                    return !answer;
                },
                DeviceJournal::Order::NewestFirst);
        }

        m_journal.records(
            [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] != LocalRecords::snapshot_kind) {
                    ++m_since;
                    return true;
                }

                bayou::OngoingEvents ongoing;
                restore(LocalRecords::snapshot(bytes, m_game, ongoing), boot);
                from = index;
                return false;
            },
            DeviceJournal::Order::NewestFirst);

        m_interactions.shared_values = m_held.get();
        const auto after = from ? *from + 1 : 0;
        const auto start = std::min(after, boot.first_unsynced.value_or(after));
        const auto late = rebuilt(from);
        const Replay replay(m_game, m_session, m_owner, m_staged, m_values);
        Replay::Played played{.state = m_state,
                              .sequence = m_sequence,
                              .timeline_events = m_timeline_events,
                              .corrected = m_corrected,
                              .ongoing = m_ongoing};

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] == LocalRecords::write_kind) {
                    if (!m_held)
                        throw std::runtime_error("a write to no shared value");

                    const auto write = LocalRecords::write(bytes, m_owner);

                    // Every write of this device is journaled but those it learned of from the root's answer alone.
                    if (write.number > m_held->heard(m_owner) + 1)
                        m_held->start(write);

                    if (write.number > m_held->heard(m_owner))
                        wrote(write);

                    boot.unwritten = {};
                    return true;
                }

                if (index < start || bytes[0] == LocalRecords::answer_kind)
                    return true;

                if (bytes[0] == LocalRecords::held_kind) {
                    const auto mark = bytes.subspan(1);
                    const auto report = Report::decode(mark.first(std::min(mark.size(), Report::bytes)));

                    if (!report)
                        throw std::runtime_error("a malformed held mark");

                    // It ends at the first `expire`: its give-up time has passed. Its changes are made again, on the
                    // state as the records before it left it, or past a snapshot are those it carries.
                    const auto rest = mark.subspan(std::min(mark.size(), Report::bytes));

                    if (rest.empty() || rest[0] > held_changes)
                        throw std::runtime_error("a malformed held mark");

                    if (index >= after)
                        held.push_back(held_escrow(*report,
                                                   rest[0] == held_changes
                                                       ? Part::decode(m_game, rest.subspan(1))
                                                       : remade(played.state, played.sequence, *report, rest.subspan(1)),
                                                   0));

                    return true;
                }

                if (bytes[0] == LocalRecords::request_kind) {
                    auto request = LocalRecords::request<typename Outbox::Request>(bytes);
                    request.handle = entry.handle;

                    // A part's ending, numbered 0, stays on this device.
                    if (request.type == Report::type) {
                        const auto ending = std::ranges::find(boot.pending, Report::type, &Outbox::Request::type);

                        if (ending != boot.pending.end())
                            boot.pending.erase(ending);
                    } else {
                        std::erase_if(boot.pending, [&](const auto& made) {
                            return made.type != Report::type && made.sequence <= request.sequence;
                        });
                        boot.made = std::max(boot.made, request.sequence);

                        if (boot.first_unsynced && index >= *boot.first_unsynced)
                            boot.unsynced.push_back(request);
                    }

                    if (index >= after) {
                        replay.apply(played, bytes);
                        resolved(request, held);
                    }

                    return true;
                }

                if (index < after)
                    return true;

                replay.apply(played, bytes);

                if (bytes[0] == LateRecord::kind) {
                    const auto& from_late = std::ranges::find(late, index, &Rebuilt::index)->played;

                    if (from_late.sequence != played.sequence)
                        throw std::runtime_error("a late record's rebuild lost records");

                    played = from_late;
                }

                if (bytes[0] == LocalRecords::event_kind) {
                    const auto event = LocalRecords::event(bytes, m_game);

                    if (const auto number = event.write.value_or(0))
                        boot.unwritten = {.number = number,
                                          .when = event.made,
                                          .event = event.code,
                                          .parts = m_staged.write.parts};
                }

                made(boot);

                return true;
            });

        // Every game record replayed took a number.
        m_replayed = played.sequence - m_sequence;
        m_state = played.state;
        m_sequence = played.sequence;
        m_timeline_events = played.timeline_events;
        m_ongoing = played.ongoing;
        m_corrected = played.corrected;

        for (const auto& escrow : held) {
            m_book.resolve({.initiator = escrow.initiator, .sequence = escrow.sequence, .accepted = true});
            m_book.add(escrow);
        }

        // Cut off from the last event, so the state is the one that left.
        if (boot.unwritten.number) {
            stage(m_state, boot.unwritten);

            // Its event gave it a number, which may follow on writes only the root's answer told of.
            if (boot.unwritten.number > m_held->heard(m_owner) + 1)
                m_held->start(boot.unwritten);

            write(boot.unwritten);
        }

        for (auto& request : boot.pending) {
            const auto ending = request.type == Report::type;
            LocalRecords::Bytes bytes;
            request.handle = upload(LocalRecords::encode(request, bytes), !ending);
            m_full = m_full || !request.handle;

            if (!ending)
                boot.unsynced.push_back(request);
        }

        // Under a full root the record uplink sends what is unsynced.
        if (uploads)
            return;

        const auto acked = boot.unsynced.empty() ? boot.made : boot.unsynced.front().sequence - 1;
        m_outbox.open(m_session, m_owner, boot.made, acked, &m_journal);

        for (const auto& request : boot.unsynced) {
            if (!m_outbox.restore(request))
                throw std::runtime_error("the journal's unacknowledged requests do not fit the outbox");
        }
    }

    /**
     * A replayed request: a responder's ending goes into the responder table and ends its held mark, if any; one within
     * a visit neither, so that it takes no resident's entry.
     */
    void resolved(const typename Outbox::Request& request, std::vector<Transactions::Escrow>& held) {
        // An ending's record holds its report, then what it changed.
        const auto data = std::span(request.data).first(std::min(request.data.size(), Report::bytes));
        const auto report = request.type == Report::type ? Report::decode(data) : std::nullopt;

        if (!report || report->role != Role::Responder || report->visit)
            return;

        std::erase_if(held, [&](const Transactions::Escrow& open) {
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
        m_ongoing.assign(snapshot.ongoing.begin(), snapshot.ongoing.end());
        m_corrected = snapshot.corrected;
        m_written_at = snapshot.written_at;
        boot.made = snapshot.made;
    }

    /// The id of the session's newest record, or 0.
    std::uint32_t newest_entry() const {
        std::uint32_t out = 0;
        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t>, std::size_t) {
                out = entry.handle.entry_id;
                return false;
            },
            DeviceJournal::Order::NewestFirst);
        return out;
    }

    /// The play the `P` record `bytes` holds.
    Replay::Played played(std::span<const std::uint8_t> bytes) const {
        bayou::OngoingEvents ongoing;
        const auto snapshot = LocalRecords::snapshot(bytes, m_game, ongoing);
        Replay::Played out{.sequence = snapshot.next_sequence,
                           .timeline_events = snapshot.timeline_events,
                           .corrected = snapshot.corrected,
                           .ongoing = std::move(ongoing)};
        std::copy(snapshot.state.begin(), snapshot.state.end(), out.state.begin());
        return out;
    }

    /// The session clock of each event or firing of an `E` or a `C` record.
    std::vector<std::uint32_t> made_of(std::span<const std::uint8_t> bytes) const {
        if (bytes[0] == LocalRecords::event_kind)
            return {LocalRecords::event(bytes, m_game).made};

        const auto ticks = m_game.ticks();
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(ticks.size(), 1));
        const auto run = LocalRecords::run(bytes, m_game, firings);
        const auto tick = std::ranges::find(ticks, run.firings.front().code, &Game::Tick::code);
        const auto period = tick == ticks.end() ? 0 : tick->period;
        return {run.made, run.made + (run.count - 1) * period};
    }

    /**
     * The records `late` judges: from the newest `P` before the first event or firing that may change (one made in a
     * pause since `previous`, or at or after a timeline event applied since then that the game places at its time), after
     * the newest `U`; or from the session's start if it has no `U` and no such `P`. Nothing if none may change, or if
     * they would take more than `late_bytes`.
     */
    std::optional<Gathered> gather(const Timeline& timeline, const Judging& previous) const {
        std::optional<std::uint32_t> since;
        std::uint32_t number = 0;

        for (const auto& entry : timeline._entries) {
            if (!entry.game() || ++number <= previous.seen.events || number > m_timeline_events)
                continue;

            if (late_event && late_event(entry.type) != Late::Now)
                since = std::min(since.value_or(0xffffffffu), static_cast<std::uint32_t>(entry.effective()));
        }

        std::optional<std::size_t> first;
        std::optional<std::size_t> undo;
        std::uint32_t floor = 0;
        std::vector<std::pair<std::size_t, Replay::Played>> snapshots; // Newest first.

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] == LateRecord::kind) {
                    undo = index;
                    floor = LateRecord::decode(bytes).value_or(LateRecord{}).made;
                    return false;
                }

                if (bytes[0] == LocalRecords::snapshot_kind) {
                    snapshots.emplace_back(index, played(bytes));
                    return true;
                }

                // A lasting event's end since then, which its game places at its time: what was made after it may change.
                if (bytes[0] == LocalRecords::timeline_event_kind && late_event && entry.handle.entry_id > previous.judged) {
                    const auto ended = LocalRecords::timeline_event(bytes, m_game);
                    const auto at = ended.kind == LocalRecords::TimelineEvent::Kind::End &&
                                            late_event(ended.type) != Late::Now
                                        ? timeline.reach(ended.game_time)
                                        : std::nullopt;

                    if (at)
                        since = std::min(since.value_or(0xffffffffu), static_cast<std::uint32_t>(*at));
                }

                if (bytes[0] != LocalRecords::event_kind && bytes[0] != LocalRecords::run_kind)
                    return true;

                for (const auto made : made_of(bytes)) {
                    const auto paused = late_pause != Late::Now && entry.handle.entry_id > previous.judged &&
                                        LateEntries::stopped(timeline, made);

                    if (paused || (since && made >= *since))
                        first = index;
                }

                return true;
            },
            DeviceJournal::Order::NewestFirst);

        if (!first)
            return std::nullopt;

        Gathered out{.floor = floor};
        std::optional<std::size_t> from;
        const auto base = std::ranges::find_if(snapshots, [&](const auto& snapshot) { return snapshot.first < *first; });

        if (base != snapshots.end()) {
            from = base->first;
            out.base = base->second;
        } else if (undo) {
            return std::nullopt;
        } else {
            out.base = {.state = m_initial};
        }

        std::size_t bytes_held = 0;
        bool fits = true;
        std::optional<std::size_t> fresh;

        m_journal.records([&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
            if ((from && index <= *from) || bytes[0] == LocalRecords::answer_kind)
                return true;

            bytes_held += bytes.size();
            fits = bytes_held <= late_bytes;

            if (!fresh && entry.handle.entry_id > previous.judged)
                fresh = out.records.size();

            out.records.emplace_back(bytes.begin(), bytes.end());
            return fits;
        });

        if (!fits)
            return std::nullopt;

        out.fresh = fresh.value_or(out.records.size());
        return out;
    }

    /// The play a `U` record rebuilt, after it; `index` is the record's in the session.
    struct Rebuilt {
        std::size_t index = 0;
        Replay::Played played{};
    };

    /**
     * What each `U` after the `newest` `P` rebuilt, oldest first: from the newest `P` before the first record the first
     * one's entries may change, after the `U` before it, or from the session's start, through every `U` since
     * (`LateEntries::Sequence`).
     */
    std::vector<Rebuilt> rebuilt(std::optional<std::size_t> newest) {
        std::vector<std::pair<std::size_t, LateRecord>> undos; // Newest first.
        std::vector<std::pair<std::size_t, Replay::Played>> snapshots;
        std::vector<std::pair<std::size_t, std::uint32_t>> made; // The first session clock of each `E` and `C`.

        m_journal.records(
            [&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] == LateRecord::kind) {
                    if (const auto record = LateRecord::decode(bytes))
                        undos.emplace_back(index, *record);
                    else
                        throw std::runtime_error("a malformed late record");
                } else if (bytes[0] == LocalRecords::snapshot_kind) {
                    snapshots.emplace_back(index, played(bytes));
                } else if (bytes[0] == LocalRecords::event_kind || bytes[0] == LocalRecords::run_kind) {
                    made.emplace_back(index, made_of(bytes).front());
                }

                return true;
            },
            DeviceJournal::Order::NewestFirst);

        // The oldest `U` after the newest `P`, and the `U` before it.
        std::optional<std::size_t> target;
        std::size_t previous = 0;

        for (std::size_t i = 0; i < undos.size(); ++i) {
            if (newest && undos[i].first < *newest)
                break;

            target = i;
        }

        if (!target)
            return {};

        if (*target + 1 < undos.size())
            previous = undos[*target + 1].first + 1;

        const auto& record = undos[*target].second;
        const auto earliest = std::ranges::min(record.entries, {}, &LateRecord::Entry::at).at;
        std::size_t limit = undos[*target].first;

        for (const auto& [index, at] : made) {
            if (index >= previous && index < limit && at >= earliest)
                limit = index;
        }

        const auto base = std::ranges::find_if(snapshots, [&](const auto& snapshot) {
            return snapshot.first < limit && snapshot.first >= previous;
        });

        if (base == snapshots.end() && previous != 0)
            throw std::runtime_error("no snapshot before a late record");

        LateEntries::Sequence sequence(m_game, m_session, m_owner, m_values,
                                       base == snapshots.end() ? Replay::Played{.state = m_initial} : base->second);
        const auto from = base == snapshots.end() ? std::optional<std::size_t>{} : std::optional(base->first);

        const auto last = undos.front().first;
        const auto oldest = undos[*target].first;
        std::vector<Rebuilt> out;

        m_journal.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t index) {
            if ((!from || index > *from) && bytes[0] != LocalRecords::answer_kind)
                sequence.apply(bytes);

            if (bytes[0] == LateRecord::kind && index >= oldest)
                out.push_back({.index = index, .played = sequence.played()});

            return index < last;
        });

        return out;
    }

    /// Replay sends no request again: it numbers each one and keeps it until its `R` record is seen.
    void made(Boot& boot) {
        for (std::size_t i = 0; i < m_staged.count; ++i) {
            auto request = m_staged.requests[i];
            request.sequence = request.type == Report::type ? 0 : ++boot.made;
            boot.pending.push_back(request);
        }

        m_staged.reset();
    }
};

using LocalPlay = BasicLocalPlay<chronicler::Chronicler>;

} // namespace bricks::tet::partial
