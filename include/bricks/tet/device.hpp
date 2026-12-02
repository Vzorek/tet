#pragma once

#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/gossip.hpp"
#include "bricks/tet/journal.hpp"
#include "bricks/tet/relay.hpp"
#include "bricks/tet/run_control.hpp"
#include "bricks/tet/runner.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Follows run control: loads, runs, pauses and switches sessions on one device.
 *
 * The root issues its commands on its own Device; restarting it pauses the game. The journal holds one run at a time.
 */
class Device {
  public:
    /**
     * @brief What this device runs in a session.
     */
    struct Loadout {
        std::uint64_t definition; ///< Game version id.
        std::string class_name;
        std::string choices; ///< JSON object.
        std::string code;
        Package::PausedEvents paused_events;
        bool is_relay = false; ///< No part in the session: store and pass on its events only. Must stay so.
    };

    using FindLoadout = std::function<std::optional<Loadout>(std::uint64_t session)>;

    static constexpr std::uint8_t push_ttl = 2; ///< Forwarding of pushes; gossip reaches the rest.

    std::function<void(const std::vector<std::uint8_t>&)> send;        ///< Broadcasts a packet; may be empty.
    std::function<void(const std::vector<std::uint8_t>&)> send_nearby; ///< Broadcasts to neighbours only; may be empty.
    std::string _error;                                                ///< Why the current session could not be loaded.

    /**
     * @brief Boot: restore the register and continue its run.
     * @param control Partition for the register and the root's clock.
     * @param journal Partition for the events of the current run.
     * @param writer Stable identity of this device.
     * @param limit Largest packet the transport can carry.
     * @param is_root Whether this device issues commands and defines the game clock.
     * @param random Source of random numbers, for jitter.
     * @param find Looks up this device's part in a session; empty if unassigned or not stored yet.
     * @param authorize_root_session Optional package/root-capability gate; throws before load or start.
     */
    Device(chronicler::PartitionHandle control, chronicler::PartitionHandle journal, std::uint64_t writer,
           std::size_t limit, bool is_root, std::function<std::uint64_t()> random, FindLoadout find,
           std::function<void(std::uint64_t)> authorize_root_session = {})
        : m_find(std::move(find)), m_authorize_root_session(std::move(authorize_root_session)),
          m_control(chronicler::Chronicler::load_or_create(control, 1, false)), m_journal_flash(journal),
          m_gossip(limit, std::move(random)), m_writer(writer), m_limit(limit), m_is_root(is_root) {
        m_gossip.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
        m_gossip.send_register = [this](std::uint64_t local_ms) {
            if (send_nearby && !m_restarted)
                send_nearby(encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms)}));
        };

        restore_register();
        m_restarted = commands_session();
        open_journal();
        load();
        m_clock.passed(earliest_time(), 0);
    }

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    /**
     * @brief Root: load a session, paused. A session that is already loaded keeps its run.
     * @param run New random id, used only if the session is not loaded yet.
     * @throws std::runtime_error If the session is bound to another root.
     */
    void load_session(std::uint64_t session, std::uint64_t run, std::uint64_t local_ms) {
        if (m_authorize_root_session)
            m_authorize_root_session(session);

        if (m_register.seq != 0 && m_register.session == session)
            require_binding();

        begin_command(local_ms);
        auto next = m_register;

        if (next.seq == 0 || next.session != session) {
            next.session = session;
            next.run = run;
            next.root = m_writer;
            next.timeline = {};
        } else if (next.timeline.running()) {
            next.timeline.toggle(m_clock.now(local_ms));
        }

        command(std::move(next), local_ms);
    }

    /**
     * @brief Root: start the loaded session. No effect if it is running.
     */
    void start(std::uint64_t local_ms) {
        set_running(true, local_ms);
    }

    /**
     * @brief Root: pause the loaded session. No effect if it is paused.
     */
    void pause(std::uint64_t local_ms) {
        set_running(false, local_ms);
    }

    /**
     * @brief Handle a hardware event.
     * @return False if the event was dropped because nothing is running.
     */
    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        if (!m_runner || !running())
            return false;

        m_runner->input(hardware_event, event_time(local_ms));
        m_gossip.changed();
        return true;
    }

    /**
     * @brief Handle a packet from another device.
     */
    Runner::Receive receive(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!bytes.empty() && bytes[0] == detail::register_magic)
            return receive_register(bytes, local_ms);

        if (!bytes.empty() && Gossip::handles(bytes[0])) {
            m_gossip.receive(bytes, local_ms, view());
            return Runner::Receive::Accepted;
        }

        return receive_event(bytes);
    }

    /**
     * @brief Gossip with neighbours. Retries loading a session that was not stored yet.
     */
    void poll(std::uint64_t local_ms) {
        if (!m_runner && !m_relay)
            load();

        poll_clock(local_ms);

        m_gossip.poll(local_ms, view());
    }

    /**
     * @brief Hardware output as of the last poll, or nothing if no session runs here.
     */
    std::optional<std::string> render() {
        if (!m_runner)
            return std::nullopt;

        return m_runner->render(!running(), m_now);
    }

    const GameClock& clock() const {
        return m_clock;
    }

    const Register& state() const {
        return m_register;
    }

    /**
     * @brief The current run's replica, or null if no session runs here.
     */
    Runner* runner() {
        return m_runner.get();
    }

    /**
     * @brief The current run's events, if this device only passes them on.
     */
    const Relay* relay() const {
        return m_relay.get();
    }

    const Journal& journal() const {
        return *m_journal;
    }

  private:
    static constexpr std::uint64_t s_reference_delay_ms = 2000;
    static constexpr std::uint64_t s_save_period_ms = 10'000;
    static constexpr std::uint64_t s_lost_time_ms = 7ULL * 24 * 3600 * 1000; ///< Longer than any unheard play.

    FindLoadout m_find;
    std::function<void(std::uint64_t)> m_authorize_root_session;
    chronicler::Chronicler m_control;
    chronicler::PartitionHandle m_journal_flash;
    std::unique_ptr<chronicler::Chronicler> m_log;
    std::unique_ptr<Journal> m_journal;
    std::unique_ptr<Runner> m_runner;
    std::unique_ptr<Relay> m_relay;
    Register m_register;
    GameClock m_clock;
    Gossip m_gossip;
    std::uint64_t m_writer;
    std::size_t m_limit;
    bool m_is_root;
    bool m_restarted = false; ///< Root: the pause owed for a restart was not issued yet.
    std::optional<std::uint64_t> m_boot_ms;
    std::optional<std::uint64_t> m_last_alive; ///< Root: latest time it can have stopped, if it lost the clock.
    std::uint64_t m_now = 0;                   ///< Never goes back, unless the timeline changes.
    std::uint64_t m_saved_time = 0;            ///< Last stored game clock.
    std::uint64_t m_next_save_ms = 0;
    std::uint64_t m_failed_run = 0;

    void restore_register() {
        if (m_control.size() == 0)
            return;

        const auto last = m_control.size() - 1;
        std::vector<std::uint8_t> bytes(m_control.entry_size(last));
        m_control.read(last, bytes);

        detail::Reader in{.bytes = bytes};
        m_saved_time = in.get(8);
        m_register = decode_register(std::span(bytes).subspan(in.offset));
    }

    /// Erasing another run here finishes a switch interrupted by a restart.
    void open_journal() {
        m_log =
            std::make_unique<chronicler::Chronicler>(chronicler::Chronicler::load_or_create(m_journal_flash, 1, false));
        m_journal = std::make_unique<Journal>(*m_log, m_journal_flash);

        for (std::size_t i = 0; i < m_journal->size(); ++i) {
            if (decode(m_journal->at(i)).run != m_register.run) {
                erase_journal();
                return;
            }
        }
    }

    void erase_journal() {
        m_runner.reset();
        m_relay.reset();
        m_journal.reset();
        m_log.reset();
        m_log = std::make_unique<chronicler::Chronicler>(chronicler::Chronicler::create(m_journal_flash, 1, false));
        m_journal = std::make_unique<Journal>(*m_log, m_journal_flash);
    }

    /// Without a journal, after a failed erase, nothing runs until a restart finishes it.
    void load() {
        if (!m_journal || m_register.seq == 0 || m_failed_run == m_register.run)
            return;

        const auto loadout = m_find(m_register.session);

        if (!loadout)
            return;

        try {
            if (loadout->is_relay) {
                m_relay = std::make_unique<Relay>(*m_log, m_register.run, loadout->definition);
                m_gossip.changed();
                return;
            }

            m_runner = std::make_unique<Runner>(*m_journal, m_register.run, loadout->definition, m_writer,
                                                loadout->code, loadout->choices, loadout->class_name, m_limit,
                                                loadout->paused_events, m_register.timeline);
        } catch (const std::exception& error) {
            m_failed_run = m_register.run;
            _error = error.what();
            return;
        }

        m_gossip.changed();
        m_runner->send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
    }

    /// Whether this device is the root that the loaded session is bound to.
    bool commands_session() const {
        return m_is_root && m_register.seq != 0 && m_register.root == m_writer;
    }

    void require_binding() const {
        if (m_is_root && !commands_session())
            throw std::runtime_error("the session is bound to another root");
    }

    void set_running(bool running, std::uint64_t local_ms) {
        if (running && m_register.seq != 0 && m_authorize_root_session)
            m_authorize_root_session(m_register.session);

        if (m_register.seq != 0)
            require_binding();

        begin_command(local_ms);

        if (m_register.seq == 0)
            throw std::runtime_error("no session is loaded");

        if (m_register.timeline.running() == running)
            return;

        auto next = m_register;
        next.timeline.toggle(m_clock.now(local_ms));

        command(std::move(next), local_ms);
    }

    /// A restarted root first asks its neighbours, so that it resumes the clock it defined before.
    void poll_clock(std::uint64_t local_ms) {
        note_boot(local_ms);

        if (commands_session() || (m_is_root && m_register.seq == 0)) {
            if (local_ms >= *m_boot_ms + s_reference_delay_ms)
                define_clock(local_ms);

            if (m_clock._synchronized)
                pause_after_restart(local_ms);
        }

        save_clock(local_ms);
        m_now = std::max(m_now, m_clock.now(local_ms));
    }

    void note_boot(std::uint64_t local_ms) {
        if (!m_boot_ms)
            m_boot_ms = local_ms;
    }

    /// If nobody knows the time any more, skip ahead of every event that may have happened meanwhile.
    void define_clock(std::uint64_t local_ms) {
        std::uint64_t earliest = 0;

        if (m_register.seq != 0) {
            if (!m_clock._synchronized)
                m_last_alive = earliest_time() + s_save_period_ms;

            earliest = earliest_time() + s_lost_time_ms;
        }

        m_clock.define(earliest, local_ms);
    }

    /// A game never runs on across a restart of the root. The pause takes effect at the boot or, if the
    /// clock was lost, when the root was last alive.
    void pause_after_restart(std::uint64_t local_ms) {
        if (!m_restarted)
            return;

        m_restarted = false;

        if (!m_register.timeline.running())
            return;

        auto next = m_register;
        next.timeline.toggle(m_last_alive.value_or(m_clock.now(*m_boot_ms)));
        command(std::move(next), local_ms);
    }

    void begin_command(std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        note_boot(local_ms);
        define_clock(local_ms);
        pause_after_restart(local_ms);
    }

    bool running() const {
        return m_register.timeline.running() && !m_restarted;
    }

    /// The latest time this device knows to have passed.
    std::uint64_t earliest_time() const {
        const auto& boundaries = m_register.timeline._boundaries;
        const auto last = std::max(boundaries.empty() ? 0 : boundaries.back(), m_saved_time);

        return m_runner ? std::max(last, m_runner->_latest_time) : last;
    }

    /// An event follows the start it obeyed, even if this clock is slightly behind the root's. Without a
    /// clock that start is all there is: the event counts, and times measured from it run early.
    std::uint64_t event_time(std::uint64_t local_ms) const {
        const auto time = m_clock.stamp(local_ms);
        return std::max(time, m_register.timeline._boundaries.back());
    }

    void command(Register next, std::uint64_t local_ms) {
        ++next.seq;
        adopt(std::move(next));

        if (send)
            send(encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms)}));
    }

    Gossip::View view() const {
        Gossip::View out{.seq = m_register.seq,
                         .run = m_register.run,
                         .has_clock = m_clock._synchronized,
                         .seen = nullptr,
                         .find = nullptr};

        if (m_runner) {
            out.seen = &m_runner->_seen;
            out.find = [this](const Envelope::Id& id) { return m_runner->find(id); };
        } else if (m_relay) {
            out.seen = &m_relay->_seen;
            out.find = [this](const Envelope::Id& id) { return m_relay->find(id); };
        }

        return out;
    }

    Runner::Receive receive_event(std::span<const std::uint8_t> bytes) {
        if (m_relay) {
            if (!m_relay->receive(bytes))
                return note_heard(bytes, Runner::Receive::Duplicate);

            return note_heard(bytes, Runner::Receive::Accepted);
        }

        return note_heard(bytes, m_runner ? m_runner->receive(bytes) : Runner::Receive::Rejected);
    }

    Runner::Receive note_heard(std::span<const std::uint8_t> bytes, Runner::Receive result) {
        if (result == Runner::Receive::Rejected)
            return result;

        if (result == Runner::Receive::Accepted)
            m_gossip.changed();

        try {
            const auto record = decode(bytes);
            m_gossip.heard({record.origin, record.sequence});
        } catch (const std::exception&) {
            return Runner::Receive::Rejected;
        }

        return result;
    }

    Runner::Receive receive_register(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        RegisterPacket packet;

        try {
            packet = decode_register_packet(bytes);
        } catch (const std::exception&) {
            return Runner::Receive::Rejected;
        }

        auto& received = packet.state;
        const bool same = received.session == m_register.session || received.run == m_register.run;

        if (m_register.seq != 0 && same && received.root != m_register.root)
            return Runner::Receive::Rejected;

        if (received.seq >= m_register.seq)
            m_gossip.heard_register(packet.time != 0);

        const bool is_new = received.seq > m_register.seq;

        if (is_new) {
            adopt(std::move(received));

            if (!m_register.timeline._boundaries.empty())
                m_clock.passed(m_register.timeline._boundaries.back(), local_ms);
        }

        // A new command brings the time along; otherwise a clock is only replaced if there is none.
        if (is_new || !m_clock._synchronized)
            m_clock.set(packet.time, local_ms);

        return is_new ? Runner::Receive::Accepted : Runner::Receive::Duplicate;
    }

    /// The clock is stored with the register, so that neither can push the other out of the log.
    void store(const Register& state, std::uint64_t time) {
        std::vector<std::uint8_t> bytes;
        detail::put(bytes, time, 8);

        const auto encoded = encode(state);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        m_control.push(bytes, true);
    }

    /// Remember the time, for a restart that loses the clock.
    void save_clock(std::uint64_t local_ms) {
        if (!running() || !m_clock._synchronized || local_ms < m_next_save_ms)
            return;

        const auto time = m_clock.now(local_ms);
        store(m_register, time);
        m_saved_time = time;
        m_next_save_ms = local_ms + s_save_period_ms;
    }

    /// Stored before it takes effect, so a restart never falls back to the previous command.
    void adopt(Register next) {
        store(next, m_saved_time);

        const bool switched = next.run != m_register.run;
        m_register = std::move(next);
        m_now = 0;
        m_gossip.changed();

        if (m_register.root != m_writer)
            m_restarted = false;

        if (switched) {
            _error.clear();
            m_failed_run = 0;
            erase_journal();
            load();
        } else if (m_runner) {
            m_runner->set_timeline(m_register.timeline);
        }
    }
};

} // namespace bricks::tet
