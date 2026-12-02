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
 * Operation window of an owner history: as many operations as one worst-case compact checkpoint holds, so the window,
 * never the checkpoint, is what fills first. See tet/docs/runtime.md#device-limits.
 */
inline constexpr std::size_t session_window =
    DeviceJournal::max_window(device_limits::fields, device_limits::targets, device_limits::seals);
static_assert(session_window >= 16, "device limits leave too small an operation window");

using SessionReplica = Replica<SessionGame::State, SessionGame::Payload, device_limits::members, session_window,
                               device_limits::targets, device_limits::seals, SessionGame::App>;

/** Root default: commit once complete watermarks prove the prefix, otherwise after 30 s. */
inline constexpr CommitPolicy default_commitment{.select = CommitPolicy::watermark_then_timeout, .timeout = 30'000};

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
};

/** One owner history. Root implementations supply archival storage; devices use Chronicler. */
class OwnerSession {
  public:
    virtual ~OwnerSession() = default;
    virtual Result submit(const SessionGame::Payload&, TimePoint) = 0;
    virtual bool input(const std::string&, TimePoint) = 0;
    virtual bool receive(std::uint32_t sender, TimePoint, std::span<const std::uint8_t>) = 0;
    virtual std::optional<LinkDatagram> poll(TimePoint, std::span<std::uint8_t>) = 0;
    virtual std::optional<std::string> render(bool paused) = 0;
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
          m_eviction_context(config.eviction_context) {
        if (recover_now)
            recover(config);
    }

    Result submit(const SessionGame::Payload& payload, TimePoint now) override {
        advance(now);
        auto result = m_replica.submit(payload, m_now);
        if (result == Result::Full && checkpoint() == WriteResult::Accepted)
            result = m_replica.submit(payload, m_now);

        return result;
    }

    bool input(const std::string& event, TimePoint now) override {
        const auto payload = m_game.input(event, m_replica.view());
        return payload && submit(*payload, now) == Result::Applied;
    }

    bool receive(std::uint32_t sender, TimePoint now, std::span<const std::uint8_t> bytes) override {
        advance(now);
        return m_link.receive(m_replica, sender, m_now, bytes);
    }

    std::optional<LinkDatagram> poll(TimePoint now, std::span<std::uint8_t> output) override {
        advance(now);
        seal_known_history();
        commit_ready();
        if (m_replica.retained_operations() >= 4 && m_can_forget)
            m_journal.compact(m_replica, m_replica.progress().committed, m_can_forget, m_eviction_context);

        return m_link.poll(m_replica, m_now, output);
    }

    std::optional<std::string> render(bool paused) override {
        if (!m_game.has_renderer())
            return std::nullopt;

        return m_game.render(m_replica.view(), paused);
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
    SessionGame& m_game;
    Journal m_journal;
    SessionReplica m_replica;
    SessionLink m_link;
    TimePoint m_now = 0;
    SessionReplica::CanForget m_can_forget;
    void* m_eviction_context;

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

    void commit_ready() {
        if (m_replica.local_origin() == m_replica.epoch().authority) {
            // Bound work per tick. Authority policy still decides when a write is eligible.
            for (std::size_t i = 0; i < 8; ++i) {
                auto result = m_replica.commit(m_now);
                if (result == Result::Full && checkpoint() == WriteResult::Accepted)
                    result = m_replica.commit(m_now);

                if (result != Result::Applied)
                    break;
            }
        }
    }

    void advance(TimePoint now) {
        m_now = std::max(m_now, now);
    }
};

using DeviceSession = JournalSession<DeviceJournal>;

} // namespace bricks::tet::bayou
