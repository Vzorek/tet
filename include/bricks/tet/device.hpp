#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/run_control.hpp"

#include <memory>
#include <optional>
#include <string>

namespace bricks::tet {

/**
 * Durable run control and clock. Gameplay and owner histories are owned by Node.
 *
 * A command is pushed once over the network; neighbours then pass the register on under a Trickle
 * timer (RFC 6206), which goes quiet while they agree. See distribution.md, run control.
 */
class Device {
  public:
    enum class Receive { Accepted, Duplicate, Rejected };
    static constexpr std::uint8_t push_ttl = 2;
    std::function<void(const std::vector<std::uint8_t>&)> send;
    std::function<void(const std::vector<std::uint8_t>&)> send_nearby;
    std::string _error;

    /**
     * @param random Source of random numbers, for the timing of neighbour broadcasts.
     */
    Device(chronicler::PartitionHandle control, chronicler::PartitionHandle journal, std::uint64_t writer,
           std::size_t limit, bool is_root, std::function<std::uint64_t()> random,
           std::function<void(std::uint64_t)> authorize)
        : m_authorize_root_session(std::move(authorize)),
          m_control(chronicler::Chronicler::load_or_create(control, 1, false)), m_journal_flash(journal),
          m_writer(writer), m_limit(limit), m_is_root(is_root), m_trickle(std::move(random)) {
        if (m_control.size()) {
            if (stored_format(m_control) != control_format)
                throw std::runtime_error("unsupported run-control journal; clear legacy storage explicitly");

            const auto bytes = last_record(m_control);
            detail::Reader in{.bytes = bytes, .offset = 4};
            m_saved_time = in.get(8);
            m_journal_run = in.get(8);
            m_register = decode_register(std::span(bytes).subspan(in.offset));
        }

        m_restarted = commands_session();
        m_clock.passed(earliest_time(), 0);
    }

    /**
     * @brief Erase the journal, then run control, written in a format this firmware refuses.
     *
     * Only on an explicit operator request. The journal goes first, so an interrupted clear still refuses to boot.
     * @throws std::runtime_error If run control is in the current format, whose run binding protects event
     * identities.
     */
    static void clear_legacy_storage(chronicler::PartitionHandle control, chronicler::PartitionHandle journal) {
        {
            const auto log = chronicler::Chronicler::load_or_create(control, 1, false);
            if (log.size() && stored_format(log) == control_format)
                throw std::runtime_error("run-control storage is current; refusing to clear it");
        }

        chronicler::Chronicler::create(journal, 1, false);
        chronicler::Chronicler::create(control, 1, false);
    }

    void load_session(std::uint64_t session, std::uint64_t run, std::uint64_t local_ms) {
        m_authorize_root_session(session);
        if (m_register.seq && m_register.session == session)
            require_binding();

        if (run == 0 || run > UINT32_MAX)
            throw std::runtime_error("run identity must be nonzero u32");

        begin_command(local_ms);
        auto next = m_register;
        if (!next.seq || next.session != session) {
            next.session = session;
            next.run = run;
            next.root = m_writer;
            next.timeline = {};
        } else if (next.timeline.running()) {
            next.timeline.toggle(m_clock.now(local_ms));
        }

        command(std::move(next), local_ms);
    }

    void start(std::uint64_t now) {
        set_running(true, now);
    }

    void pause(std::uint64_t now) {
        set_running(false, now);
    }

    /**
     * @param sender Original transport sender, if known. A register the root itself sent with its clock tells
     * this device the root's timeline up to that time; see `covered`.
     */
    Receive receive(std::span<const std::uint8_t> bytes, std::uint64_t now,
                    std::optional<std::uint64_t> sender = std::nullopt) {
        if (bytes.size() > m_limit || bytes.empty() || bytes[0] != detail::register_magic)
            return Receive::Rejected;

        return receive_register(bytes, now, sender);
    }

    void poll(std::uint64_t now) {
        poll_clock(now);

        if (m_register.seq != 0 && m_trickle.due(now, m_announce && commands_session()) && send_nearby)
            send_nearby(encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(now)}));
    }

    /**
     * @brief Root: send the register with the clock in every Trickle interval, even when neighbours already agree.
     *
     * Boards in a mini-root session of a discard game commit an event only once they heard from the root itself
     * that it was not paused then; this keeps that news coming every 2 s to boards in the root's range.
     */
    void announce_clock(bool announce) {
        m_announce = announce;
    }

    /**
     * @brief Session clock up to which this device knows the root's timeline: the latest clock the root sent with
     * the current register. 0 when not heard since boot or since this run began.
     *
     * Registers passed on by neighbours carry the neighbour's clock and may be stale, so they do not count.
     */
    std::uint64_t covered() const {
        return m_covered;
    }

    const Register& state() const {
        return m_register;
    }

    const GameClock& clock() const {
        return m_clock;
    }

    bool active() const {
        return running();
    }

    std::uint32_t time(std::uint64_t local_ms) {
        m_event_floor = std::max(m_event_floor, m_clock.now(local_ms));
        if (m_event_floor > UINT32_MAX)
            throw std::runtime_error("session clock exhausted u32");

        return static_cast<std::uint32_t>(m_event_floor);
    }

    /**
     * @brief Game time now: how long the run has been running, by the timeline this board knows.
     *
     * Measured at the time `time` would stamp, without advancing it. A pause this board has not heard of
     * is not subtracted; events record this value, so time it counted keeps counting for them.
     */
    std::uint32_t game_time(std::uint64_t local_ms) const {
        const auto time = std::max(m_event_floor, m_clock.now(local_ms));
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(m_register.timeline.elapsed(time), UINT32_MAX));
    }

    /**
     * @brief Note the latest time in a recovered history.
     *
     * Recovered records were written before this boot: a new run starts with an empty journal, and a run is
     * never loaded twice in one boot. So the time had passed at local time 0.
     */
    void recovered_time(std::uint32_t time) {
        m_event_floor = std::max(m_event_floor, std::uint64_t{time});
        m_clock.passed(m_event_floor, 0);
    }

    /** Erase on a new run before acknowledging its binding. Crash retries are safe. */
    chronicler::Chronicler& journal() {
        if (!m_log) {
            if (m_journal_run != m_register.run) {
                m_log =
                    std::make_unique<chronicler::Chronicler>(chronicler::Chronicler::create(m_journal_flash, 1, false));
                m_journal_run = m_register.run;
                store(m_register, m_saved_time);
            } else {
                m_log = std::make_unique<chronicler::Chronicler>(
                    chronicler::Chronicler::load_or_create(m_journal_flash, 1, false));
            }
        }

        return *m_log;
    }

    void release_journal() {
        m_log.reset();
    }

  private:
    /**
     * Trickle timer (RFC 6206) for passing the register on to neighbours.
     *
     * Each interval sends once at a random time in its second half, unless `redundancy` neighbours already
     * said the same. Intervals double while neighbours agree; a difference starts over at the shortest.
     * A device that has heard nobody for a while says hello often, so whoever comes by is noticed at once.
     */
    class Trickle {
      public:
        static constexpr std::uint64_t min_interval_ms = 100;
        static constexpr std::uint64_t max_interval_ms = 2000;
        static constexpr std::uint64_t lonely_interval_ms = 250;
        static constexpr std::uint64_t lonely_after_ms = 5000; ///< Longer than agreeing neighbours are silent.
        static constexpr unsigned redundancy = 2;

        explicit Trickle(std::function<std::uint64_t()> random) : m_random(std::move(random)) {}

        /// Something new to tell: the next interval is the shortest, and it is sent in it.
        void reset(std::uint64_t now) {
            if (m_interval_ms > min_interval_ms || !m_send_ms)
                restart(now, min_interval_ms);
        }

        /// A neighbour said the same.
        void consistent(std::uint64_t now) {
            heard(now);
            ++m_consistent;
        }

        /// A neighbour lacks what this device has.
        void inconsistent(std::uint64_t now) {
            heard(now);

            if (m_interval_ms > min_interval_ms)
                restart(now, min_interval_ms);
        }

        void heard(std::uint64_t now) {
            m_heard_ms = now;
        }

        /// Whether to send now. Advances the intervals. `always` sends in every interval, agreeing or not.
        bool due(std::uint64_t now, bool always = false) {
            if (!m_end_ms)
                restart(now, min_interval_ms);

            bool out = false;

            if (m_send_ms && now >= *m_send_ms) {
                m_send_ms.reset();
                out = always || m_consistent < redundancy;
            }

            if (now >= *m_end_ms)
                restart(now, std::min(2 * m_interval_ms, lonely(now) ? lonely_interval_ms : max_interval_ms));

            return out;
        }

      private:
        std::function<std::uint64_t()> m_random;
        std::uint64_t m_interval_ms = min_interval_ms;
        std::optional<std::uint64_t> m_end_ms;  ///< Empty until the first poll.
        std::optional<std::uint64_t> m_send_ms; ///< Empty once this interval's turn has passed.
        unsigned m_consistent = 0;
        std::optional<std::uint64_t> m_heard_ms;

        bool lonely(std::uint64_t now) const {
            return !m_heard_ms || now > *m_heard_ms + lonely_after_ms;
        }

        void restart(std::uint64_t now, std::uint64_t interval_ms) {
            m_interval_ms = interval_ms;
            m_end_ms = now + interval_ms;
            m_send_ms = now + interval_ms / 2 + m_random() % (interval_ms / 2);
            m_consistent = 0;
        }
    };

    static constexpr std::uint64_t s_reference_delay_ms = 2000;
    static constexpr std::uint64_t s_save_period_ms = 10'000;
    static constexpr std::uint64_t s_lost_time_ms = 7ULL * 24 * 3600 * 1000;
    std::function<void(std::uint64_t)> m_authorize_root_session;
    chronicler::Chronicler m_control;
    chronicler::PartitionHandle m_journal_flash;
    std::unique_ptr<chronicler::Chronicler> m_log;
    static constexpr std::uint32_t control_format = 0x32435942;
    std::uint64_t m_journal_run = 0;
    Register m_register;
    GameClock m_clock;
    std::uint64_t m_writer;
    std::size_t m_limit;
    bool m_is_root;
    bool m_restarted = false;
    std::optional<std::uint64_t> m_boot_ms;
    std::optional<std::uint64_t> m_last_alive;
    std::uint64_t m_now = 0;
    std::uint64_t m_saved_time = 0;
    std::uint64_t m_next_save_ms = 0;
    std::uint64_t m_event_floor = 0;
    std::uint64_t m_covered = 0;
    bool m_announce = false;
    Trickle m_trickle;

    static std::vector<std::uint8_t> last_record(const chronicler::Chronicler& log) {
        std::vector<std::uint8_t> bytes(log.entry_size(log.size() - 1));
        log.read(log.size() - 1, bytes);
        return bytes;
    }

    /// The format marker of the latest control record, or 0 if it is too short to hold one.
    static std::uint64_t stored_format(const chronicler::Chronicler& log) {
        const auto bytes = last_record(log);
        if (bytes.size() < 4)
            return 0;

        return detail::Reader{.bytes = bytes}.get(4);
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

        return std::max(last, m_event_floor);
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
        m_trickle.reset(local_ms);

        if (send)
            send(encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms)}));
    }

    Receive receive_register(std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                             std::optional<std::uint64_t> sender) {
        RegisterPacket packet;

        try {
            packet = decode_register_packet(bytes);
        } catch (const std::exception&) {
            return Receive::Rejected;
        }

        auto& received = packet.state;
        const bool same = received.session == m_register.session || received.run == m_register.run;

        if (m_register.seq != 0 && same && received.root != m_register.root)
            return Receive::Rejected;

        if (received.run == 0 || received.run > UINT32_MAX)
            return Receive::Rejected;

        const bool is_new = received.seq > m_register.seq;

        if (is_new) {
            adopt(received);
            m_trickle.reset(local_ms);

            if (!m_register.timeline._boundaries.empty())
                m_clock.passed(m_register.timeline._boundaries.back(), local_ms);
        }

        // A new command brings the time along; otherwise a clock is only replaced if there is none.
        if (is_new || !m_clock._synchronized)
            m_clock.set(packet.time, local_ms);

        if (sender == m_register.root && received == m_register)
            m_covered = std::max(m_covered, packet.time);

        judge(packet, local_ms);
        return is_new ? Receive::Accepted : Receive::Duplicate;
    }

    /// Tell the Trickle timer whether a neighbour agrees, so that agreeing neighbourhoods go quiet and a
    /// neighbour with an older register or without a clock is answered at once. A newer one is adopted first.
    void judge(const RegisterPacket& packet, std::uint64_t local_ms) {
        const auto& received = packet.state;

        if (received.seq < m_register.seq) {
            m_trickle.inconsistent(local_ms);
            return;
        }

        // Equal counters of different sessions are two roots' commands; neither wins, so neither repeats.
        if (received.session != m_register.session || received.run != m_register.run) {
            m_trickle.heard(local_ms);
            return;
        }

        if (packet.time == 0 && m_clock._synchronized)
            m_trickle.inconsistent(local_ms);
        else
            m_trickle.consistent(local_ms);
    }

    /// The clock is stored with the register, so that neither can push the other out of the log.
    void store(const Register& state, std::uint64_t time) {
        std::vector<std::uint8_t> bytes;
        detail::put(bytes, control_format, 4);
        detail::put(bytes, time, 8);
        detail::put(bytes, m_journal_run, 8);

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
        if (next.run == 0 || next.run > UINT32_MAX ||
            encode(RegisterPacket{.state = next, .time = m_saved_time}).size() > m_limit)
            throw std::runtime_error("run register exceeds packet or identity limit");

        store(next, m_saved_time);

        const bool switched = next.run != m_register.run;
        m_register = std::move(next);
        m_now = 0;

        if (m_register.root != m_writer)
            m_restarted = false;

        if (switched) {
            _error.clear();
            m_event_floor = 0;
            m_covered = 0;
        }
    }
};

} // namespace bricks::tet
