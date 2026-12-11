#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/run_control.hpp"
#include "bricks/tet/trickle.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * Durable run control and clock, kept in the device's one journal, which also holds the run's game records. Gameplay
 * and owner histories are owned by Node.
 *
 * A command is pushed once over the network; neighbours then pass the register on under a Trickle
 * timer (RFC 6206), which goes quiet while they agree. A command is a start, a pause, a new run, or a timeline event the
 * game's root pushes (`push`): all are entries of the register's timeline. The run's members (`join`) travel in their
 * own packet, pushed when they change and passed on at a Trickle turn to a neighbour that has fewer. See
 * distribution.md, run control, the timeline and joining. Frames go out through the resident's `Airtime`, from two
 * sources: `commands` and `neighbours`.
 */
template <chronicler::Journal Log>
class BasicDevice {
  public:
    enum class Receive { Accepted, Duplicate, Rejected };
    std::string _error;

    /**
     * @param random Source of random numbers, for the timing of neighbour broadcasts.
     */
    BasicDevice(typename Log::Partition journal, std::uint64_t writer, std::size_t limit, bool is_root,
           std::function<std::uint64_t()> random, std::function<void(std::uint64_t)> authorize)
        : m_authorize_root_session(std::move(authorize)), m_journal(journal), m_writer(writer), m_limit(limit),
          m_is_root(is_root), m_trickle(std::move(random)), m_commands(*this), m_neighbours(*this) {
        const auto format = stored_format(m_journal.log());

        if (format && *format != control_format)
            throw std::runtime_error("unsupported run-control journal; clear legacy storage explicitly");

        if (const auto& control = m_journal.control()) {
            detail::Reader in{.bytes = *control, .offset = 4};
            m_saved_time = std::max(in.get(8), m_journal.clock().value_or(0));
            m_register = decode_register(in);
            m_restart_paused = in.get(1) != 0;

            if (in.remaining() != 0)
                throw std::runtime_error("trailing bytes in run control");

            for (const auto& increment : m_journal.take_increments())
                apply_increment(increment);
        }

        m_journal.compact_with([this] { return control_record(m_register, m_restart_paused); });

        m_restarted = commands_session();
        m_clock.passed(earliest_time(), 0);
    }

    BasicDevice(const BasicDevice&) = delete;
    BasicDevice& operator=(const BasicDevice&) = delete;

    /**
     * @brief Erase a device journal written in a format this firmware refuses.
     *
     * Only on an explicit organizer request. Formatting erases the journal's metadata first, so an interrupted clear
     * leaves the old journal, which still refuses to boot, or an empty one.
     * @throws std::runtime_error If run control is in the current format, whose run binding protects event
     * identities.
     */
    static void clear_legacy_storage(typename Log::Partition journal) {
        if (const auto log = Log::load(journal, 0, false);
            log && stored_format(*log) == control_format)
            throw std::runtime_error("run-control storage is current; refusing to clear it");

        Log::create(journal, 0, false);
    }

    /// @param self The root's own membership, listed in the same command if it is not listed yet.
    void load_session(std::uint64_t session, std::uint64_t run, std::uint64_t local_ms,
                      std::optional<Member> self = std::nullopt) {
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
            next.members = {};
            next.timeline = {};
            m_later.reset();
        } else if (next.timeline.running()) {
            organizer_toggle(next.timeline, local_ms);
        }

        if (self && !next.member(self->id))
            next.members.push_back(*self);

        if (!command(std::move(next), local_ms))
            throw std::runtime_error(_error);
    }

    void start(std::uint64_t now) {
        set_running(true, now);
    }

    void pause(std::uint64_t now) {
        set_running(false, now);
    }

    /**
     * @brief A register or members packet.
     * @param sender Original transport sender, if known.
     */
    Receive receive(std::span<const std::uint8_t> bytes, std::uint64_t now,
                    std::optional<std::uint64_t> sender = std::nullopt) {
        if (bytes.size() > m_limit || bytes.empty())
            return Receive::Rejected;

        if (bytes[0] == MembersPacket::magic)
            return receive_members(bytes, now);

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
        if (const auto turn = m_trickle.turn(now))
            m_register_due = *turn;
    }

    /**
     * @brief Any frame arrived from a neighbour, so this device is not alone.
     *
     * Only a device that has heard nobody for `TrickleConfig::lonely_after_ms` says hello often. Neighbours that agree
     * stay quiet, so registers alone would leave a resident beside one agreeing neighbour lonely, sending every 250 ms.
     */
    void heard(std::uint64_t local_ms) {
        m_trickle.heard(local_ms);
    }

    /// The root's latest command, pushed once by Flood (`Airtime::flood`); `Airtime::Priority::Command`.
    Airtime::Source& commands() {
        return m_commands;
    }

    /// The register, to neighbours only; `Airtime::Priority::Register`.
    Airtime::Source& neighbours() {
        return m_neighbours;
    }

    const Register& state() const {
        return m_register;
    }

    /**
     * @brief Whether a game timeline event of `type` with `args` fits the timeline now, leaving room for one more
     * organizer pause and resume and a root restart's; its time difference taken at its widest, and `more` bytes
     * beside. The root asks before it journals the record that pushes it; one that does not fit is refused and the game
     * goes on.
     */
    bool fits(std::uint8_t type, std::span<const std::uint8_t> args, std::size_t more = 0) const {
        const auto bytes = Timeline::event_fixed_bytes + args.size();
        const auto& timeline = m_register.timeline;
        return type >= 1 && type <= TimelineEntry::last_game_type && args.size() <= TimelineEntry::max_args &&
               timeline.bytes() + bytes + reserve() + more <= Timeline::capacity;
    }

    /**
     * @brief The root lists a device that joined the run (tet/docs/distribution.md#joining). The members are pushed
     * again, also for a device already listed, which asks again because it missed them; the register's `seq` stays.
     * @return False if no run is loaded, the members fill their packet, or the journal refused it.
     */
    bool join(Member member, std::uint64_t local_ms) {
        require_binding();

        if (m_register.seq == 0 || (!m_register.member(member.id) && !add_member(member, local_ms)))
            return false;

        m_members_push_due = true;
        return true;
    }

    /**
     * @brief The root pushes a game timeline event into the register: a command, numbered and spread like a pause.
     *
     * Its record was journaled once `fits` admitted it, so the event is owed: only the timeline's capacity refuses it,
     * not the reserves, which a root restart's pause may have used since (tet/docs/distribution.md#the-timeline).
     * @return False if it is not a game event, exceeds the capacity or the journal refused it; nothing changed.
     */
    bool push(std::uint8_t type, std::span<const std::uint8_t> args, std::uint64_t local_ms) {
        require_binding();

        if (m_register.seq == 0 || type < 1 || type > TimelineEntry::last_game_type ||
            args.size() > TimelineEntry::max_args)
            return false;

        auto next = m_register;
        auto& timeline = next.timeline;
        const auto time = std::max(m_clock.now(local_ms), timeline.last_time());
        TimelineEntry event{.type = type, .time = time, .args = {args.begin(), args.end()}};

        if (!timeline._entries.empty() && time - timeline.last_time() > std::numeric_limits<std::uint32_t>::max())
            return false;

        if (!timeline.fits(event, 0))
            return false;

        timeline._entries.push_back(std::move(event));
        return command(std::move(next), local_ms);
    }

    const GameClock& clock() const {
        return m_clock;
    }

    /**
     * @brief Whether a root that lost the clock resumes it about where it stopped, rather than 7 days on, and moves to a
     * later one it hears of: for games that count events by when they happened (tet/docs/distribution.md#game-clock).
     */
    void resume_clock(bool on) {
        m_resumes = on;
    }

    bool active() const {
        return running();
    }

    std::uint32_t time(std::uint64_t local_ms) {
        m_event_floor = std::max(m_event_floor, m_clock.now(local_ms));
        if (m_event_floor > UINT32_MAX)
            throw HardError(Error::Clock, "session clock exhausted u32");

        return static_cast<std::uint32_t>(m_event_floor);
    }

    /// The session clock at `local_ms`, as `time` would stamp it, without advancing it.
    std::uint32_t session_time(std::uint64_t local_ms) const {
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(std::max(m_event_floor, m_clock.now(local_ms)), UINT32_MAX));
    }

    /**
     * @brief Game time now: how long the run has been running, by the timeline this device knows.
     *
     * Measured at the time `time` would stamp, without advancing it. A pause this device has not heard of
     * is not subtracted; events record this value, so time it counted keeps counting for them.
     */
    std::uint32_t game_time(std::uint64_t local_ms) const {
        const auto time = std::max(m_event_floor, m_clock.now(local_ms));
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(m_register.timeline.elapsed(time), UINT32_MAX));
    }

    /**
     * @brief Game time at `local_ms`, a moment already past, such as when a neighbor was last heard.
     *
     * Unlike `game_time`, it is not raised to the time of the latest event, so it says how long ago that moment was in
     * game time: a pause in between does not count.
     */
    std::uint32_t game_time_at(std::uint64_t local_ms) const {
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(m_register.timeline.elapsed(m_clock.now(local_ms)), UINT32_MAX));
    }

    /**
     * @brief Note the latest time in a recovered history.
     *
     * Recovered records were written before this boot: a new run starts an empty session of the journal, and a run
     * is never loaded twice in one boot. So the time had passed at local time 0.
     */
    void recovered_time(std::uint32_t time) {
        m_event_floor = std::max(m_event_floor, std::uint64_t{time});
        m_clock.passed(m_event_floor, 0);
    }

    /**
     * @brief The device journal, open in the register's run: adopting a register of another run started a new
     * session of it, so a history opened on it sees only this run's records.
     */
    BasicDeviceJournal<Log>& journal() {
        return m_journal;
    }

    /// The journal refused a control or clock record: input stops until a new run starts; `_error` says why.
    bool full() const {
        return m_full;
    }

  private:
    /// One of the device's airtime sources.
    template <bool Commands> class Sender final : public Airtime::Source {
      public:
        explicit Sender(BasicDevice& device) : m_device(device) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            return Commands ? m_device.transmit_command(local_ms, output) : m_device.transmit_nearby(local_ms, output);
        }

      private:
        BasicDevice& m_device;
    };

    static constexpr std::uint64_t s_reference_delay_ms = 2000;
    static constexpr std::uint64_t s_save_period_ms = 10'000;
    static constexpr std::uint64_t s_lost_time_ms = 7ULL * 24 * 3600 * 1000;
    static constexpr std::uint32_t control_format = 0x35435942;
    std::function<void(std::uint64_t)> m_authorize_root_session;
    BasicDeviceJournal<Log> m_journal;
    Register m_register;
    GameClock m_clock;
    std::optional<std::int64_t> m_later; ///< The latest clock of this run that another had, minus the local one.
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
    Trickle m_trickle;
    bool m_resumes = false;        ///< See `resume_clock`.
    bool m_restart_paused = false; ///< The register's last pause was a root restart's; stored with it.
    bool m_full = false;           ///< The journal refused a control or clock record in this run.
    bool m_push_due = false;       ///< A command not pushed yet.
    bool m_register_due = false;   ///< The Trickle timer's turn came and found too few agreeing neighbours.
    bool m_members_push_due = false; ///< The members changed on the root and are not pushed yet.
    bool m_members_due = false;      ///< A neighbour has fewer members; they go at the next Trickle turn.
    Sender<true> m_commands;
    Sender<false> m_neighbours;

    /**
     * The format marker of the newest control record of any run; 0 if the journal holds records but no control record
     * with a marker, as the separate control journal of older firmware does; nothing if it holds no record at all.
     */
    static std::optional<std::uint64_t> stored_format(const Log& log) {
        std::optional<std::uint64_t> format;
        log.iterate(
            [](const typename BasicDeviceJournal<Log>::Entry&, std::span<const std::uint8_t> bytes, void* raw) {
                auto& found = *static_cast<std::optional<std::uint64_t>*>(raw);
                const bool control = !bytes.empty() &&
                                     (bytes[0] == BasicDeviceJournal<Log>::start_kind || bytes[0] == BasicDeviceJournal<Log>::control_kind);
                found = control && bytes.size() >= 5 ? detail::Reader{.bytes = bytes, .offset = 1}.get(4) : 0;
                return !control;
            },
            &format, Log::IterationScope::AllSessions, BasicDeviceJournal<Log>::Order::NewestFirst);

        return format;
    }

    /// Room a game event leaves: an organizer pause and resume, and a root restart's.
    static constexpr std::size_t reserve() {
        return Timeline::restart_reserve + Timeline::organizer_reserve;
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
        organizer_toggle(next.timeline, local_ms);

        if (!command(std::move(next), local_ms))
            throw std::runtime_error(_error);
    }

    /// An organizer's start or pause. It leaves room for a root restart's pause, the start after it and one more
    /// restart's pause; a start right after a restart pause leaves room for the last of these only. See
    /// tet/docs/distribution.md#the-timeline.
    void organizer_toggle(Timeline& timeline, std::uint64_t local_ms) {
        const bool after_restart = m_restart_paused && !timeline.running();
        const auto reserve = after_restart ? Timeline::boundary_bytes : Timeline::restart_reserve;
        timeline.toggle(m_clock.now(local_ms), reserve);
    }

    /// A restarted root first asks its neighbours, so that it resumes the clock it defined before.
    void poll_clock(std::uint64_t local_ms) {
        note_boot(local_ms);

        if (commands_session() || (m_is_root && m_register.seq == 0)) {
            if (local_ms >= *m_boot_ms + s_reference_delay_ms)
                define_clock(local_ms);

            if (m_clock._synchronized) {
                pause_after_restart(local_ms);
                move_clock(local_ms);
            }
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
                m_last_alive = earliest_time() + (m_resumes ? 0 : s_save_period_ms);

            earliest = earliest_time() + (m_resumes ? s_save_period_ms : s_lost_time_ms);
        }

        m_clock.define(earliest, local_ms);
    }

    /// The latest clock of this run that this device knows of: its own, which is never too late, or another's.
    std::uint64_t latest(std::uint64_t local_ms) const {
        return std::max(m_clock.now(local_ms),
                        m_later ? static_cast<std::uint64_t>(std::max<std::int64_t>(static_cast<std::int64_t>(local_ms) + *m_later, 1)) : 0);
    }

    /// The root: if someone had a later clock, the root had resumed its own too early. Moves it there and tells
    /// everyone. A run that is going is paused in between, if those two boundaries leave the room that game events
    /// leave, so that game time does not count what was skipped.
    void move_clock(std::uint64_t local_ms) {
        const auto now = m_clock.now(local_ms);
        const auto time = latest(local_ms);

        if (m_restarted || !GameClock::ahead(time, now))
            return;

        auto next = m_register;

        if (next.timeline.running() &&
            next.timeline.bytes() + 2 * Timeline::boundary_bytes + reserve() <= Timeline::capacity) {
            next.timeline.toggle(now);
            next.timeline.toggle(time);
        }

        m_clock.set(time, local_ms);
        command(std::move(next), local_ms, m_restart_paused);
    }

    /**
     * A register of this run came; `is_new` if with a command not known yet. The whole rule is
     * tet/docs/distribution.md#game-clock: a device has the time once someone who has it has told it since the latest
     * command. A clock later than its own it only passes on, for the root to move there; that also one without a part does.
     */
    void hear_clock(const RegisterPacket& packet, std::uint64_t local_ms, bool is_new) {
        if (!m_resumes) {
            if (packet.time != 0 && (is_new || !m_clock._synchronized))
                m_clock.set(packet.time, local_ms);

            if (GameClock::ahead(packet.latest, m_clock.now(local_ms)) && packet.latest > latest(local_ms))
                m_later = static_cast<std::int64_t>(packet.latest) - static_cast<std::int64_t>(local_ms);

            return;
        }

        const auto own = m_clock.now(local_ms);
        const auto heard = std::max(packet.time, packet.latest);

        if (GameClock::ahead(heard, own) && heard > latest(local_ms))
            m_later = static_cast<std::int64_t>(heard) - static_cast<std::int64_t>(local_ms);

        // One who does not know the latest command does not know the time either.
        if (packet.state.seq < m_register.seq)
            return;

        if (is_new)
            m_clock._synchronized = false;

        if (!m_clock._synchronized && packet.time != 0 && !GameClock::ahead(own, packet.time)) {
            // What it knew to have passed is not believed if it is too far ahead.
            m_clock._earliest = std::min(m_clock._earliest, packet.time);
            m_clock.set(packet.time, local_ms);
        }
    }

    /// A game never runs on across a restart of the root. The pause takes effect at the boot or, if the
    /// clock was lost, when the root was last alive. Should the journal refuse it, input stays stopped.
    void pause_after_restart(std::uint64_t local_ms) {
        if (!m_restarted || m_full)
            return;

        if (!m_register.timeline.running()) {
            m_restarted = false;
            return;
        }

        auto next = m_register;
        next.timeline.toggle(m_last_alive.value_or(m_clock.now(*m_boot_ms)));

        if (command(std::move(next), local_ms, true))
            m_restarted = false;
    }

    void begin_command(std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        note_boot(local_ms);
        define_clock(local_ms);
        pause_after_restart(local_ms);
    }

    /// A full journal stops input: an event could not be told apart from one made after a command it missed.
    bool running() const {
        return m_register.timeline.running() && !m_restarted && !m_full;
    }

    /// The latest time this device knows to have passed.
    std::uint64_t earliest_time() const {
        const auto last = std::max(m_register.timeline.last_time(), m_saved_time);

        return std::max(last, m_event_floor);
    }

    /// An event follows the start it obeyed, even if this clock is slightly behind the root's. Without a
    /// clock that start is all there is: the event counts, and times measured from it run early.
    std::uint64_t event_time(std::uint64_t local_ms) const {
        const auto time = m_clock.stamp(local_ms);
        return std::max(time, m_register.timeline.last_boundary());
    }

    /**
     * @param restart_pause Whether this is a root restart's pause, which lets the organizer's next start through.
     * @return False if the journal refused it; nothing changed.
     */
    bool command(Register next, std::uint64_t local_ms, bool restart_pause = false) {
        ++next.seq;
        const bool members = next.members != m_register.members;

        if (!adopt(std::move(next), restart_pause))
            return false;

        m_trickle.reset(local_ms);
        m_push_due = true;
        m_members_push_due = m_members_push_due || members;
        return true;
    }

    /// One more member in this run.
    bool add_member(Member member, std::uint64_t local_ms) {
        if (m_register.members.size() >= MembersPacket::max_members)
            return false;

        auto next = m_register;
        next.members.push_back(member);
        return extend(std::move(next), local_ms);
    }

    /// More members in this run, at the same `seq`; spread like a new register.
    bool extend(Register next, std::uint64_t local_ms) {
        if (!adopt(std::move(next), m_restart_paused))
            return false;

        m_trickle.reset(local_ms);
        return true;
    }

    /// A neighbour's members of this run: adopted if they extend this device's, answered at the next turn if fewer.
    Receive receive_members(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        const auto packet = decode_members_packet(bytes);

        if (!packet || m_register.seq == 0 || packet->run != m_register.run)
            return Receive::Rejected;

        const auto& known = m_register.members;
        const auto& received = packet->members;
        const auto shared = std::min(known.size(), received.size());

        if (!std::equal(known.begin(), known.begin() + shared, received.begin()))
            return Receive::Rejected;

        if (received.size() <= known.size()) {
            m_members_due = m_members_due || received.size() < known.size();
            return Receive::Duplicate;
        }

        auto next = m_register;
        next.members = received;
        return extend(std::move(next), local_ms) ? Receive::Accepted : Receive::Rejected;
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
            // The members come in their own packet; those of this run are kept.
            if (received.run == m_register.run)
                received.members = m_register.members;

            const bool switched = received.run != m_register.run;

            if (!adopt(received))
                return Receive::Rejected;

            // Another run's clock says nothing, nor does how long this device is on.
            if (switched) {
                m_later.reset();

                if (!m_is_root)
                    m_clock = {._offset = -static_cast<std::int64_t>(local_ms)};
            }

            m_trickle.reset(local_ms);

            if (!m_register.timeline._entries.empty())
                m_clock.passed(m_register.timeline.last_time(), local_ms);
        }

        if (m_register.seq != 0 && received.run == m_register.run)
            hear_clock(packet, local_ms, is_new);
        else if (m_register.seq == 0 && !m_clock._synchronized)
            m_clock.set(packet.time, local_ms);

        judge(packet, local_ms);
        return is_new ? Receive::Accepted : Receive::Duplicate;
    }

    static std::optional<Airtime::Frame> write(const std::vector<std::uint8_t>& bytes, std::span<std::uint8_t> output,
                                               bool nearby) {
        if (bytes.size() > output.size())
            throw std::runtime_error("run-control frame exceeds the airtime frame");

        std::copy(bytes.begin(), bytes.end(), output.begin());
        return Airtime::Frame{.bytes = bytes.size(), .nearby = nearby};
    }

    std::vector<std::uint8_t> register_packet(std::uint64_t local_ms) const {
        return encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms), .latest = m_resumes || m_later ? latest(local_ms) : 0});
    }

    std::vector<std::uint8_t> members_packet() const {
        return encode(MembersPacket{.run = static_cast<std::uint32_t>(m_register.run), .members = m_register.members});
    }

    /// The register, then the members if they changed.
    std::optional<Airtime::Frame> transmit_command(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (m_push_due) {
            m_push_due = false;
            return write(register_packet(local_ms), output, false);
        }

        if (!m_members_push_due)
            return std::nullopt;

        m_members_push_due = false;
        return write(members_packet(), output, false);
    }

    /// At its turn the register, after the members if a neighbour has fewer.
    std::optional<Airtime::Frame> transmit_nearby(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (m_register.seq == 0 || !m_register_due)
            return std::nullopt;

        if (std::exchange(m_members_due, false))
            return write(members_packet(), output, true);

        m_register_due = false;
        return write(register_packet(local_ms), output, true);
    }

    /// Whether a neighbour with the register `packet` would learn from this device's clock, or of a later one.
    bool tells_time(const RegisterPacket& packet, std::uint64_t local_ms) const {
        const auto now = m_clock.now(local_ms);
        const auto lacks = m_clock._synchronized && packet.time == 0 && !(m_resumes && GameClock::ahead(packet.latest, now));
        return lacks || (m_resumes && packet.latest != 0 && GameClock::ahead(latest(local_ms), packet.latest));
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

        // A neighbour with fewer members gets them at the next turn; one with more sends them on hearing this.
        if (packet.members != m_register.members.size()) {
            m_members_due = m_members_due || packet.members < m_register.members.size();
            m_trickle.inconsistent(local_ms);
        } else if (tells_time(packet, local_ms))
            m_trickle.inconsistent(local_ms);
        else
            m_trickle.consistent(local_ms);
    }

    /**
     * A change of the register within its run, an `I` record's payload, if `next` only adds members and timeline
     * entries to the stored register: the new seq as a varint, whether its last pause was a root restart's, a varint
     * count of the new members and the members, a varint count of the new entries and the entries, as the register
     * encodes them, the first entry's time after the stored last. Nothing if `next` changes anything else, which a `K`
     * of the whole state then stores.
     */
    std::optional<std::vector<std::uint8_t>> increment_record(const Register& next, bool restart_paused) const {
        const auto& before = m_register.timeline._entries;
        const auto& after = next.timeline._entries;
        const auto& members = m_register.members;

        if (next.session != m_register.session || next.root != m_register.root || next.seq < m_register.seq ||
            after.size() < before.size() || !std::equal(before.begin(), before.end(), after.begin()) ||
            next.members.size() < members.size() || !std::equal(members.begin(), members.end(), next.members.begin()))
            return std::nullopt;

        std::vector<std::uint8_t> bytes;
        detail::put_varint(bytes, next.seq);
        detail::put(bytes, restart_paused, 1);
        detail::put_varint(bytes, next.members.size() - members.size());
        detail::put_members(bytes, std::span(next.members).subspan(members.size()));
        detail::put_varint(bytes, after.size() - before.size());
        detail::put_entries(bytes, std::span(after).subspan(before.size()),
                            before.empty() ? std::nullopt : std::optional(before.back().time));
        return bytes;
    }

    /// Boot: applies an `I` record to the register its `S` or `K` and the `I` records before it built.
    void apply_increment(std::span<const std::uint8_t> bytes) {
        detail::Reader in{.bytes = bytes};
        const auto seq = detail::get_varint(in, 64);
        m_restart_paused = in.get(1) != 0;
        detail::get_members(in, detail::get_varint(in, 14), m_register.members);
        detail::get_entries(in, detail::get_varint(in, 14), m_register.timeline._entries);

        if (in.remaining() != 0 || seq < m_register.seq || !m_register.timeline.valid() ||
            m_register.members.size() > MembersPacket::max_members)
            throw std::runtime_error("invalid run-control increment");

        m_register.seq = seq;
    }

    /**
     * The whole control state, an `S` or `K` record's payload: the format marker, the time saved last, the register,
     * and one byte, whether the register's last pause was a root restart's. The run of the journal is not stored:
     * the journal's session is the register's run.
     */
    std::vector<std::uint8_t> control_record(const Register& state, bool restart_paused) const {
        std::vector<std::uint8_t> bytes;
        detail::put(bytes, control_format, 4);
        detail::put(bytes, m_saved_time, 8);

        const auto encoded = encode(state);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        detail::put(bytes, restart_paused, 1);
        return bytes;
    }

    /// The journal refused a record: the device stops input and says so until a new run starts.
    void refused(const char* what) {
        m_full = true;
        _error = std::string("device journal full: ") + what + " not stored; input stops until a new run";
    }

    /// Remember the time, for a restart that loses the clock: a small clock record every `s_save_period_ms`.
    void save_clock(std::uint64_t local_ms) {
        if (!running() || !m_clock._synchronized || local_ms < m_next_save_ms)
            return;

        const auto time = m_clock.now(local_ms);
        m_next_save_ms = local_ms + s_save_period_ms;

        if (!m_journal.store_clock(time)) {
            refused("clock");
            return;
        }

        m_saved_time = time;
    }

    /**
     * Stored before it takes effect, so a restart never falls back to the previous command. A register of another
     * run starts a new session of the journal, whose start record holds it; the previous run's records are released
     * only once that record is durable, so a crash before keeps the previous run in force with its records. Within a
     * run, a register that only adds timeline entries is stored as an `I` of the new entries, anything else as a `K` of
     * the whole state, so a run's timeline is written about once, not once per command.
     * @return False if the journal refused it; nothing changed.
     */
    bool adopt(Register next, bool restart_pause = false) {
        if (next.run == 0 || next.run > UINT32_MAX || next.members.size() > MembersPacket::max_members ||
            encode(RegisterPacket{.state = next, .time = m_saved_time}).size() > m_limit)
            throw std::runtime_error("run register exceeds packet or identity limit");

        const bool switched = next.run != m_register.run;
        const auto increment = switched ? std::nullopt : increment_record(next, restart_pause);

        // In force while it is stored, so a copy-forward the write sets off compacts the new state, not the old.
        auto previous = std::exchange(m_register, next);
        const auto previous_restart = std::exchange(m_restart_paused, restart_pause);
        const auto restore = [&] {
            m_register = std::move(previous);
            m_restart_paused = previous_restart;
        };
        bool stored = false;

        try {
            stored = switched    ? m_journal.start_run(control_record(next, restart_pause))
                     : increment ? m_journal.store_increment(*increment)
                                 : m_journal.store_control(control_record(next, restart_pause));
        } catch (...) {
            restore();
            throw;
        }

        if (!stored) {
            restore();
            refused("run control");
            return false;
        }

        m_now = 0;

        if (m_register.root != m_writer)
            m_restarted = false;

        if (switched) {
            _error.clear();
            m_full = false;
            m_event_floor = 0;
        }

        return true;
    }
};

using Device = BasicDevice<chronicler::Chronicler>;

} // namespace bricks::tet
