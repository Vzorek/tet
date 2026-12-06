#pragma once

#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/owner_link.hpp"

#include <functional>
#include <memory>

namespace bricks::tet::bayou {

using SessionGame = JsGame<>;
using DeviceJournal = NativeJournal<device_limits::members, device_limits::payload_words,
                                    device_limits::checkpoint_bytes, SessionGame::setup_words>;
using SessionLink = OwnerLink<device_limits::payload_words>;

/**
 * Operation slots of an owner history. The journal admits an operation only while the compact checkpoint still fits
 * with it, counting real record sizes, so the checkpoint fills before the slots unless operations are tiny; the slots
 * cover at least the worst case. See tet/docs/runtime.md#device-limits.
 */
inline constexpr std::size_t session_window = device_limits::window;
inline constexpr std::size_t session_worst_case_operations =
    DeviceJournal::worst_case_operations(device_limits::state_bytes, device_limits::targets, device_limits::seals);
static_assert(session_worst_case_operations >= 16, "device limits leave too few worst-case operations");
static_assert(NativeJournal<device_limits::members, device_limits::payload_words + 1, device_limits::checkpoint_bytes,
                            SessionGame::setup_words>::worst_case_operations(device_limits::state_bytes,
                                                                             device_limits::targets,
                                                                             device_limits::seals) < 16,
              "payload_words is the largest payload that leaves 16 worst-case operations");
static_assert(session_window >= session_worst_case_operations, "the slots must hold every worst-case operation");

using SessionReplica = Replica<SessionGame::State, SessionGame::Payload, device_limits::members, session_window,
                               device_limits::targets, device_limits::seals, SessionGame::App>;

/**
 * Operations one poll of a history may execute, commits and view rebuilding together. One execution measured 6–7 ms
 * on an ESP32-C3, so a poll stays near 40 ms, inside the board's 50 ms loop target. See
 * tet/docs/replication.md#cost-of-admission-and-commitment.
 */
inline constexpr std::size_t execution_budget = 6;

/** Root default: commit once complete watermarks prove the prefix, otherwise after 30 s. */
inline constexpr CommitPolicy default_commitment{.select = CommitPolicy::watermark_then_timeout, .timeout = 30'000};

/** What an owner history needs: the bound full root commits and archives it, and the owner link carries it. */
struct OwnerSessionConfig {
    Epoch<2> epoch;
    Origin local;
    std::uint32_t class_id;
    std::uint64_t package_id;
    SetupContext setup;
    std::span<const SetupEntry> external{};
    CommitPolicy commitment = default_commitment;
    DeltaTiming timing{};
    SessionReplica::CanForget can_forget = nullptr;
    void* eviction_context = nullptr;
    /**
     * Authority of a pausable game: whether an event created at session time `created` is skipped, judged at session
     * time `now`; empty while run control does not yet cover `created`. Unset: nothing is skipped.
     */
    std::function<std::optional<bool>(TimePoint created, TimePoint now)> discard_paused{};
    /**
     * Authority of a class whose local effects are final: the committed values its events' global reads take when
     * they are judged at commit (`JsGame::judge`). Null: no event reads another owner's global value.
     */
    const Reads* committed = nullptr;
    /// The device's own history: the global values it heard published, which its events' global reads record.
    const Reads* heard = nullptr;
};

/** One owner history. Root implementations supply archival storage; other devices use the device journal. */
class OwnerSession {
  public:
    virtual ~OwnerSession() = default;
    /// Submit a local event; a timed event records `game_time`, this device's game time.
    virtual Result submit(const SessionGame::Payload&, TimePoint, std::uint32_t game_time) = 0;
    virtual bool input(const std::string&, TimePoint, DeviceTime) = 0;
    /// Submit the scheduled event due at `game_time`, if any: at most one per call. Empty when none was tried.
    virtual std::optional<Result> fire(TimePoint, std::uint32_t game_time) = 0;
    /// Continue rebuilding the view within `execution_budget`; the history commits when the router polls it.
    virtual void maintain(TimePoint) = 0;
    virtual bool receive(std::uint32_t sender, TimePoint, std::span<const std::uint8_t>) = 0;
    virtual std::optional<LinkDatagram> poll(TimePoint, std::span<std::uint8_t>) = 0;
    /// Whether to stream operations ahead of the peer's acknowledgments, for relaying residents to carry; see
    /// tet/docs/relays.md.
    virtual void stream(bool) {}

    // The uplink's side of the history (tet/docs/radio.md#uplink): a resident's own operations go to the root as uplink
    // events, numbered by their sequence, instead of through the owner link.

    // The defaults are a history with no uplink side.

    /// Leaves this side's own operations to the uplink.
    virtual void uplinked(bool) {}
    /// Sequence of this side's last own operation.
    virtual std::uint32_t own_operations() const {
        return 0;
    }
    /// Encodes own operation `sequence` as an uplink event; nothing if it is not held or does not fit.
    virtual std::optional<std::size_t> write_own(std::uint32_t, std::span<std::uint8_t>) const {
        return std::nullopt;
    }
    /// The highest own operation the peer's progress acknowledged.
    virtual std::uint32_t peer_holds() const {
        return 0;
    }
    /// Root: admits one of the owner's operations from an uplink event; nothing if the bytes are not one.
    virtual std::optional<Result> deliver(TimePoint, std::span<const std::uint8_t>) {
        return std::nullopt;
    }
    /// The highest operation of the peer this side holds in order, what it acknowledges.
    virtual std::uint32_t holds() const {
        return 0;
    }
    /// While `on`, the peer's new operations wait unacknowledged (`Replica::hold_peers`).
    virtual void hold_peers(bool) {}
    virtual std::optional<std::string> render(bool paused, DeviceTime, const std::optional<Guest>& guest) = 0;
    virtual WriteResult checkpoint() = 0;
    virtual const SessionReplica& replica() const = 0;
    virtual TimePoint recovered_time() const = 0;
};

/** Serialized JS execution and binary anti-entropy over an existing durable journal. */
template <class Journal> class JournalSession : public OwnerSession {
  public:
    template <class Source>
    JournalSession(SessionGame& game, Source& source, const OwnerSessionConfig& config, bool recover_now = true)
        : m_game(game), m_journal(source, config.epoch.epoch),
          m_replica(config.epoch, config.local, game.application(), game.targets(), config.commitment, Journal::persist,
                    &m_journal),
          m_link(config.epoch, config.local, config.class_id, config.timing), m_can_forget(config.can_forget),
          m_eviction_context(config.eviction_context), m_discard_paused(config.discard_paused),
          m_committed(config.committed), m_heard(config.heard) {
        if (m_game.records_creation() && m_discard_paused)
            m_replica.bind_discard(discard, this);

        if (m_game.splits() && config.local == config.epoch.authority)
            m_replica.bind_judge(judge, this);

        m_replica.bind_room(Journal::room);

        if (recover_now)
            recover(config);
    }

    Result submit(const SessionGame::Payload& payload, TimePoint now, std::uint32_t game_time) override {
        return append(m_game.record(payload, game_time, now), now);
    }

    bool input(const std::string& event, TimePoint now, DeviceTime time) override {
        const auto payload = m_game.input(event, m_replica.view(), time, std::nullopt, m_heard);
        return payload && append(m_game.record(*payload, time.game, now), now) == Result::Applied;
    }

    /**
     * A refused scheduled event (its guard fails) is tried again once the view changes or a second of game time has
     * passed, so a stuck schedule costs one guard evaluation per second. Nothing fires while the view is being
     * rebuilt; the event fires at a later poll with the game time it was due at.
     */
    std::optional<Result> fire(TimePoint now, std::uint32_t game_time) override {
        if (!m_replica.current())
            return std::nullopt;

        std::optional<SessionGame::Payload> payload;

        // Its reads are this device's: a due event that reads nothing it heard is refused, as is a failed poll.
        try {
            payload = m_game.due(m_replica.view(), game_time, m_heard);
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }

        if (!payload)
            return std::nullopt;

        const auto revision = m_replica.publication_revision();
        if (m_refused && m_refused->revision == revision && game_time - m_refused->game_time < refire_ms)
            return std::nullopt;

        const auto result = append(m_game.record(*payload, game_time, now), now);
        if (result == Result::Applied)
            m_refused.reset();
        else
            m_refused = Refusal{.revision = m_replica.publication_revision(), .game_time = game_time};

        return result;
    }

    bool receive(std::uint32_t sender, TimePoint now, std::span<const std::uint8_t> bytes) override {
        advance(now);
        return m_link.receive(m_replica, sender, m_now, bytes);
    }

    std::optional<LinkDatagram> poll(TimePoint now, std::span<std::uint8_t> output) override {
        advance(now);
        seal_known_history();
        work();
        if (m_replica.retained_operations() >= 4)
            compact();

        return m_link.poll(m_replica, m_now, output);
    }

    void maintain(TimePoint now) override {
        advance(now);
        m_replica.refresh(execution_budget);
    }

    void stream(bool on) override {
        m_link.optimistic(on);
    }

    void hold_peers(bool on) override {
        m_replica.hold_peers(on);
    }

    void uplinked(bool on) override {
        m_link.uplinked(on);
    }

    std::uint32_t own_operations() const override {
        return m_replica.progress().received[m_replica.local_origin()];
    }

    std::optional<std::size_t> write_own(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
        return m_link.encode_operation(m_replica, {.origin = m_replica.local_origin(), .sequence = sequence}, output);
    }

    std::uint32_t peer_holds() const override {
        return m_link.peer_received(m_replica.local_origin());
    }

    std::optional<Result> deliver(TimePoint now, std::span<const std::uint8_t> bytes) override {
        advance(now);
        return m_link.deliver(m_replica, m_now, bytes);
    }

    std::uint32_t holds() const override {
        return m_replica.progress().received[m_replica.local_origin() == 0 ? 1 : 0];
    }

    std::optional<std::string> render(bool paused, DeviceTime time, const std::optional<Guest>& guest) override {
        if (!m_game.has_renderer())
            return std::nullopt;

        // Rendering never waits for a rebuild of the view; it shows the last complete one meanwhile.
        return m_game.render(m_replica.last_view(), paused, time, guest);
    }

    WriteResult checkpoint() override {
        return m_journal.checkpoint(m_replica);
    }

    const SessionReplica& replica() const override {
        return m_replica;
    }

    TimePoint recovered_time() const override {
        return m_now;
    }

  protected:
    /// A scheduled event refused at this view revision and game time.
    struct Refusal {
        std::uint32_t revision = 0;
        std::uint32_t game_time = 0;
    };

    static constexpr std::uint32_t refire_ms = 1000;

    SessionGame& m_game;
    Journal m_journal;
    SessionReplica m_replica;
    SessionLink m_link;
    TimePoint m_now = 0;
    SessionReplica::CanForget m_can_forget;
    void* m_eviction_context;
    std::function<std::optional<bool>(TimePoint, TimePoint)> m_discard_paused;
    std::optional<Refusal> m_refused;
    const Reads* m_committed;
    const Reads* m_heard;

    static bool judge(void* context, const SessionGame::State& state, const SessionReplica::OperationType& operation,
                      const ExecutionContext& execution) {
        auto& session = *static_cast<JournalSession*>(context);
        return session.m_game.judge(state, operation.payload, execution, session.m_committed);
    }

    static std::optional<bool> discard(void* context, const SessionReplica::OperationType& operation, TimePoint now) {
        auto& session = *static_cast<JournalSession*>(context);

        // The root's own operations in a device's history are made only while paused, under remoteReconciliation
        // "duringPause" (tet/docs/neighborhood-interactions.md#remote-reconciliation): a pause does not skip them.
        if (operation.id.origin == session.m_replica.local_origin() &&
            session.m_game.reconciliation() == Reconciliation::DuringPause)
            return false;

        const auto created = session.m_game.created(operation.payload);
        return created ? session.m_discard_paused(*created, now) : std::optional(false);
    }

    /**
     * Durably admit a payload whose time, if it records one, is already written. When the journal is full, retire
     * the committed prefix and retry, then rewrite the image if the log itself ran out of space and retry once more.
     * When neither can free anything the refusal costs no execution and no write.
     */
    Result append(const SessionGame::Payload& payload, TimePoint now) {
        advance(now);
        auto result = m_replica.submit(payload, m_now);

        if (result == Result::Full && compact() == WriteResult::Accepted)
            result = m_replica.submit(payload, m_now);

        if (result == Result::Full && m_journal.log_full() && checkpoint() == WriteResult::Accepted)
            result = m_replica.submit(payload, m_now);

        return result;
    }

    /// Retire the committed prefix that the root's archive backs (received from the root on a device).
    virtual WriteResult compact() {
        if (!m_can_forget)
            return WriteResult::Waiting;

        return m_journal.compact(m_replica, m_replica.progress().committed, m_can_forget, m_eviction_context);
    }

    void recover(const OwnerSessionConfig& config) {
        if (!m_link.valid() ||
            !m_game.recover(m_journal, m_replica, config.package_id, config.class_id, config.setup, config.external))
            throw std::runtime_error("owner session recovery failed");

        m_link.observe(m_link.peer());

        m_now = m_journal.last_record_time();
    }

    void seal_known_history() {
        const auto progress = m_replica.progress();
        std::uint32_t timestamp = 0;
        for (Origin origin = 0; origin < 2; ++origin) {
            if (const auto* operation = m_replica.operation({.origin = origin, .sequence = progress.received[origin]}))
                timestamp = std::max(timestamp, operation->timestamp);
        }

        const auto previous = m_replica.latest_seal(m_replica.local_origin());
        if (timestamp && (!previous || timestamp > previous->timestamp))
            m_replica.seal(timestamp, m_now);
    }

    /**
     * Commit what is ready, then continue rebuilding the view, executing at most `execution_budget` operations and
     * committing at most 8: a commit executes at most one operation, and a rebuild left over continues next poll.
     */
    void work() {
        const auto start = m_replica.executions();
        const auto spent = [&] { return static_cast<std::size_t>(m_replica.executions() - start); };

        // Authority policy still decides when a write is eligible.
        if (m_replica.local_origin() == m_replica.epoch().authority) {
            for (std::size_t i = 0; i < 8 && spent() < execution_budget; ++i) {
                auto result = m_replica.commit(m_now);
                if (result == Result::Full && m_journal.log_full() && checkpoint() == WriteResult::Accepted)
                    result = m_replica.commit(m_now);

                if (result != Result::Applied)
                    break;
            }
        }

        m_replica.refresh(execution_budget - std::min(spent(), execution_budget));
    }

    void advance(TimePoint now) {
        m_now = std::max(m_now, now);
    }
};

using DeviceSession = JournalSession<DeviceJournal>;

} // namespace bricks::tet::bayou
