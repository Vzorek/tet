#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/radio/per_owner.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"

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
 * Per owner it keeps the last request sequence applied: one at or below it is a duplicate (acknowledged again), the
 * next is applied, a gap drops the rest of the frame. Applying runs the class's rule over root state, the request's
 * data and the LVar values, which are the joined table floored by the largest value any journaled record read, so reads
 * never decrease across a restart. The `Q` or `E` record is journaled in the device journal, a false guard included,
 * before the state changes, the timeline event goes out or the ack is batched; the owner's sequence or the root event
 * count is committed with the state, so a `P` snapshot right after holds it. Boot reads newest first to the newest
 * snapshot and replays forward from it; replay commits the same way but hands out no timeline event. When the journal
 * refuses a record, or a record exceeds its bound, the root stops acknowledging. A timeline event the run's timeline
 * cannot take (`fits`) is refused alone: the record is journaled with it marked refused, the rule's effects apply and
 * the game goes on (`refused`). Its per-owner state grows in blocks as
 * owners first send (`PerOwner`), with no device limit; once a snapshot outgrows one journal record the root stops with
 * `Error::StorageFull` (`oversized`).
 * A request reuses one record and one buffer, so applying it allocates nothing unless it pushes a timeline event (its
 * data). A request of type 0 is a device's report of how its side of a transaction ended: journaled as a `Q` record
 * like any request, it runs no rule; the root keeps the newest in RAM (`reports`) for the organizer's view, and every
 * one in its journal. See tet/docs/partial-root-games.md#4-root-runtime and
 * tet/docs/neighborhood-interactions.md#reports-to-the-root.
 */
template <chronicler::Journal Log> class BasicRootPlay final {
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
    /// Transaction reports kept in RAM, the newest.
    static constexpr std::size_t kept_reports = 64;
    /// The timeline event index keeps the record of every 16th timeline event.
    static constexpr std::size_t event_stride = 16;

    /// Each timeline event once it is durable, to push into the run's timeline; never for one replayed.
    std::function<void(const TimelineEvent&)> on_timeline_event;
    /// Whether a timeline event fits the run's timeline; asked before its record is journaled. Unset: all fit. One that
    /// does not is refused: journaled as refused, never numbered or pushed.
    std::function<bool(const TimelineEvent&)> fits;
    std::size_t _duplicates = 0; ///< Requests received again since boot: their acks were lost.

    /// @throws std::invalid_argument If the class is not a partial-root runtime class.
    BasicRootPlay(Game& game, DeviceJournal& journal, StateCarrier& carrier, AckBatch& acks)
        : m_game(game), m_journal(journal), m_carrier(carrier), m_acks(acks) {
        if (game.abi() != 2)
            throw std::invalid_argument("not a partial-root runtime class");

        m_requests.fill(undeclared);
        m_requests[TransactionReport::type] = TransactionReport::words;

        for (std::uint32_t type = 1; type < 256; ++type) {
            if (const auto words = game.data_words(Game::Entry::Request, type);
                words && game.rules(type) && *words < 255)
                m_requests[type] = static_cast<std::uint8_t>(*words);
        }
    }

    /**
     * Starts the root's play in `run` as `owner`, from the journal's current run (whose `S` is durable): replays its
     * records, or starts from the class's initial state.
     */
    void open(std::uint32_t run, std::uint32_t owner, const bayou::SetupContext& setup = {},
              std::span<const bayou::SetupEntry> external = {}) {
        m_run = run;
        m_owner = owner;
        m_carrier.open(run, owner);
        m_acks.open(run);
        m_state = m_game.initial(setup, external);
        m_last.clear();
        m_buffer.resize(m_journal.max_record_size() + 1);
        m_record.words.reserve(Game::record_words);
        m_record.reads.reserve(LvarTable::max_slots);
        m_floors.fill(0);
        m_timeline_events = 0;
        m_events = 0;
        m_full = false;
        m_refused = 0;
        m_oversized = false;
        m_since = 0;
        m_replayed = 0;
        m_index.clear();
        m_unindexed.reset();
        m_reports.clear();
        m_report_count = 0;
        recover();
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

        // A request this class has no rule for drops the whole frame, so nothing applies past it.
        auto& frame = m_frame;

        if (!RequestFrame::read(bytes, m_requests, frame) || frame.run != m_run)
            return true;

        for (std::size_t i = 0; i < frame.requests.count(); ++i) {
            const auto result = request(frame.owner, frame.first + static_cast<std::uint32_t>(i),
                                        frame.requests.type(i), frame.requests.data(i));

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
            ++_duplicates;

            if (!m_full)
                m_acks.add(owner, last);

            return Result::Duplicate;
        }

        if (sequence != last + 1)
            return Result::Gap;

        if (m_full)
            return Result::Full;

        const Game::Call call{.entry = Game::Entry::Request, .code = type, .words = data};
        m_record.kind = RootRecord::request_kind;
        m_record.owner = owner;
        m_record.sequence = sequence;
        m_record.code = type;
        const auto result = type == TransactionReport::type ? keep(data) : apply(call, context(owner, sequence));

        if (result == Result::Applied)
            m_acks.add(owner, sequence);

        return result;
    }

    /// An organizer input through the root's device adapter: an event of the root class, also while paused.
    Result input(const std::string& event, bayou::DeviceTime time) {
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
    Result due(bayou::DeviceTime time) {
        if (m_full)
            return Result::Full;

        Live reads(*this);
        const auto call = m_game.due(m_state, time.game, reads, m_words);
        return call ? event_record(*call) : Result::Ignored;
    }

    /// The last request sequence applied for `owner`.
    std::uint32_t applied(std::uint32_t owner) const {
        return m_last.get(owner);
    }

    const State& state() const {
        return m_state;
    }

    /// Value `index` of the state: a scalar field, or past them an own component (`Game::value`).
    std::uint32_t value(std::size_t index) const {
        return m_game.value(m_state, index);
    }

    std::uint32_t timeline_events() const {
        return m_timeline_events;
    }

    std::uint32_t count() const {
        return m_timeline_events;
    }

    /// Timeline event `number`, read back from the record that emitted it.
    std::optional<TimelineEvent> timeline_event(std::uint32_t number) const {
        if (number == 0 || number > m_timeline_events)
            return std::nullopt;

        const auto slot = (number - 1) / event_stride;

        if (!m_index.contains(slot))
            scan();

        const auto found = m_index.find(slot);

        if (found == m_index.end())
            return std::nullopt;

        auto& log = m_journal.log();

        for (auto i = position(found->second); i < log.size(); ++i) {
            const auto bytes = std::span<const std::uint8_t>(m_buffer).first(log.read(i, m_buffer));

            if (!RootRecord::is(bytes))
                continue;

            const auto record = RootRecord::decode(bytes);

            if (record.pushed() && record.timeline_events == number)
                return record.emitted;

            if (record.timeline_events > number)
                break;
        }

        return std::nullopt;
    }

    /// LVar slot `slot` as the root's rules read it: the joined table, floored by what journaled records read.
    std::uint32_t lvar(std::uint8_t slot) const {
        return std::max(m_carrier.lvars().value(slot), m_floors[slot]);
    }

    /// Timeline events of this run the timeline refused, replayed ones included; the organizer is told
    /// (`Run::warning`).
    std::uint32_t refused() const {
        return m_refused;
    }

    /// Whether the journal is full, so the root acknowledges nothing more until a new run; for `Node::problem()`.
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

    /// The newest transaction reports since boot (at most `kept_reports`), oldest first, for the organizer's view.
    std::span<const TransactionReport> reports() const {
        return m_reports;
    }

    /// Transaction reports applied since boot, those the last `open` replayed included.
    std::uint32_t report_count() const {
        return m_report_count;
    }

  private:
    /// The values a rule reads, into a reused list, and the timeline event it emits.
    struct Recorder final : bayou::Effects {
        const StateCarrier& carrier;
        std::vector<LvarRead>& reads;
        std::optional<TimelineEvent> emitted;
        bool twice = false;

        Recorder(const StateCarrier& source, std::vector<LvarRead>& out) : carrier(source), reads(out) {
            reads.clear();
        }

        void request(std::uint32_t, std::span<const std::uint32_t>) override {}

        void push_timeline_event(std::uint32_t type, std::span<const std::uint32_t> data) override {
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

    /// LVar values as the root reads them live: the joined table, floored by what journaled records read.
    struct Live final : bayou::Reads {
        const BasicRootPlay& play;

        explicit Live(const BasicRootPlay& owner) : play(owner) {}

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

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }
    };

    Game& m_game;
    DeviceJournal& m_journal;
    StateCarrier& m_carrier;
    AckBatch& m_acks;
    DataWords m_requests{};
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    State m_state{};
    /// Per owner, the last request sequence applied (0: none yet).
    PerOwner<std::uint32_t> m_last;
    std::array<std::uint32_t, LvarTable::max_slots> m_floors{};
    std::uint32_t m_timeline_events = 0;
    std::uint32_t m_events = 0;
    std::uint32_t m_refused = 0; ///< Timeline events the timeline refused.
    bool m_full = false;
    bool m_oversized = false;
    std::size_t m_since = 0;    ///< `Q` and `E` records since the newest snapshot.
    std::size_t m_replayed = 0; ///< Records the last open replayed.
    /// Entry id of the record of timeline event 1, 17, 33, …, by (number − 1) / 16. Ids, not indices: an index shifts
    /// if a sector of the run holding only superseded control records is reused.
    mutable std::map<std::uint32_t, std::uint32_t> m_index;
    /// Entry id of the snapshot boot started from, while the records before it are not indexed yet.
    mutable std::optional<std::uint32_t> m_unindexed;
    std::array<std::uint32_t, Game::record_words> m_words{};
    RootRecord m_record{};                ///< The record being applied; its lists keep their capacity between requests.
    RequestFrame m_frame{};               ///< The frame being applied; its lists keep their capacity between frames.
    std::vector<LvarRead> m_replay_reads; ///< Reads a replayed rule makes.
    /// One journal record: what is appended, and what a timeline event lookup reads back.
    mutable std::vector<std::uint8_t> m_buffer;
    std::vector<TransactionReport> m_reports; ///< The newest transaction reports, oldest first.
    std::uint32_t m_report_count = 0;

    /// Requests are seeded by their owner and sequence, root events by the root and their count.
    bayou::ExecutionContext context(std::uint32_t owner, std::uint32_t sequence) const {
        return {.id = {.origin = static_cast<bayou::Origin>(owner), .sequence = sequence},
                .epoch = m_run,
                .origin_identity = owner,
                .owner_identity = owner};
    }

    Result event_record(const Game::Call& call) {
        m_record.kind = RootRecord::event_kind;
        m_record.owner = 0;
        m_record.sequence = 0;
        m_record.code = static_cast<std::uint8_t>(call.code);
        return apply(call, context(m_owner, m_events + 1));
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

        if (recorder.twice)
            outcome = Game::Outcome::Failed;

        const auto applied = outcome == Game::Outcome::Applied;

        if (record.kind == RootRecord::event_kind && !applied)
            return Result::Refused;

        record.words.assign(call.words.begin(), call.words.end());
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
        snapshot();

        if (record.pushed() && on_timeline_event)
            on_timeline_event(*record.emitted);

        return Result::Applied;
    }

    /**
     * Journals a transaction report as a `Q` record that runs no rule, then keeps it: it changes no root state and
     * pushes no timeline event. One whose data is not a report's layout is journaled and dropped, as a request whose
     * guard is false.
     */
    Result keep(std::span<const std::uint32_t> data) {
        auto& record = m_record;
        record.words.assign(data.begin(), data.end());
        record.reads.clear();
        record.applied = TransactionReport::decode(data).has_value();
        record.timeline_events = m_timeline_events;
        record.emitted.reset();
        record.refused = false;
        const auto bytes = record.encode(std::span(m_buffer).first(m_journal.max_record_size()));

        if (!bytes || !m_journal.append(*bytes)) {
            m_full = true;
            return Result::Full;
        }

        commit(record, nullptr);
        ++m_since;
        snapshot();
        return Result::Applied;
    }

    /// Keeps report `data`, if it is one, among the newest.
    void remember(std::span<const std::uint32_t> data) {
        const auto report = TransactionReport::decode(data);

        if (!report)
            return;

        if (m_reports.size() == kept_reports)
            m_reports.erase(m_reports.begin());

        m_reports.push_back(*report);
        ++m_report_count;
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

        if (record.kind == RootRecord::request_kind && record.code == TransactionReport::type)
            remember(record.words);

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
     * (tet/docs/partial-root-games.md#open-questions).
     */
    void snapshot() {
        if (m_since < snapshot_records)
            return;

        RootSnapshot snapshot{.timeline_events = m_timeline_events, .events = m_events, .refused = m_refused};
        snapshot.state.assign(m_state.begin(), m_state.begin() + static_cast<std::ptrdiff_t>(m_game.state_bytes()));
        m_last.each(
            [&](std::uint32_t owner, std::uint32_t sequence) { snapshot.owners.emplace_back(owner, sequence); });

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

    /// Rebuilds the root from its run: newest first to the newest `P`, then forward from it through the class.
    void recover() {
        std::optional<std::size_t> from;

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

                if (!RootRecord::is(bytes))
                    throw std::runtime_error("an unknown record in a root's journal");

                const auto record = RootRecord::decode(bytes);
                replay(record);
                index_timeline_event(record, entry.handle.entry_id);
                ++m_replayed;
                return true;
            });
    }

    void restore(const RootSnapshot& snapshot) {
        if (snapshot.state.size() != m_game.state_bytes())
            throw std::runtime_error("root snapshot does not match the class");

        m_state = {};
        std::copy(snapshot.state.begin(), snapshot.state.end(), m_state.begin());
        m_last.clear();

        for (const auto& [owner, sequence] : snapshot.owners) {
            if (owner == 0 || owner > max_owner)
                throw std::runtime_error("root snapshot holds an owner no frame can carry");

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
                index_timeline_event(RootRecord::decode(bytes), entry.handle.entry_id);

            return true;
        });

        m_unindexed.reset();
    }

    /// The run's index of the record with `entry_id`: entry ids grow with the index.
    std::size_t position(std::uint32_t entry_id) const {
        auto& log = m_journal.log();
        std::size_t low = 0, high = log.size();

        while (low < high) {
            const auto middle = low + (high - low) / 2;

            if (log.entry_id(middle) < entry_id)
                low = middle + 1;
            else
                high = middle;
        }

        return low;
    }

    void replay(const RootRecord& record) {
        const auto request = record.kind == RootRecord::request_kind;

        if (request && record.code == TransactionReport::type) {
            if (record.applied != TransactionReport::decode(record.words).has_value() || record.emitted)
                throw std::runtime_error("a journaled report no longer replays the same");

            commit(record, nullptr);
            return;
        }

        const Game::Call call{
            .entry = request ? Game::Entry::Request : Game::Entry::Event, .code = record.code, .words = record.words};
        Recorded reads(m_carrier, record.reads);
        Recorder recorder(m_carrier, m_replay_reads);
        auto candidate = m_state;
        const auto outcome = m_game.execute(
            candidate, call, request ? context(record.owner, record.sequence) : context(m_owner, m_events + 1), reads,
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
                                  .value = m_game.value(m_state, m_game.field_count() + i)});
        }

        m_carrier.beacon(m_events, {});
    }
};

using RootPlay = BasicRootPlay<chronicler::Chronicler>;

/// The organizer's warning once the timeline refused `refused` timeline events of the run; the game goes on.
inline std::string timeline_warning(std::uint32_t refused) {
    return "the timeline is full: " + std::to_string(refused) + " timeline event" + (refused == 1 ? "" : "s") +
           " refused; the game goes on";
}

/**
 * @brief Root: pushes into the register's timeline the timeline events `root`'s records hold and the timeline lacks, in
 * order: the newest at once, and after a restart those whose push the register missed (a crash between a record and
 * its push). Each was admitted by `RootPlay::fits` before its record, so only the timeline's capacity can refuse it
 * (`Device::push`); one that is refused stays owed and is tried at the next call.
 */
template <class Device, class Log>
void push_timeline(Device& device, const BasicRootPlay<Log>& root, std::uint64_t local_ms) {
    while (device.state().timeline.game_events() < root.count()) {
        const auto timeline_event = root.timeline_event(device.state().timeline.game_events() + 1);

        if (!timeline_event || !device.push(timeline_event->type, timeline_event->data, local_ms))
            return;
    }
}

} // namespace bricks::tet::partial
