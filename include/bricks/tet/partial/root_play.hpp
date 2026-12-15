#pragma once

#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/radio/per_device.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/shared/gossip.hpp"
#include "bricks/tet/shared/order.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief The root's play in a game with a partial root: the root class applies device requests and organizer events in
 * arrival order.
 *
 * Per device, by its 6-byte id, it keeps the last request sequence applied: one at or below it is a duplicate
 * (acknowledged again), the next is applied, a gap drops the rest of the frame. Applying runs the class's rule over
 * root state, the request's data and the LVar values, which are the joined table floored by the largest value any
 * journaled record read, so reads never decrease across a restart. The `Q` or `E` record is journaled in the device
 * journal, a false guard included, before the state changes, the timeline event goes out or the ack is batched; the
 * owner's sequence or the root event count is committed with the state, so a `P` snapshot right after holds it. Boot
 * reads newest first to the newest snapshot and replays forward from it; replay commits the same way but hands out no
 * timeline event. When the journal refuses a record, or a record exceeds its bound, the root stops acknowledging. A
 * timeline event the session's timeline cannot take (`fits`) is refused alone: the record is journaled with it marked
 * refused, the rule's effects apply and the game goes on (`refused`). Its per-device state grows as devices first send
 * (`PerDevice`), with no device limit; once a snapshot outgrows one journal record the root stops with
 * `Error::StorageFull` (`oversized`).
 * A request reuses one record and one buffer, so applying it allocates nothing unless it pushes a timeline event (its
 * data). A request of type 0 is a device's report of how its side of a transaction ended: journaled as a `Q` record
 * like any request, it runs no rule, as no class declares that type. See docs/architecture.md
 * and docs/full-root.md.
 *
 * A full root in the default mode plays its own class the same way: a device's `0xc1` frame carries its records
 * instead of requests, by upload number (`RecordUplink`). Each next one is journaled as a `D` record, then applied to
 * `views`, then acknowledged; a request's `R` record then runs its rule as above (`asked`); boot replays the session from its start, `D` records through `views` in their
 * place among the root's own, and the root writes no `P` (docs/architecture.md). The
 * organizer's corrections (`correct`) are journaled as `X` records and sent by `corrections()` until the
 * device's own `X` record arrives (docs/full-root.md).
 *
 * In a game with shared values it puts every write in order (`shared::Order`), each journaled as a `W` record before it
 * counts, at the time it counts for. What a root event changes is a write of the root's own, journaled after the event
 * (docs/full-root.md).
 */
template <chronicler::Journal Log> class BasicRootPlay final : public shared::Store {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;

    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Applied: journaled (its guard may have been false). Duplicate: acknowledged again. Gap: dropped. Full: the
    /// journal is full, nothing acknowledged. Refused: an invalid record or owner, nothing journaled. Ignored: nothing
    /// to do.
    enum class Result : std::uint8_t { Applied, Duplicate, Gap, Full, Refused, Ignored };

    /// A `P` snapshot follows this many `Q` and `E` records.
    static constexpr std::size_t snapshot_records = 256;
    /// The timeline event index keeps the record of every 16th timeline event.
    static constexpr std::size_t event_stride = 16;

    /// An event's merge applies by itself this long after the event, when most that happened before it is heard: the
    /// package's `auto_merge_ms`; set before `open`.
    std::uint32_t settle_ms = 120'000;
    /// The entries the table of shared values reserves at once (`shared::Order`), from the devices and hours the
    /// session expects; set before `open`. It grows past them.
    std::size_t expected_entries = 0;
    /// Under `corrections: "liveCorrections"`: an event whose merge takes its place has its device run the merge too,
    /// as a correction (`take_back`); set before `open`.
    bool live = false;
    /// The most writes of shared values the root makes in a session: `shared::max_write`. Tests lower it to reach it.
    shared::WriteNumber write_limit = shared::max_write;

    /**
     * The timeline events underway as of session clock `made`, by the timeline as the root pushed it before then, which
     * a root event's `.active()` reads (docs/sessions.md#lasting-events): live at the root's time, in replay at the
     * record's. Unset: none.
     */
    std::function<bayou::OngoingEvents(std::uint32_t made)> ongoing_at;
    /// Each timeline event once it is durable, to push into the session's timeline; never for one replayed.
    std::function<void(const TimelineEvent&)> on_timeline_event;
    /// Whether a timeline event fits the session's timeline; asked before its record is journaled. Unset: all fit. One that
    /// does not is refused: journaled as refused, never numbered or pushed.
    std::function<bool(const TimelineEvent&)> fits;
    std::size_t _duplicates = 0; ///< Requests received again since boot: their acks were lost.
    std::size_t _boot_passes = 0; ///< Reads of the whole journal at the last boot: 2 with `late`, else 1.
    /// A full root's views of its devices, which take their records in place of requests; set before `open`.
    RootViews* views = nullptr;

    /// Whether the game places any timeline entry heard late at its time, so that a device may write a `U` that its
    /// view rebuilds (docs/sessions.md#late-entries); set before `open`. Without, boot reads the journal once.
    bool late = false;

    /// @throws std::invalid_argument If the class is not a partial-root runtime class.
    BasicRootPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, AckBatch& acks)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_acks(acks) {
        if (game.abi() != format_version)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    /**
     * Starts the root's play in `session` as the device with id `owner`, from the journal's current session (whose `S` is
     * durable): replays its records, or starts from the class's initial state.
     */
    void open(std::uint32_t session, DeviceId owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_session = session;
        m_owner = owner;
        m_carrier.open(session, owner);
        m_acks.open(session);
        m_state = m_game.initial(setup, external);
        m_last.clear();
        m_buffer.resize(m_journal.max_record_size() + 1);
        m_record.values.reserve(Game::max_record_bytes);
        m_record.reads.reserve(LvarTable::max_slots);
        m_floors.fill(0);
        m_next_ticks.assign(m_game.ticks().size(), 0);
        m_timeline_events = 0;
        m_events = 0;
        m_full = false;
        m_refused = 0;
        m_oversized = false;
        m_since = 0;
        m_replayed = 0;
        m_index.clear();
        m_unindexed.reset();
        m_corrections.open(session);
        m_kept.clear();
        m_order.reset();
        m_staged = {};
        m_session_time = 0;
        m_ahead.reset();
        m_settled = 0;

        if (m_game.shares())
            m_order = std::make_unique<shared::Order>(m_game.shared(), m_game.devices(), expected_entries);

        recover();
        publish();
    }

    /// The bytes of request `type`'s data, of a type the root's class has a rule for.
    std::optional<std::size_t> request_bytes(std::uint8_t type) const {
        return m_game.rules(type) ? m_game.data_bytes(Game::Entry::Request, type) : std::nullopt;
    }

    /// Takes a `0xc1` frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != RequestFrame::tag)
            return false;

        if (views) {
            records(bytes);
            return true;
        }

        // A request this class has no rule for drops the whole frame, so nothing applies past it.
        auto& frame = m_frame;

        if (!RequestFrame::read(bytes, frame) || frame.session != m_session)
            return true;

        for (std::size_t i = 0; i < frame.requests.count(); ++i) {
            if (request_bytes(frame.requests.type(i)) != frame.requests.data(i).size())
                return true;
        }

        for (std::size_t i = 0; i < frame.requests.count(); ++i) {
            const auto result = request(frame.owner, frame.first + static_cast<std::uint32_t>(i),
                                        frame.requests.type(i), frame.requests.data(i));

            if (result == Result::Gap || result == Result::Full)
                break;
        }

        return true;
    }

    /// One request of the device with id `owner`, numbered `sequence`.
    Result request(DeviceId owner, std::uint32_t sequence, std::uint8_t type, std::span<const std::uint8_t> data) {
        // An id no ack frame can carry (a `0xc1` frame never holds one) would be applied but never acknowledged.
        if (owner == 0 || owner > max_device_id)
            return Result::Refused;

        const auto last = applied(owner);

        if (sequence <= last) {
            ++_duplicates;

            if (!m_full)
                m_acks.add(owner, last);

            return Result::Duplicate;
        }

        if (sequence != last + 1)
            return Result::Gap;

        if (m_full)
            return Result::Full;

        const Game::Call call{.entry = Game::Entry::Request, .code = type, .values = data};
        m_record.kind = RootRecord::request_kind;
        m_record.owner = owner;
        m_record.sequence = sequence;
        m_record.code = type;
        const auto result = apply(call, context(owner, sequence));

        if (result == Result::Applied)
            m_acks.add(owner, sequence);

        return result;
    }

    /// An organizer input through the root's device adapter: an event of the root class, also while paused.
    Result input(const std::string& event, bayou::DeviceTime time, EventParameters parameters = {}) {
        if (m_full)
            return Result::Full;

        m_session_time = std::max(m_session_time, time.session);
        Live reads(*this);
        std::optional<Game::Call> call;

        try {
            call = m_game.input(event, m_state, time, reads, m_values, std::nullopt, parameters);

            if (call)
                call = first_arm(*call, reads, time.game);
        } catch (const HardError&) {
            throw;
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        if (!call)
            return Result::Ignored;

        return event_record(*call);
    }

    /// Applies, once a second, the merges that apply by themselves, of events `settle_ms` ago
    /// (docs/full-root.md); also while paused, which is when the last events are heard of.
    void settle(std::uint32_t session) {
        if (!m_order || m_full)
            return;

        m_session_time = std::max(m_session_time, session);

        if (m_session_time < std::max(settle_ms, m_settled + settle_ms + 1000))
            return;

        m_settled = m_session_time - settle_ms;

        if (m_order->unsettled(m_settled) && journal({.decision = shared::Decision::Settle, .when = m_settled}))
            m_order->settle(m_settled);
    }

    /**
     * The organizer's change of a runtime param to a value in its range that the timeline has room for (`Node::change`),
     * also while paused (docs/rules.md). Nothing changes if the journal is full.
     */
    Result change(const bayou::RuntimeParam& param, std::uint32_t value, bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        m_session_time = std::max(m_session_time, time.session);
        return event_record(m_game.change(param, value, m_values));
    }

    /// Step `step` of the game's schedule sends its timeline event, as a rule of the root would (docs/rules.md#schedule).
    Result step(std::size_t step, bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        const auto call = m_game.step(step);

        if (!call)
            return Result::Ignored;

        m_session_time = std::max(m_session_time, time.session);
        return event_record(*call);
    }

    /**
     * The root class's ticks whose period came by this game time (`ticks`), then the rule of its first timer that ran
     * out, if any, once; refused, the class's event that spends the timer follows, as on a device (`LocalPlay::due`).
     */
    Result due(bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        m_session_time = std::max(m_session_time, time.session);
        ticks(time.game);
        const auto due = m_game.due(m_state, time.game);

        if (!due)
            return Result::Ignored;

        Live reads(*this);
        auto call = m_game.scheduled(*due, m_state, time.game, reads, m_values);

        if (call)
            call = first_arm(*call, reads, time.game);

        if (call && event_record(*call) == Result::Applied)
            return Result::Applied;

        if (const auto spending = m_game.spending(*due); spending && !m_full) {
            if (const auto spent = m_game.scheduled(*spending, m_state, time.game, reads, m_values))
                event_record(*spent);
        }

        return m_full ? Result::Full : Result::Refused;
    }

    /**
     * The root class's ticks whose period came by `game_time`, as a device makes its own (docs/rules.md): each at its
     * period's exact game time, once if the root missed several periods, and after a boot or a new session first at the
     * period after the game time then. A firing that applies is journaled as a root event, one record each; one whose
     * guard fails is not, and is tried again at the next period.
     */
    void ticks(std::uint32_t game_time) {
        const auto ticks = m_game.ticks();
        m_next_ticks.resize(ticks.size());

        for (std::size_t i = 0; i < ticks.size() && !m_full; ++i) {
            const auto period = std::uint64_t{ticks[i].period};
            const auto at = game_time / period * period;

            // At the first, and when game time went back.
            if (m_next_ticks[i] == 0 || m_next_ticks[i] > at + period)
                m_next_ticks[i] = at + period;

            if (m_next_ticks[i] > game_time)
                continue;

            m_next_ticks[i] = at + period;
            const auto when = static_cast<std::uint32_t>(at);
            Live reads(*this);
            std::optional<Game::Call> call;

            try {
                call = m_game.tick(ticks[i].code, m_state, when, reads, m_values);

                if (call)
                    call = first_arm(*call, reads, when);
            } catch (const HardError&) {
                throw;
            } catch (const std::runtime_error&) {
                continue;
            }

            if (call)
                event_record(*call);
        }
    }

    /**
     * A device's records from a `0xc1` frame, under a full root: each next one is archived as a `D` record, applied to
     * its views, then acknowledged; one already admitted is acknowledged again. Only a frame of the device's latest
     * admission counts, by its owner number: one of an earlier class, or of an admission the views do not have yet,
     * is ignored. A gap, a device not yet listed or a full journal stops the frame.
     */
    void records(std::span<const std::uint8_t> bytes) {
        const auto frame = UplinkFrame::read(bytes);

        if (!frame || frame->session != m_session || m_full)
            return;

        if (const auto* device = views->device(frame->owner); !device || device->owner != frame->epoch)
            return;

        for (std::size_t i = 0; i < frame->count; ++i) {
            const auto number = frame->first + static_cast<std::uint32_t>(i);
            const auto result = views->check(frame->owner, number);

            if (result == RootViews::Result::Duplicate) {
                ++_duplicates;
                m_acks.add(frame->owner, views->device(frame->owner)->admitted, frame->epoch);
                continue;
            }

            if (result != RootViews::Result::Next)
                return;

            const DeviceRecord archived{.device = frame->owner, .owner = frame->epoch, .record = frame->events[i]};
            const auto record = archived.encode(m_buffer);

            if (!record || !m_journal.append(*record)) {
                m_full = true;
                return;
            }

            admit(archived);
            m_acks.add(frame->owner, number, frame->epoch);
            asked(frame->owner, frame->events[i]);
        }
    }

    /**
     * Under a full root, a device's `R` record of a request that the root's class has a rule for, once archived: applied
     * as a partial root applies one, in the order records arrive, numbered by the device's requests so far. Its `Q`
     * record follows the `D`, so boot replays it and never runs it again from the `D` (docs/full-root.md).
     * @throws HardError With `Error::Requests` past the device's 4,294,967,295th request, which stops the root: a
     * sequence never wraps.
     */
    void asked(DeviceId owner, std::span<const std::uint8_t> record) {
        if (record.empty() || record[0] != LocalRecords::request_kind)
            return;

        const auto made = LocalRecords::request(record);

        if (made.type == Report::type || request_bytes(made.type) != made.data.size())
            return;

        if (applied(owner) == max_request_sequence)
            throw HardError(Error::Requests, "a device's 4,294,967,295 requests are made");

        const auto sequence = applied(owner) + 1;

        const Game::Call call{.entry = Game::Entry::Request, .code = made.type, .values = made.data};
        m_record.kind = RootRecord::request_kind;
        m_record.owner = owner;
        m_record.sequence = sequence;
        m_record.code = made.type;
        apply(call, context(owner, sequence));
    }

    /**
     * The organizer's correction of device or card `device`: `writes` set its values, absolute, in the session's phase
     * `phase` (`Timeline::phase`). A field of its class, or its own component of a local or neighborhood LVar, goes
     * to it, journaled as one `X` record before it is sent. Returns its number. A shared value is set by `change`.
     * @param game Its class, to check the writes against; null where the root does not run it (a partial root), and
     * the device ignores what it does not have.
     * @throws std::invalid_argument If a write names no such value of its class, a value is out of its range, or under a
     * partial root the device's pending corrections of the phase would set more than 16 values together
     * (`Corrections::fits`).
     * @throws std::runtime_error If the journal is full.
     */
    std::uint32_t correct(DeviceId device, const Game* game, std::span<const Correction::Write> writes,
                          std::uint32_t phase) {
        if (writes.empty() || writes.size() > Correction::max_writes)
            throw std::invalid_argument("a correction sets 1 to 16 values");

        if (m_full)
            throw std::runtime_error("the root's journal is full");

        Correction correction{.device = device, .number = m_corrections.next(), .pause = phase};

        for (const auto& write : writes) {
            const auto at = game ? Correction::index(*game, write.code, write.key) : std::nullopt;
            State state{};

            if (game && (!at || !game->assign(state, *at, write.value)))
                throw std::invalid_argument("a value the device's class does not have, or wider than its field");

            if (at && *at < game->field_count() &&
                (write.value < game->field(*at).min || write.value > game->field(*at).max))
                throw std::invalid_argument("a value out of its range");

            correction.writes.push_back(write);
        }

        if (!m_corrections.fits(correction))
            throw std::invalid_argument("a device takes at most 16 values in one phase under a partial root");

        const auto bytes = correction.encode(m_buffer);

        if (!bytes || !m_journal.append(*bytes)) {
            m_full = true;
            throw std::runtime_error("the root's journal is full");
        }

        const auto number = correction.number;
        m_corrections.add(std::move(correction));
        return number;
    }

    /**
     * Under `corrections: "liveCorrections"`, a correction of each event whose merge took its place since the last
     * call, which has its device run the merge on its own state: journaled as an `X` record, then sent until the
     * device's own `X` arrives (docs/full-root.md). Once sent, it stands. A merge of an event whose recorded values the
     * root does not keep, as the event's record did not replay, sends nothing.
     */
    void take_back() {
        if (!live || !m_order || m_full)
            return;

        for (const auto& merged : m_order->taken()) {
            const auto kept = std::ranges::find_if(m_kept, [&](const Kept& item) {
                return item.event == merged.event && item.device == merged.device && item.when == merged.when;
            });

            if (kept == m_kept.end())
                continue;

            // Sent before the root restarted.
            if (m_corrections.merged(merged.device, merged.when, merged.event)) {
                m_kept.erase(kept);
                continue;
            }

            Correction correction{.device = merged.device,
                                  .number = m_corrections.next(),
                                  .pause = Correction::live,
                                  .event = merged.event,
                                  .when = merged.when,
                                  .values = kept->values};
            const auto bytes = correction.encode(m_buffer);

            if (!bytes || !m_journal.append(*bytes)) {
                m_full = true;
                return;
            }

            m_corrections.add(std::move(correction));
            m_kept.erase(kept);
        }
    }

    /// The session's corrections: their status, and the source that sends the pending ones.
    Corrections& corrections() {
        return m_corrections;
    }

    /// The latest the session clock is known to have been.
    std::uint32_t session() const {
        return m_session_time;
    }

    const Corrections& corrections() const {
        return m_corrections;
    }

    /// The shared values of the session, or null in a game without any.
    shared::Order* order() const {
        return m_order.get();
    }

    /// Counts a device's write, in its place in time, once it is in the journal.
    bool take(const shared::Write& write, std::uint32_t session) override {
        if (m_full || write.number != m_order->counted(write.device) + 1)
            return false;

        auto counted = write;

        if (write.when > session + GameClock::tolerance_ms) {
            // Made by a later clock, that the root may be about to hear of (`Device::move_clock`): it waits a minute.
            if (GameClock::ahead(write.when, session)) {
                if (!m_ahead || session >= *m_ahead + 2 * ahead_ms)
                    m_ahead = session;

                if (session < *m_ahead + ahead_ms)
                    return false;
            }

            counted.when = session;
        }

        m_session_time = std::max(m_session_time, counted.when);

        // First, as it refuses a write of one device too many. One that is not in the journal is never answered.
        if (!m_order->count(counted, m_session_time))
            return false;

        LocalRecords::Bytes buffer;
        const auto bytes = CountedWrite::encode(counted, buffer);

        if (!bytes || !m_journal.append(*bytes))
            m_full = true;

        return !m_full;
    }

    bool stopped() const override {
        return m_full;
    }

    void take(const shared::Confirmation&, std::uint32_t) override {}

    /**
     * The organizer's change of shared values, at session clock `session`: sets or adds. It is journaled, takes its place
     * in the order things happened and goes out with the next answer. Returns its number.
     * @throws std::invalid_argument If it is not such a change of this game's values.
     * @throws std::runtime_error If the journal is full or there were too many.
     */
    std::uint32_t change(std::span<const shared::Part> parts, std::uint32_t session) {
        if (!changeable(parts))
            throw std::invalid_argument("not a change of this game's shared values, or past their limits");

        m_session_time = std::max(m_session_time, session);
        const auto counted = m_order->counted(shared::organizer);

        if (counted == shared::max_write)
            throw std::runtime_error("the organizer made too many changes");

        const auto number = counted + 1;

        if (!take({.device = shared::organizer,
                   .number = number,
                   .when = m_session_time,
                   .event = 0,
                   .parts = {parts.begin(), parts.end()}},
                  m_session_time))
            throw std::runtime_error("the root's journal is full, or the organizer made too many changes");

        return number;
    }

    /**
     * The organizer's decision about the conflicts of the event `device` made at session clock `when`: it stands, or its
     * merge takes its place.
     * @throws std::invalid_argument If there are none, or it has no merge to apply, or not yet.
     * @throws std::runtime_error If the journal is full.
     */
    void decide(DeviceId device, std::uint32_t when, shared::Decision decision) {
        if (m_order && decision == shared::Decision::Apply && m_order->unheard(device, when))
            throw std::invalid_argument("what that event changed is not heard yet, or counted at another time: try later, or dismiss it");

        if (!m_order || !m_order->decide(device, when, decision))
            throw std::invalid_argument("no conflict of that device and time, or no merge of it");

        if (!journal({.decision = decision, .device = device, .when = when}))
            throw std::runtime_error("the root's journal is full");
    }

    /// Whether the organizer may make the change `parts`.
    bool changeable(std::span<const shared::Part> parts) const {
        const auto slots = m_order ? m_game.shared() : std::span<const shared::Slot>{};

        return !parts.empty() && parts.size() <= shared::Write::max_parts &&
               std::ranges::all_of(parts, [&](const shared::Part& part) {
                   if (part.slot >= slots.size())
                       return false;

                   const auto& slot = slots[part.slot];
                   return part.operation == shared::Operation::Add ||
                          (part.operation == shared::Operation::Set && part.amount >= slot.low &&
                           part.amount <= slot.high);
               });
    }

    std::uint32_t number() const override {
        return m_order->number();
    }

    shared::Confirmation answer(std::uint32_t since) override {
        return m_order->confirm(since);
    }

    /// What the root has heard, it has counted.
    std::vector<shared::Counter> uncounted() const override {
        return {};
    }

    shared::WriteNumber heard(DeviceId device) const override {
        return m_order->counted(device);
    }

    shared::WriteNumber counted(DeviceId device) const override {
        return m_order->counted(device);
    }

    std::optional<shared::Write> held(DeviceId, shared::WriteNumber) const override {
        return std::nullopt;
    }

    /// The last request sequence applied for `owner`.
    std::uint32_t applied(DeviceId owner) const {
        return m_last.get(owner);
    }

    const State& state() const {
        return m_state;
    }

    /// Value `index` of the state: a scalar field, or past them an own component (`Game::value`).
    std::uint64_t value(std::size_t index) const {
        return m_game.value(m_state, index);
    }

    std::uint32_t timeline_events() const {
        return m_timeline_events;
    }

    /// Root events applied.
    std::uint32_t events() const {
        return m_events;
    }

    std::uint32_t count() const {
        return m_timeline_events;
    }

    /// Timeline event `number`, read back from the record that emitted it.
    /// The register's arguments of `timeline_event`: its data at their widths, empty if its type is not the package's.
    std::vector<std::uint8_t> args(const TimelineEvent& timeline_event) const {
        if (m_game.data_bytes(Game::Entry::Reaction, timeline_event.type) != timeline_event.data.size())
            return {};

        return timeline_event.data;
    }

    std::optional<TimelineEvent> timeline_event(std::uint32_t number) const {
        if (number == 0 || number > m_timeline_events)
            return std::nullopt;

        const auto slot = (number - 1) / event_stride;

        if (!m_index.contains(slot))
            scan();

        const auto found = m_index.find(slot);

        if (found == m_index.end())
            return std::nullopt;

        // Newest first, as the one just made is asked for most: the devices' records since the index's one may be many.
        std::optional<TimelineEvent> out;

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t) {
                if (entry.handle.entry_id < found->second)
                    return false;

                if (!RootRecord::is(bytes))
                    return true;

                const auto record = RootRecord::decode(bytes, m_game);

                if (record.pushed() && record.timeline_events == number)
                    out = record.emitted;

                return !out && record.timeline_events >= number;
            },
            DeviceJournal::Order::NewestFirst);

        return out;
    }

    /// LVar slot `slot` as the root's rules read it: the joined table, floored by what journaled records read.
    std::uint32_t lvar(std::uint8_t slot) const {
        return std::max(m_carrier.lvars().value(slot), m_floors[slot]);
    }

    /// Timeline events of this session the timeline refused, replayed ones included; the organizer is told
    /// (`Run::warning`).
    std::uint32_t refused() const {
        return m_refused;
    }

    /// Whether the journal is full, so the root acknowledges nothing more until a new session; for `Node::problem()`.
    bool full() const {
        return m_full;
    }

    /// Whether the root's snapshot outgrew one journal record, which also stops it (`full`).
    bool oversized() const {
        return m_oversized;
    }

    /// `Q` and `E` records the last `open` replayed through the class.
    std::size_t replayed() const {
        return m_replayed;
    }

  private:
    /// The values a rule reads, into a reused list, and the timeline event it emits.
    struct Recorder final : bayou::Effects {
        const StateCarrier& carrier;
        std::vector<LvarRead>& reads;
        std::optional<TimelineEvent> emitted;
        std::vector<shared::Part> shares;
        std::vector<shared::Part> tests;
        bool twice = false;

        Recorder(const StateCarrier& source, std::vector<LvarRead>& out) : carrier(source), reads(out) {
            reads.clear();
        }

        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void share(const shared::Part& part) override {
            shares.push_back(part);
        }

        void test(const shared::Part& part) override {
            tests.push_back(part);
        }

        void push_timeline_event(std::uint32_t type, std::span<const std::uint8_t> data) override {
            twice = twice || emitted.has_value();
            emitted = TimelineEvent{.type = static_cast<std::uint8_t>(type), .data = {data.begin(), data.end()}};
        }

        /// Each slot once: a rule reads the same value every time, and a record holds at most 255 reads.
        void read(std::uint32_t code, std::uint32_t slot, std::uint32_t value) override {
            const auto index = carrier.lvars().slot_of(code, slot);

            if (!index)
                return;

            if (std::ranges::none_of(reads, [&](const LvarRead& read) { return read.slot == *index; }))
                reads.push_back({.slot = *index, .value = value});
        }
    };

  public:
    /// Shared and LVar values as the root reads them live: the LVars' joined table, floored by what journaled records
    /// read.
    struct Live final : bayou::Reads {
        const BasicRootPlay& play;

        explicit Live(const BasicRootPlay& owner) : play(owner) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto index = play.m_carrier.lvars().slot_of(code, slot);
            return index ? play.lvar(*index) : 0;
        }

        std::optional<std::int32_t> shared(std::uint32_t slot) const override {
            if (!play.m_order)
                return std::nullopt;

            const auto values = play.m_order->values();
            return slot < values.size() ? values[slot].value : play.m_order->work_out(slot - values.size());
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0; // The root class has no neighborhood fields (scope rule).
        }
    };

  private:
    /// LVar values as a journaled record holds them.
    struct Recorded final : bayou::Reads {
        const StateCarrier& carrier;
        const std::vector<LvarRead>& reads;

        Recorded(const StateCarrier& source, const std::vector<LvarRead>& recorded)
            : carrier(source), reads(recorded) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto index = carrier.lvars().slot_of(code, slot);

            for (const auto& read : reads) {
                if (index && read.slot == *index)
                    return read.value;
            }

            throw std::runtime_error("a replayed rule read an LVar its record does not hold");
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0;
        }
    };

    Game& m_game;
    DeviceJournal& m_journal;
    StateCarrier& m_carrier;
    AckBatch& m_acks;
    std::uint32_t m_session = 0;
    DeviceId m_owner = 0;
    State m_state{};
    /// Per device, the last request sequence applied (0: none yet).
    PerDevice<std::uint32_t> m_last;
    std::array<std::uint32_t, LvarTable::max_slots> m_floors{};
    std::uint32_t m_timeline_events = 0;
    std::uint32_t m_events = 0;
    std::uint32_t m_refused = 0; ///< Timeline events the timeline refused.
    std::vector<std::uint64_t> m_next_ticks; ///< By root tick: its next period's game time, 0 until known.
    bool m_full = false;
    bool m_oversized = false;
    std::size_t m_since = 0;    ///< `Q` and `E` records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Records the last open replayed.
    /// Entry id of the record of timeline event 1, 17, 33, …, by (number − 1) / 16. Ids, not indices: an index shifts
    /// if a sector of the session holding only superseded control records is reused.
    mutable std::map<std::uint32_t, std::uint32_t> m_index;
    /// Entry id of the snapshot boot started from, while the records before it are not indexed yet.
    mutable std::optional<std::uint32_t> m_unindexed;
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    std::unique_ptr<shared::Order> m_order; ///< The shared values, in a game with any.
    shared::Write m_staged;                 ///< What the last root event changes of them, until it is journaled.
    std::uint32_t m_settled = 0;            ///< Up to when `settle` last looked.
    static constexpr std::uint32_t ahead_ms = 60'000; ///< How long a write of a later clock waits.
    std::optional<std::uint32_t> m_ahead;   ///< When one was last heard first.
    std::uint32_t m_session_time = 0;            ///< The latest the session clock is known to have been.
    Corrections m_corrections;            ///< The organizer's corrections, and merges run live.

    /// What an event with a merge recorded, under "liveCorrections", until its merge is sent (`take_back`).
    struct Kept {
        DeviceId device = 0;
        std::uint32_t when = 0;
        std::uint8_t event = 0;
        std::vector<std::uint8_t> values;
    };

    std::vector<Kept> m_kept;
    RootRecord m_record{};                ///< The record being applied; its lists keep their capacity between requests.
    RequestFrame m_frame{};               ///< The frame being applied; its lists keep their capacity between frames.
    std::vector<LvarRead> m_replay_reads; ///< Reads a replayed rule makes.
    /// One journal record: what is appended, and what a timeline event lookup reads back.
    mutable std::vector<std::uint8_t> m_buffer;
    mutable bayou::OngoingEvents m_ongoing; ///< What the root event being run reads as underway (`event_context`).

    /// Requests are seeded by their owner and sequence, root events by the root and their count.
    bayou::ExecutionContext context(DeviceId owner, std::uint32_t sequence) const {
        return {.id = {.origin = static_cast<bayou::Origin>(owner), .sequence = sequence},
                .epoch = m_session,
                .origin_identity = owner,
                .owner_identity = owner};
    }

    /// A root event's context, made at session clock `made`, with the timeline events underway then (`ongoing_at`).
    bayou::ExecutionContext event_context(std::uint32_t made) const {
        auto out = context(m_owner, m_events + 1);
        m_ongoing.clear();

        if (ongoing_at)
            m_ongoing = ongoing_at(made);

        out.ongoing = &m_ongoing;
        return out;
    }

    /// Of the arms of a branched root event, the first whose guard holds on the root's state; the first arm if none.
    std::optional<Game::Call> first_arm(const Game::Call& call, const bayou::Reads& reads, std::uint32_t game_time) {
        struct Quiet final : bayou::Effects {
            void request(std::uint32_t, std::span<const std::uint8_t>) override {}
            void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}
            void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
        };

        return m_game.first_arm(call, m_state, game_time, reads, m_values, [&](const Game::Call& arm) {
            auto probe = m_state;
            Quiet quiet;
            return m_game.execute(probe, arm, event_context(m_session_time), reads, quiet, Game::Phases::Guard) ==
                   Game::Outcome::Applied;
        });
    }

    Result event_record(const Game::Call& call) {
        m_record.kind = RootRecord::event_kind;
        m_record.owner = 0;
        m_record.sequence = 0;
        m_record.code = static_cast<std::uint8_t>(call.code);
        return apply(call, event_context(m_session_time));
    }

    /**
     * Runs a request rule or root event, journals it, commits, snapshots, then hands out its timeline event. A root
     * event that does not apply is not journaled: unlike a request, it has no sequence to account for. A request is
     * journaled whatever its outcome (a false guard, or data out of range): it consumed the sequence, and the device's
     * outbox moves on once it is acknowledged.
     */
    Result apply(const Game::Call& call, const bayou::ExecutionContext& context) {
        auto& record = m_record;
        Live reads(*this);
        Recorder recorder(m_carrier, record.reads);
        auto candidate = m_state;
        auto outcome = m_game.execute(candidate, call, context, reads, recorder);

        if (recorder.twice || recorder.shares.size() > shared::Write::max_game_parts)
            outcome = Game::Outcome::Failed;

        const auto applied = outcome == Game::Outcome::Applied;
        record.made = m_session_time;

        if (record.kind == RootRecord::event_kind && !applied)
            return Result::Refused;

        // Before the record, so that the root stops with nothing of the event kept, not with its state changed and its
        // write lost.
        if (applied && !recorder.shares.empty() && m_order && m_order->counted(m_owner) >= write_limit)
            throw HardError(Error::Requests, "the root's 4,294,967,295 writes to shared values are made");

        record.values.assign(call.values.begin(), call.values.end());
        record.applied = applied;
        record.emitted.reset();
        record.refused = false;

        // Before the record: a timeline event the timeline cannot take is refused, and the record says so.
        if (applied && recorder.emitted) {
            record.emitted = std::move(recorder.emitted);
            record.refused = fits && !fits(*record.emitted);
        }

        record.timeline_events = m_timeline_events + (record.pushed() ? 1 : 0);

        if (record.emitted)
            record.emitted->number = record.pushed() ? record.timeline_events : 0;

        const auto bytes = record.encode(std::span(m_buffer).first(m_journal.max_record_size()));
        const auto handle = bytes ? m_journal.append(*bytes) : std::nullopt;

        if (!handle) {
            m_full = true;
            return Result::Full;
        }

        // Everything a snapshot holds is committed before it, this record included; the timeline event goes out last,
        // so a throwing `on_timeline_event` leaves the root consistent.
        commit(record, applied ? &candidate : nullptr);
        index_timeline_event(record, handle->entry_id);
        ++m_since;

        if (applied)
            stage(record, recorder);

        share();
        snapshot();

        if (record.pushed() && on_timeline_event)
            on_timeline_event(*record.emitted);

        return Result::Applied;
    }

    /// Keeps what the root event or request rule in `record` changes of shared values for `share`, and what a root event
    /// tested of them, where that write comes. A request is decided as it arrives, and never judged again.
    void stage(const RootRecord& record, Recorder& recorder) {
        m_staged = {.event = record.code, .parts = std::move(recorder.shares)};

        if (recorder.tests.empty() || record.kind == RootRecord::request_kind)
            return;

        const Game::Call call{.entry = Game::Entry::Event, .code = record.code, .values = record.values};
        Recorder merge(m_carrier, m_replay_reads);
        auto state = m_state;
        Recorded reads(m_carrier, m_replay_reads);
        const auto application = m_game.merge(record.code);
        const auto merges = application && m_game.execute(state, call, context(m_owner, m_events), reads, merge, Game::Phases::Merge) ==
                                               Game::Outcome::Applied;
        const auto last = m_order->counted(m_owner);
        const shared::WriteNumber write = m_staged.parts.empty() ? 0 : last + 1;
        check({.device = m_owner,
               .when = record.made + 1,
               .write = write,
               .last = last,
               .code = record.code,
               .application = application.value_or(shared::Application::ManualHighSeverity),
               .merges = merges},
              recorder.tests, merge.shares);
    }

    /// Counts what the last root event changed as the root's own write, which happened now: after all it had counted.
    /// `apply` stopped before an event that would number past `write_limit`.
    void share() {
        if (m_staged.parts.empty())
            return;

        auto write = std::exchange(m_staged, {});
        const auto last = m_order->counted(m_owner);
        write.device = m_owner;
        write.number = last + 1;
        write.when = ++m_session_time;
        take(write, m_session_time);
    }

    /// The state a journaled record leaves, shared by the live path and replay: floors, the owner's sequence or the
    /// event count, root state and the timeline event count.
    void commit(const RootRecord& record, const State* candidate) {
        for (const auto& read : record.reads)
            m_floors[read.slot] = std::max(m_floors[read.slot], read.value);

        if (record.kind == RootRecord::request_kind)
            m_last.at(record.owner) = record.sequence;
        else
            ++m_events;

        if (candidate) {
            m_state = *candidate;
            publish();
        }

        if (record.pushed())
            m_timeline_events = record.timeline_events;

        if (record.refused)
            ++m_refused;
    }

    /**
     * Writes a `P` record of the root's own play after every 256 records. Only a boot shortcut: one that finds no room
     * is skipped, and boot replays further back. One that outgrew a journal record stops the root (`oversized`, then
     * `Error::StorageFull`): a snapshot split across records is an open question
     * (docs/architecture.md).
     */
    void snapshot() {
        if (views || m_since < snapshot_records)
            return;

        RootSnapshot snapshot{.timeline_events = m_timeline_events, .events = m_events, .refused = m_refused};
        snapshot.state.assign(m_state.begin(), m_state.begin() + static_cast<std::ptrdiff_t>(m_game.state_bytes()));
        m_last.each([&](DeviceId owner, std::uint32_t sequence) { snapshot.owners.emplace_back(owner, sequence); });

        for (std::size_t slot = 0; slot < m_floors.size(); ++slot) {
            if (m_floors[slot])
                snapshot.floors.push_back({static_cast<std::uint8_t>(slot), m_floors[slot]});
        }

        const auto bytes = snapshot.encode(std::span(m_buffer).first(m_journal.max_record_size()));

        if (bytes)
            m_journal.append(*bytes);
        else
            m_full = m_oversized = true;

        m_since = 0;
    }

    /// Rebuilds the root from its session: newest first to the newest `P`, then forward from it through the class. A
    /// device's `D` records of another owner number than its view's were of a class it no longer plays, whose view is
    /// gone.
    void recover() {
        std::optional<std::size_t> from;

        // The devices with a `U`, whose records the views keep as boot admits them: a rebuild cannot read the journal
        // within this read (docs/sessions.md#late-entries).
        _boot_passes = 1;

        if (views && late) {
            std::vector<DeviceId> found;
            ++_boot_passes;
            m_journal.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                if (DeviceRecord::is(bytes)) {
                    const auto record = DeviceRecord::decode(bytes);

                    if (LateRecord::is(record.record) && std::ranges::find(found, record.device) == found.end())
                        found.push_back(record.device);
                }

                return true;
            });
            views->keep(std::move(found));
            views->history = [this](DeviceId id, std::uint32_t owner, std::uint32_t skip,
                                    const std::function<void(std::span<const std::uint8_t>)>& visit) {
                std::uint32_t seen = 0;
                m_journal.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
                    if (DeviceRecord::is(bytes)) {
                        const auto record = DeviceRecord::decode(bytes);

                        if (record.device == id && record.owner == owner && ++seen > skip)
                            visit(record.record);
                    }

                    return true;
                });
            };
        }

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] != RootSnapshot::kind) {
                    ++m_since;
                    return true;
                }

                restore(RootSnapshot::decode(bytes));
                from = index;
                m_unindexed = entry.handle.entry_id;
                return false;
            },
            DeviceJournal::Order::NewestFirst);

        m_journal.records(
            [&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (from && index <= *from)
                    return true;

                if (views && DeviceRecord::is(bytes)) {
                    const auto record = DeviceRecord::decode(bytes);

                    if (const auto* device = views->device(record.device); device && device->owner == record.owner)
                        admit(record);

                    return true;
                }

                if (Correction::is(bytes)) {
                    auto correction = Correction::decode(bytes);

                    if (!correction)
                        throw std::runtime_error("a malformed correction in a root's journal");

                    m_corrections.add(std::move(*correction));
                    return true;
                }

                if (m_order && bytes[0] == CountedWrite::kind) {
                    const auto write = CountedWrite::decode(bytes);
                    m_session_time = std::max(m_session_time, write.when);
                    m_order->count(write, write.when);

                    if (write.device == m_owner)
                        m_staged = {};

                    return true;
                }

                if (m_order && bytes[0] == Ruling::kind) {
                    const auto ruling = Ruling::decode(bytes);

                    if (ruling.decision == shared::Decision::Settle)
                        m_order->settle(ruling.when);
                    else
                        m_order->decide(ruling.device, ruling.when, ruling.decision);

                    return true;
                }

                if (!RootRecord::is(bytes))
                    throw std::runtime_error("an unknown record in a root's journal");

                const auto record = RootRecord::decode(bytes, m_game);
                m_session_time = std::max(m_session_time, record.made);
                replay(record);
                index_timeline_event(record, entry.handle.entry_id);
                ++m_replayed;
                return true;
            });

        // Power was cut before the last event's write.
        share();

        if (views && late)
            views->keep({});
    }

    void restore(const RootSnapshot& snapshot) {
        if (snapshot.state.size() != m_game.state_bytes())
            throw std::runtime_error("root snapshot does not match the class");

        m_state = {};
        std::copy(snapshot.state.begin(), snapshot.state.end(), m_state.begin());
        m_last.clear();

        for (const auto& [owner, sequence] : snapshot.owners) {
            if (owner == 0 || owner > max_device_id)
                throw std::runtime_error("root snapshot holds an id no frame can carry");

            m_last.at(owner) = sequence;
        }
        m_floors.fill(0);

        for (const auto& floor : snapshot.floors)
            m_floors[floor.slot] = floor.value;

        m_timeline_events = snapshot.timeline_events;
        m_events = snapshot.events;
        m_refused = snapshot.refused;
    }

    /// Keeps the entry id of a record that emitted timeline event 1, 17, 33, …
    void index_timeline_event(const RootRecord& record, std::uint32_t entry_id) const {
        if (record.pushed() && (record.timeline_events - 1) % event_stride == 0)
            m_index.emplace((record.timeline_events - 1) / event_stride, entry_id);
    }

    /// Indexes the records before the snapshot boot started from, once, on the first fetch that needs them.
    void scan() const {
        if (!m_unindexed)
            return;

        m_journal.records([&](const DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes, std::size_t) {
            if (entry.handle.entry_id == *m_unindexed)
                return false;

            if (RootRecord::is(bytes))
                index_timeline_event(RootRecord::decode(bytes, m_game), entry.handle.entry_id);

            return true;
        });

        m_unindexed.reset();
    }

    void replay(const RootRecord& record) {
        const auto request = record.kind == RootRecord::request_kind;

        const Game::Call call{
            .entry = request ? Game::Entry::Request : Game::Entry::Event, .code = record.code, .values = record.values};
        Recorded reads(m_carrier, record.reads);
        Recorder recorder(m_carrier, m_replay_reads);
        auto candidate = m_state;
        const auto outcome = m_game.execute(
            candidate, call, request ? context(record.owner, record.sequence) : event_context(record.made), reads,
            recorder);
        const auto applied = outcome == Game::Outcome::Applied && !recorder.twice;
        auto emitted = applied ? recorder.emitted : std::nullopt;

        // The record says whether the timeline refused it; replay does not ask the timeline again.
        if (emitted)
            emitted->number = record.refused ? 0 : m_timeline_events + 1;

        // A root event is journaled only once it applied; any record applies again as it did, emitting exactly what it
        // emitted, numbered next unless refused.
        const auto timeline_events = m_timeline_events + (emitted && !record.refused ? 1 : 0);

        if ((!request && !record.applied) || applied != record.applied || emitted != record.emitted ||
            timeline_events != record.timeline_events)
            throw std::runtime_error("a journaled root record no longer replays the same");

        commit(record, applied ? &candidate : nullptr);

        if (applied)
            stage(record, recorder);
    }

    /// A device's archived record: an `X` is its delivery of a correction, and an event's tests are checked from now on.
    void admit(const DeviceRecord& record) {
        views->admit(record);

        const auto* device = views->device(record.device);

        // A visit made no test, so those there are the record's before it.
        if (m_order && device->broken.empty() && record.record[0] != LocalRecords::visit_kind && !device->view->tests().empty())
            check(record, *device);

        if (const auto correction = Correction::decode(record.record))
            m_corrections.delivered(record.device, correction->number);
    }

    /// The tests that the record just admitted made, and if it is an event what its merge would change.
    void check(const DeviceRecord& record, const RootViews::Device& device) {
        const auto& game = *views->loaded(device.class_index);
        shared::Order::Event event{.device = record.device, .last = device.written};
        std::optional<std::vector<shared::Part>> merge;

        if (record.record[0] == LocalRecords::event_kind) {
            const auto made = LocalRecords::event(record.record, game);
            const auto application = game.merge(made.code);
            event.write = made.write.value_or(0);

            if (application)
                merge = device.view->merge(record.record);

            if (merge) {
                event.merges = true;
                event.application = *application;

                // Under "liveCorrections" the device may run the merge later, on what the event recorded.
                if (live && made.values.size() <= Correction::max_values)
                    m_kept.push_back({record.device, made.made, made.code, {made.values.begin(), made.values.end()}});
            }
        }

        // A merged run of ticks holds many events.
        for (const auto& test : device.view->tests()) {
            event.when = test.made;
            event.code = test.event;
            m_order->check(event, test.part);
        }

        for (const auto& part : merge.value_or(std::vector<shared::Part>{}))
            m_order->check(event, part);
    }

    /// A root event's tests and what its merge would change.
    void check(const shared::Order::Event& event, std::span<const shared::Part> tests, std::span<const shared::Part> merge) {
        for (const auto parts : {tests, merge}) {
            for (const auto& part : parts)
                m_order->check(event, part);
        }
    }

    /// Journals a ruling; false if the journal is full.
    bool journal(const Ruling& ruling) {
        const auto bytes = m_full ? std::nullopt : ruling.encode(m_buffer);
        m_full = !bytes || !m_journal.append(*bytes);
        return !m_full;
    }

    /// Gives the carrier the root's own LVar components.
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
                                  .value = static_cast<std::uint32_t>(m_game.value(m_state, m_game.field_count() + i))});
        }

        m_carrier.beacon(m_events, {});
    }
};

using RootPlay = BasicRootPlay<chronicler::Chronicler>;

/// The organizer's warning once the timeline refused `refused` timeline events of the session; the game goes on.
inline std::string timeline_warning(std::uint32_t refused) {
    return "the timeline is full: " + std::to_string(refused) + " timeline event" + (refused == 1 ? "" : "s") +
           " refused; the game goes on";
}

/**
 * @brief Root: pushes into the register's timeline the timeline events `root`'s records hold and the timeline lacks, in
 * order: the newest at once, `prepared` if a prepared step of the schedule sends it, and after a restart those whose
 * push the register missed (a crash between a record and its push). Each was admitted by `RootPlay::fits` before its record, so only the timeline's capacity can refuse it
 * (`Device::push`); one that is refused stays owed and is tried at the next call.
 */
template <class Device, class Log>
void push_timeline(Device& device, const BasicRootPlay<Log>& root, std::uint64_t local_ms,
                   std::optional<typename Device::Prepared> prepared = std::nullopt) {
    while (device.state().timeline.game_events() < root.count()) {
        const auto number = device.state().timeline.game_events() + 1;
        const auto timeline_event = root.timeline_event(number);
        // Only the newest, which a prepared step of the schedule sends now, is prepared; one owed since a restart is
        // pushed for now.
        const auto ahead = number == root.count() ? prepared : std::nullopt;

        if (!timeline_event || !device.push(timeline_event->type, root.args(*timeline_event), local_ms, ahead))
            return;
    }
}

} // namespace bricks::tet::partial
