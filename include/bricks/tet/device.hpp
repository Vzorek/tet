#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/tet/airtime.hpp"
#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/run_control.hpp"
#include "bricks/tet/trickle.hpp"

#include <memory>
#include <optional>
#include <string>

namespace bricks::tet {

/**
 * Durable run control and clock. Gameplay and owner histories are owned by Node.
 *
 * A command is pushed once over the network; neighbours then pass the register on under a Trickle
 * timer (RFC 6206), which goes quiet while they agree. See distribution.md, run control. Frames go out through the
 * board's `Airtime`, from two sources: `commands` and `neighbours`.
 */
class Device {
  public:
    enum class Receive { Accepted, Duplicate, Rejected };
    static constexpr std::uint8_t push_ttl = 2;
    std::string _error;

    /**
     * @param random Source of random numbers, for the timing of neighbour broadcasts.
     */
    Device(chronicler::PartitionHandle control, chronicler::PartitionHandle journal, std::uint64_t writer,
           std::size_t limit, bool is_root, std::function<std::uint64_t()> random,
           std::function<void(std::uint64_t)> authorize)
        : m_authorize_root_session(std::move(authorize)),
          m_control(chronicler::Chronicler::load_or_create(control, 1, false)), m_journal_flash(journal),
          m_writer(writer), m_limit(limit), m_is_root(is_root), m_random(random), m_trickle(std::move(random)),
          m_commands(*this), m_neighbours(*this) {
        if (m_control.size()) {
            if (stored_format(m_control) != control_format)
                throw std::runtime_error("unsupported run-control journal; clear legacy storage explicitly");

            const auto bytes = last_record(m_control);
            detail::Reader in{.bytes = bytes, .offset = 4};
            m_saved_time = in.get(8);
            m_journal_run = in.get(8);
            m_register = decode_register(in);
            // Absent in records written before the flag existed.
            m_restart_paused = in.remaining() != 0 && in.get(1) != 0;

            if (in.remaining() != 0)
                throw std::runtime_error("trailing bytes in run control");
        }

        m_restarted = commands_session();
        m_clock.passed(earliest_time(), 0);
    }

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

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
            operator_toggle(next.timeline, local_ms);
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
     * @brief A register packet or a clock announcement.
     * @param sender Original transport sender, if known. A register the root itself sent with its clock tells
     * this device the root's timeline up to that time; see `covered`.
     */
    Receive receive(std::span<const std::uint8_t> bytes, std::uint64_t now,
                    std::optional<std::uint64_t> sender = std::nullopt) {
        if (bytes.size() > m_limit || bytes.empty())
            return Receive::Rejected;

        if (bytes[0] == detail::clock_magic)
            return receive_clock(bytes, now);

        if (bytes[0] != detail::register_magic)
            return Receive::Rejected;

        return receive_register(bytes, now, sender);
    }

    /// Keeps the clock and the Trickle timer; what falls due is sent when `neighbours` is asked.
    void poll(std::uint64_t now) {
        poll_clock(now);

        if (m_register.seq == 0)
            return;

        // The latest turn decides; a frame not sent by then gives way to it.
        if (const auto turn = m_trickle.turn(now)) {
            m_register_due = *turn;
            m_announce_due = m_announce;
        }
    }

    /**
     * @brief Any frame arrived from a neighbour, so this device is not alone.
     *
     * Only a device that has heard nobody for `TrickleConfig::lonely_after_ms` says hello often. Neighbours that agree
     * stay quiet, so registers alone would leave a board beside one agreeing neighbour lonely, sending every 250 ms.
     */
    void heard(std::uint64_t local_ms) {
        m_trickle.heard(local_ms);
    }

    /// The root's latest command, pushed once by Flood (`push_ttl`); `Airtime::Priority::Command`.
    Airtime::Source& commands() {
        return m_commands;
    }

    /// The register, the root's clock announcements and those passed on, to neighbours only;
    /// `Airtime::Priority::Register`.
    Airtime::Source& neighbours() {
        return m_neighbours;
    }

    /**
     * @brief Root: send a clock announcement in every Trickle interval, even when neighbours already agree.
     *
     * Boards in a mini-root session of a pausable game commit an event only once they know the root's timeline up
     * to its time; this keeps that news coming every 2 s. Every board passes each announcement on once, unchanged,
     * unless `forward_redundancy` boards around it already did, so it also reaches boards out of the root's range.
     */
    void announce_clock(bool announce) {
        m_announce = announce;
    }

    /**
     * @brief Session clock up to which this device knows the root's timeline: the latest clock the root sent with
     * the current register, directly or in a clock announcement passed on by others. 0 when not heard since boot or
     * since this run began.
     *
     * Registers passed on by neighbours carry the neighbour's clock and may be stale, so they do not count.
     */
    std::uint64_t covered() const {
        return m_covered;
    }

    /// Clock announcements this device passed on since boot, for diagnostics and tests.
    std::size_t forwarded() const {
        return m_forwarded;
    }

    const Register& state() const {
        return m_register;
    }

    /// The highest notification number this device knows of in its run (mini games), as its packets carry it.
    std::uint32_t head() const {
        return m_head;
    }

    /// Something new to tell: a larger head, which this device's register packets carry from now on. The root sets
    /// its notification count; a board the head it learned otherwise, such as from a notices frame.
    void learn_head(std::uint32_t head, std::uint64_t local_ms) {
        if (head <= m_head)
            return;

        m_head = head;
        m_trickle.reset(local_ms);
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

    /// A board passes a clock announcement on only if it heard fewer copies than this by its turn.
    static constexpr unsigned forward_redundancy = TrickleConfig{}.redundancy;
    /// A board passes a clock announcement on at a random time this long after it first heard it.
    static constexpr std::uint64_t forward_window_ms = 500;

  private:
    /// One of the device's airtime sources.
    template <bool Commands> class Sender final : public Airtime::Source {
      public:
        explicit Sender(Device& device) : m_device(device) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            return Commands ? m_device.transmit_command(local_ms, output) : m_device.transmit_nearby(local_ms, output);
        }

      private:
        Device& m_device;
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
    std::uint32_t m_head = 0; ///< Highest notification number known in this run; not stored, learned again.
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
    std::function<std::uint64_t()> m_random;
    Trickle m_trickle;
    ClockAnnouncement m_heard_clock;           ///< Latest clock announcement of this run, time 0 if none.
    unsigned m_clock_copies = 0;               ///< Copies of it heard, the first included.
    std::optional<std::uint64_t> m_forward_ms; ///< When to pass it on, unless enough copies were heard by then.
    std::size_t m_forwarded = 0;
    bool m_restart_paused = false; ///< The register's last pause was a root restart's; stored with it.
    bool m_push_due = false;       ///< A command not pushed yet.
    bool m_register_due = false;   ///< The Trickle timer's turn came and found too few agreeing neighbours.
    bool m_announce_due = false;   ///< The root's clock announcement for this Trickle interval.
    Sender<true> m_commands;
    Sender<false> m_neighbours;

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
        operator_toggle(next.timeline, local_ms);

        command(std::move(next), local_ms);
    }

    /// An operator's start or pause. The last two boundaries are kept for a root restart's pause and the start
    /// after it, so a start right after a restart pause may use them; see tet/docs/runtime.md#paused-events.
    void operator_toggle(Timeline& timeline, std::uint64_t local_ms) {
        const bool after_restart = m_restart_paused && !timeline.running();

        if (timeline._boundaries.size() >= Timeline::operator_boundaries && !after_restart)
            throw std::runtime_error("too many pauses in one run");

        timeline.toggle(m_clock.now(local_ms));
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
        command(std::move(next), local_ms, true);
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

    /// @param restart_pause Whether this is a root restart's pause, which lets the operator's next start through.
    void command(Register next, std::uint64_t local_ms, bool restart_pause = false) {
        ++next.seq;
        adopt(std::move(next), restart_pause);
        m_trickle.reset(local_ms);
        m_push_due = true;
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

    /**
     * A clock announcement of the bound root for this run, directly from the root or passed on by others: the root's
     * timeline up to its time, if this device holds the same register. A newer one is passed on once (see `poll`);
     * copies of the one heard last count against passing it on. Trusted like every frame; see
     * tet/docs/runtime.md#paused-events.
     */
    Receive receive_clock(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        ClockAnnouncement announcement;

        try {
            announcement = decode_clock_announcement(bytes);
        } catch (const std::exception&) {
            return Receive::Rejected;
        }

        if (m_register.seq == 0 || announcement.root != m_register.root || announcement.run != m_register.run)
            return Receive::Rejected;

        if (commands_session())
            return Receive::Duplicate;

        if (announcement.seq == m_register.seq)
            m_covered = std::max(m_covered, announcement.time);

        // The root has commanded since: neighbours that know it answer this device's older register at once.
        if (announcement.seq > m_register.seq)
            m_trickle.inconsistent(local_ms);

        if (announcement.time < m_heard_clock.time)
            return Receive::Duplicate;

        if (announcement.time == m_heard_clock.time) {
            ++m_clock_copies;
            return Receive::Duplicate;
        }

        m_heard_clock = announcement;
        m_clock_copies = 1;
        m_forward_ms = local_ms + m_random() % forward_window_ms;
        return Receive::Accepted;
    }

    static std::optional<Airtime::Frame> write(const std::vector<std::uint8_t>& bytes, std::span<std::uint8_t> output,
                                               bool nearby) {
        if (bytes.size() > output.size())
            throw std::runtime_error("run-control frame exceeds the airtime frame");

        std::copy(bytes.begin(), bytes.end(), output.begin());
        return Airtime::Frame{.bytes = bytes.size(), .nearby = nearby};
    }

    std::optional<Airtime::Frame> transmit_command(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (!m_push_due)
            return std::nullopt;

        m_push_due = false;
        return write(encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms), .head = m_head}),
                     output, false);
    }

    /// The register at its turn, then the root's clock announcement, then one heard that is due to be passed on.
    std::optional<Airtime::Frame> transmit_nearby(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (m_register.seq == 0)
            return std::nullopt;

        const auto time = m_clock.stamp(local_ms);

        if (m_register_due) {
            m_register_due = false;
            return write(encode(RegisterPacket{.state = m_register, .time = time, .head = m_head}), output, true);
        }

        if (m_announce_due) {
            m_announce_due = false;

            if (m_announce && commands_session() && time != 0)
                return write(encode(ClockAnnouncement{
                                 .root = m_writer, .run = m_register.run, .seq = m_register.seq, .time = time}),
                             output, true);
        }

        return forward_clock(local_ms, output);
    }

    /// Pass the latest clock announcement on, unchanged, at its turn, unless enough boards around already did.
    std::optional<Airtime::Frame> forward_clock(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (!m_forward_ms || local_ms < *m_forward_ms)
            return std::nullopt;

        m_forward_ms.reset();

        if (m_clock_copies >= forward_redundancy)
            return std::nullopt;

        ++m_forwarded;
        return write(encode(m_heard_clock), output, true);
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

        // A larger notification head is news to pass on; a smaller one is a neighbour behind, answered at once.
        if (packet.head > m_head) {
            learn_head(packet.head, local_ms);
            return;
        }

        if (packet.head < m_head || (packet.time == 0 && m_clock._synchronized))
            m_trickle.inconsistent(local_ms);
        else
            m_trickle.consistent(local_ms);
    }

    /// The clock is stored with the register, so that neither can push the other out of the log.
    /// The record ends with one byte: whether the register's last pause was a root restart's.
    void store(const Register& state, std::uint64_t time, std::optional<bool> restart_paused = std::nullopt) {
        std::vector<std::uint8_t> bytes;
        detail::put(bytes, control_format, 4);
        detail::put(bytes, time, 8);
        detail::put(bytes, m_journal_run, 8);

        const auto encoded = encode(state);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        detail::put(bytes, restart_paused.value_or(m_restart_paused), 1);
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
    void adopt(Register next, bool restart_pause = false) {
        if (next.run == 0 || next.run > UINT32_MAX ||
            encode(RegisterPacket{.state = next, .time = m_saved_time, .head = UINT32_MAX}).size() > m_limit)
            throw std::runtime_error("run register exceeds packet or identity limit");

        store(next, m_saved_time, restart_pause);
        m_restart_paused = restart_pause;

        const bool switched = next.run != m_register.run;
        m_register = std::move(next);
        m_now = 0;

        if (m_register.root != m_writer)
            m_restarted = false;

        if (switched) {
            _error.clear();
            m_event_floor = 0;
            m_covered = 0;
            m_heard_clock = {};
            m_clock_copies = 0;
            m_head = 0;
            m_forward_ms.reset();
        }
    }
};

} // namespace bricks::tet
