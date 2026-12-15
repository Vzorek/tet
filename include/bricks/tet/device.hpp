#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/game_clock.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/schedule.hpp"
#include <functional>
#include "bricks/tet/session_control.hpp"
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
 * Durable session control and clock, kept in the device's one journal, which also holds the session's game records. Gameplay
 * is owned by Node.
 *
 * A command is pushed once over the network. Neighbours then compare short summaries of their registers under a
 * Trickle timer (RFC 6206), which goes quiet while they agree, and send the whole register only to a neighbour that is
 * behind. Summaries also carry the clock, which devices slew toward the root's. A command is a start, a pause, a new session, or a timeline event the
 * game's root pushes (`push`): all are entries of the register's timeline. The root also keeps the devices it admitted
 * (`admit`), which it never sends. See docs/sessions.md. Frames go out through the resident's `Airtime`, from two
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
           std::function<std::uint64_t()> random, std::function<void(const Register&)> authorize)
        : m_authorize_root_session(std::move(authorize)), m_journal(journal), m_writer(writer), m_limit(limit),
          m_is_root(is_root), m_random(random), m_trickle(std::move(random)), m_commands(*this),
          m_neighbours(*this) {
        const auto format = stored_format(m_journal.log());

        if (format && *format != control_format)
            throw std::runtime_error("the journal is of another Tet format than this device's (" +
                                     std::to_string(format_version) + "): erase it with wipe");

        if (const auto& control = m_journal.control()) {
            detail::Reader in{.bytes = *control, .offset = 4};
            m_saved_time = std::max(in.get(8), m_journal.clock().value_or(0));
            m_register = decode_register(in);
            m_restart_paused = in.get(1) != 0;

            if (in.get(1) != 0)
                m_relinked = in.get_string(1);

            if (in.remaining() != 0)
                throw std::runtime_error("trailing bytes in session control");

            for (const auto& increment : m_journal.take_increments())
                apply_increment(increment);

            for (const auto& admission : m_journal.take_admissions())
                m_register.admitted.push_back(decode_admission(admission));
        }

        m_journal.compact_with([this] { return control_record(m_register, m_restart_paused, m_saved_time); });

        m_restarted = commands_session();
        m_resumed = m_restarted;
        m_clock.passed(earliest_time(), 0);
    }

    BasicDevice(const BasicDevice&) = delete;
    BasicDevice& operator=(const BasicDevice&) = delete;

    /**
     * @brief Erase a device journal written in a format this firmware refuses.
     *
     * Only on an explicit organizer request. Formatting erases the journal's metadata first, so an interrupted clear
     * leaves the old journal, which still refuses to boot, or an empty one.
     * @throws std::runtime_error If session control is in the current format, whose session binding protects event
     * identities.
     */
    static void clear_legacy_storage(typename Log::Partition journal) {
        if (const auto log = Log::load(journal, 0, false);
            log && stored_format(*log) == control_format)
            throw std::runtime_error("session-control storage is current; refusing to clear it");

        Log::create(journal, 0, false);
    }

    /**
     * @brief Root: a new session, paused, in place of the loaded one. Its number is one past the root's last command,
     * or past `floor()` if that is higher.
     * @param self The root's own admission, if it plays a class of its own.
     * @return The session's number.
     */
    std::uint32_t begin_session(std::uint64_t game, std::uint16_t setup, std::uint64_t setup_hash, RootType root_type,
                                std::uint64_t local_ms, std::optional<Admission> self = std::nullopt) {
        const auto last = std::max(m_register.seq, m_floor);
        const auto number = last + 1;

        if (number > UINT32_MAX)
            throw std::runtime_error("the root has no session numbers left");

        Register next{.seq = last,
                      .session = static_cast<std::uint32_t>(number),
                      .root = m_writer,
                      .game = game,
                      .setup = setup,
                      .setup_hash = setup_hash,
                      .root_type = root_type};

        m_authorize_root_session(next);
        begin_command(local_ms);

        if (!command(std::move(next), local_ms) || (self && !admit(*self)))
            throw std::runtime_error(_error);

        // The session's clock starts with it.
        forget_clocks();
        m_resumed = false;
        m_clock = {._offset = -static_cast<std::int64_t>(local_ms), ._synchronized = true};
        return static_cast<std::uint32_t>(number);
    }

    /// Root: the highest command of another root that this device knows of, from its time as a device or heard since.
    /// Its next session is numbered above it, so that devices that know that command follow the new one.
    std::uint64_t floor() const {
        return m_floor;
    }

    void raise_floor(std::uint64_t seq) {
        m_floor = std::max(m_floor, seq);
    }

    void start(std::uint64_t now) {
        set_running(true, now);
    }

    void pause(std::uint64_t now) {
        set_running(false, now);
    }

    /**
     * @brief Root: into provisioning, from a pause, or out of it back to the pause: a timeline entry
     * (docs/sessions.md). Its begin leaves room for its end and a start after it, beside a root restart's.
     * @throws std::runtime_error If no session is loaded, it runs, or the timeline has no room.
     */
    void provision(bool on, std::uint64_t now) {
        if (m_register.seq != 0)
            require_binding();

        begin_command(now);

        if (m_register.seq == 0)
            throw std::runtime_error("no session is loaded");

        if (m_register.timeline.running(now_session()))
            throw std::runtime_error("provisioning begins only while the session is paused");

        if (m_register.timeline.provisioning() == on)
            return;

        if (on && scheduled_start())
            throw std::runtime_error("a start is scheduled: cancel it first");

        auto next = m_register;
        const auto after = Timeline::boundary_bytes + Timeline::restart_reserve;
        next.timeline.provision(on, now_session(), on ? Timeline::provisioning_bytes + after : after);

        // Not a start or pause: a restart pause before it stays the last pause.
        if (!command(std::move(next), now, m_restart_paused))
            throw std::runtime_error(_error);
    }

    /// Whether the organizer prepares the game: a kind of pause.
    bool provisioning() const {
        return m_register.timeline.provisioning();
    }

    /**
     * @brief Root: a start or a pause that takes effect at session time `at`, later than now, on every device that has
     * it by its own clock, also out of the root's reach (docs/sessions.md). It leaves the room a game event leaves.
     * @return Its index in the timeline, which `cancel` takes.
     * @throws std::runtime_error If no session is loaded, it is in provisioning, `at` has passed, or the timeline has no
     * room.
     */
    std::size_t schedule(bool start, std::uint64_t at, std::uint64_t local_ms) {
        if (start && m_register.seq != 0 && m_authorize_root_session)
            m_authorize_root_session(m_register);

        organizer_command(local_ms);
        auto next = m_register;
        next.timeline.schedule(start, now_session(), at, reserve());
        const auto index = next.timeline._entries.size() - 1;

        if (!command(std::move(next), local_ms, m_restart_paused))
            throw std::runtime_error(_error);

        return index;
    }

    /**
     * @brief Root: cancels the scheduled start or pause at index `target` of the timeline, before it takes effect; it
     * stays in the timeline, and no longer counts (docs/sessions.md). It leaves the room a game event leaves.
     * @throws std::runtime_error If no session is loaded, it is in provisioning, there is no such scheduled entry, it was
     * cancelled or took effect already, or the timeline has no room.
     */
    void cancel(std::size_t target, std::uint64_t local_ms) {
        organizer_command(local_ms);
        const auto& entries = m_register.timeline._entries;

        if (target < entries.size() && entries[target].ahead() && entries[target].effective() <= now_session())
            throw std::runtime_error("that entry took effect already");

        auto next = m_register;
        next.timeline.cancel(target, now_session(), reserve());

        // A step of the game's schedule that the organizer cancels is skipped, not prepared again.
        if (const auto step = entries.at(target).step; step != 0)
            next.timeline.done(step - 1, now_session(), reserve());

        if (!command(std::move(next), local_ms, m_restart_paused))
            throw std::runtime_error(_error);
    }

    /**
     * @brief Root: the lasting game event at index `target` of the timeline lasts `length` ms of game time from its start
     * (docs/sessions.md#lasting-events): an entry every device applies by its own clock. It leaves the room a game event
     * leaves. Which events last, and whether one has ended, `Node::end` checks.
     * @throws std::runtime_error If no session is loaded, it is in provisioning, there is no such game event, or the
     * timeline has no room.
     */
    void change_end(std::size_t target, std::uint32_t length, std::uint64_t local_ms) {
        organizer_command(local_ms);
        auto next = m_register;
        next.timeline.change_end(target, length, now_session(), reserve());

        if (!command(std::move(next), local_ms, m_restart_paused))
            throw std::runtime_error(_error);
    }

    /// The most timeline bytes a step's timeline event takes, the time difference at its widest (`fits`); 0 for a step
    /// that sends none.
    using StepBytes = std::function<std::size_t(std::size_t step)>;

    /// The game's schedule, its times resolved (`Node` resolves those of setup values); the root follows it
    /// (`follow_schedule`). docs/rules.md#schedule.
    void schedule_steps(std::vector<ScheduleStep> steps) {
        m_steps = std::move(steps);
    }

    const std::vector<ScheduleStep>& schedule_steps() const {
        return m_steps;
    }

    /**
     * @brief Root: follows the game's schedule at `local_ms` (`plan`): cancels and prepares its scheduled entries, or
     * does the step that came due; `send(step)` sends a step's timeline event, after the step is marked done, so that a
     * restart never sends it twice, and only if the `bytes(step)` it takes fit (`do_step`). Does nothing before the
     * clock is defined, after a restart until its pause, or with a full journal; a step that does not fit the timeline
     * waits.
     * @return Whether it changed the register.
     */
    bool follow_schedule(std::uint64_t local_ms, const std::function<void(std::size_t step)>& send = {},
                         const StepBytes& bytes = {},
                         const std::function<bool(std::size_t step, std::uint64_t at)>& prepare = {}) {
        m_local_ms = std::max(m_local_ms, local_ms);

        if (m_steps.empty() || !commands_session() || !m_clock._synchronized || m_restarted || m_full)
            return false;

        const auto now = now_session();
        const auto planned = plan(m_register.timeline, m_steps, now, m_register.timeline.provisioning());

        if (planned.due)
            return do_step(*planned.due, planned.due_entry, local_ms, send, bytes);

        if (planned.empty())
            return false;

        auto next = m_register;
        std::vector<SchedulePlan::Prepare> sends;

        try {
            for (const auto index : planned.cancel)
                next.timeline.cancel(index, now, reserve());

            for (const auto& item : planned.prepare) {
                if (item.send)
                    sends.push_back(item);
                else
                    next.timeline.schedule(item.start, now, item.at, reserve(), static_cast<std::uint32_t>(item.step + 1));
            }
        } catch (const std::runtime_error&) {
            // What does not fit waits; a step not prepared is done when it comes due.
        }

        bool changed = false;

        if (next.timeline != m_register.timeline) {
            if (!command(std::move(next), local_ms, m_restart_paused))
                return false;

            changed = true;
        }

        // A prepared timeline event goes through the root's play, which journals and numbers it, after the cancels;
        // one that does not fit beside its widest is done when it comes due.
        for (const auto& item : sends) {
            if (prepare && (!bytes || m_register.timeline.bytes() + bytes(item.step) + Timeline::prepared_bytes +
                                              reserve() <= Timeline::capacity))
                changed = prepare(item.step, item.at) || changed;
        }

        return changed;
    }

    /**
     * @brief Root: the next prepared step of the schedule, now: it is done at once, and its scheduled entry cancelled
     * (docs/rules.md#schedule).
     * @return The step.
     * @throws std::runtime_error If no prepared step waits, or the timeline has no room.
     */
    std::size_t expedite(std::uint64_t local_ms, const std::function<void(std::size_t step)>& send = {},
                         const StepBytes& bytes = {}) {
        organizer_command(local_ms);
        const auto now = now_session();
        const ScheduleProgress progress(m_register.timeline, m_steps.size(), now);
        std::optional<std::size_t> next;

        for (std::size_t step = 0; step < m_steps.size(); ++step) {
            const auto& pending = progress.pending[step];
            const auto& entries = m_register.timeline._entries;

            if (pending && (!next || entries[*pending].effective() < entries[*progress.pending[*next]].effective()))
                next = step;
        }

        if (!next)
            throw std::runtime_error("no prepared step of the schedule waits");

        if (!do_step(*next, progress.pending[*next], local_ms, send, bytes))
            throw std::runtime_error(_error.empty() ? "the timeline is full: too many pauses in one session" : _error);

        return *next;
    }

    /**
     * @brief Root: skips step `step` of the schedule, which is then as if done now; its scheduled entry is cancelled.
     * @throws std::runtime_error If there is no such step, it was done, or the timeline has no room.
     */
    void skip(std::size_t step, std::uint64_t local_ms) {
        organizer_command(local_ms);
        const ScheduleProgress progress(m_register.timeline, m_steps.size(), now_session());

        if (step >= m_steps.size())
            throw std::runtime_error("the schedule has no such step");

        if (progress.done[step])
            throw std::runtime_error("that step was done already");

        auto next = m_register;

        if (const auto pending = progress.pending[step])
            next.timeline.cancel(*pending, now_session(), reserve());

        next.timeline.done(step, now_session(), reserve());

        if (!command(std::move(next), local_ms, m_restart_paused))
            throw std::runtime_error(_error);
    }

    /// Whether the timeline says the session runs now, by this device's clock (`Timeline::running`); unlike `active`,
    /// whether or not a root restart or a full journal stopped input.
    bool timeline_running() const {
        return m_register.timeline.running(now_session());
    }

    /**
     * @brief Game time left at `local_ms` until a scheduled pause stops the session (`Timeline::next_stop`), or nothing
     * if none is scheduled; adapters read it as `game.left` (docs/screens.md).
     */
    std::optional<std::uint32_t> left(std::uint64_t local_ms) const {
        const auto time = std::max(m_event_floor, m_clock.now(local_ms));
        const auto stop = m_register.timeline.next_stop(time);

        if (!stop)
            return std::nullopt;

        const auto elapsed = m_register.timeline.elapsed(time);
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(*stop - std::min(*stop, elapsed), UINT32_MAX));
    }

    /**
     * @brief A register or a summary of one.
     * @param sender Original transport sender, if known.
     */
    Receive receive(std::span<const std::uint8_t> bytes, std::uint64_t now,
                    std::optional<std::uint64_t> sender = std::nullopt) {
        if (bytes.size() > m_limit || bytes.empty())
            return Receive::Rejected;

        if (bytes[0] == RegisterSummary::tag)
            return receive_summary(bytes, now);

        if (bytes[0] != detail::register_magic)
            return Receive::Rejected;

        return receive_register(bytes, now, sender);
    }


    /// Keeps the clock and the Trickle timer; what falls due is sent when `neighbours` is asked.
    void poll(std::uint64_t now) {
        poll_clock(now);

        if (m_register.seq == 0)
            return;

        // The latest turn decides; a frame not sent by then gives way to it. Turns soon after news send it whole. The
        // root also speaks when agreeing neighbours kept it quiet for long, as every clock follows its own.
        if (const auto turn = m_trickle.turn(now)) {
            m_register_due = *turn || (commands_session() && now >= m_spoke_ms + s_root_quiet_ms);
            m_whole_turn = m_news_ms && now < *m_news_ms + s_news_ms;
        }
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

    /// A neighbour came into reach: the next summary goes out soon, so that whichever of the two is behind catches up.
    void met(std::uint64_t local_ms) {
        if (m_register.seq != 0)
            m_trickle.reset(local_ms);
    }

    /// The root's latest command, flooded once (`Airtime::flood`); `Airtime::Priority::Command`.
    Airtime::Source& commands() {
        return m_commands;
    }

    /// Summaries of the register, and the register to a neighbour that is behind, to neighbours only;
    /// `Airtime::Priority::Register`.
    Airtime::Source& neighbours() {
        return m_neighbours;
    }

    /// Why the last register heard was refused, if it was of another format version: what to reflash. Empty otherwise.
    std::string foreign() const {
        return m_foreign ? FormatMismatch::describe(detail::register_name, *m_foreign, detail::register_remedy) : std::string{};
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
     * @brief Notes the class and setup row a device joined with, kept with the register and never sent
     * (docs/sessions.md): on the root, any device's, which it numbers; on another device, its own, with the owner number
     * the root answered. A device already admitted so is not admitted again, unless `again`: on the root, a device that
     * started over gets a new owner number for the same class. Each admission is a journal record of its own, so they
     * grow with the devices.
     * @return False if no session is loaded, or the journal refused it.
     */
    bool admit(Admission admission, bool again = false) {
        require_binding();

        if (m_register.seq == 0)
            return false;

        // Another device keeps a new owner number for the same class too: the root admitted it again since.
        if (const auto* known = m_register.admission(admission.id);
            !again && known && known->same(admission) && (commands_session() || known->owner == admission.owner))
            return true;

        // The root numbers its admissions; another device keeps the number the root gave it.
        if (commands_session())
            admission.owner = static_cast<std::uint32_t>(m_register.admitted.size() + 2);

        if (!m_journal.store_admission(encode(admission))) {
            refused("admission");
            return false;
        }

        m_register.admitted.push_back(admission);
        return true;
    }

    /**
     * @brief A device whose class the organizer changed starts it over: a new session of the journal, holding the same
     * register without this device's own admissions, so that its records of the old class are released and it joins
     * again (docs/sessions.md). `stored` is the class the organizer stored on it now, empty for none; the new session's
     * start record keeps it, so that a power cut before the firmware stores it too cannot replay one class as another.
     * @return False if the journal refused it; the records stay then.
     */
    bool begin_again(const std::string& stored) {
        if (m_register.seq == 0)
            return false;

        auto next = m_register;

        if (!m_is_root)
            next.admitted.clear();

        if (!m_journal.start_session(control_record(next, m_restart_paused, m_saved_time, stored))) {
            refused("session control");
            return false;
        }

        m_register = std::move(next);
        m_relinked = stored;

        // The root's admissions go on into the new journal session, each an `M` record again.
        for (const auto& admission : m_register.admitted) {
            if (!m_journal.store_admission(encode(admission))) {
                refused("admission");
                return false;
            }
        }

        m_event_floor = 0;
        return true;
    }

    /**
     * @brief The class the organizer stored on this device changed, but not the class it plays: its journal keeps it,
     * as `begin_again` does, without starting over.
     * @return False if the journal refused it.
     */
    bool relink(const std::string& stored) {
        if (m_register.seq == 0 || m_is_root || m_relinked == stored)
            return true;

        if (!m_journal.store_control(control_record(m_register, m_restart_paused, m_saved_time, stored))) {
            refused("session control");
            return false;
        }

        m_relinked = stored;
        return true;
    }

    /// The class the organizer stored on this device when its class last changed in this session, as its journal keeps
    /// it; none if it did not change in this session.
    const std::optional<std::string>& relinked() const {
        return m_relinked;
    }

    /// A game event prepared ahead: when it takes effect, and 1 + the step of the game's schedule that prepares it.
    struct Prepared {
        std::uint64_t at = 0;
        std::uint32_t step = 0;
    };

    /**
     * @brief The root pushes a game timeline event into the register: a command, numbered and spread like a pause;
     * `prepared`, it takes effect at its time by each device's own clock (docs/rules.md#schedule).
     *
     * Its record was journaled once `fits` admitted it, so the event is owed: only the timeline's capacity refuses it,
     * not the reserves, which a root restart's pause may have used since (docs/sessions.md).
     * @return False if it is not a game event, exceeds the capacity or the journal refused it; nothing changed.
     */
    bool push(std::uint8_t type, std::span<const std::uint8_t> args, std::uint64_t local_ms,
              std::optional<Prepared> prepared = std::nullopt) {
        require_binding();

        if (m_register.seq == 0 || type < 1 || type > TimelineEntry::last_game_type ||
            args.size() > TimelineEntry::max_args)
            return false;

        auto next = m_register;
        auto& timeline = next.timeline;
        const auto time = std::max(m_clock.now(local_ms), timeline.last_time());
        TimelineEntry event{.type = type, .time = time, .args = {args.begin(), args.end()}};

        // Prepared for later, unless its time has come: then it is for now.
        if (prepared && prepared->at > time && prepared->at - time <= std::numeric_limits<std::uint32_t>::max()) {
            event.at = prepared->at;
            event.step = prepared->step;
        }

        if (!timeline._entries.empty() && time - timeline.last_time() > std::numeric_limits<std::uint32_t>::max())
            return false;

        if (!timeline.fits(event, 0))
            return false;

        timeline._entries.push_back(std::move(event));
        return command(std::move(next), local_ms);
    }

    /**
     * @brief The root stored another copy of the session's setup: the register names it from now on, a command that
     * spreads like a pause, so that devices fetch it (docs/sessions.md).
     * @return False if the journal refused it; nothing changed.
     */
    bool rehash(std::uint64_t setup_hash, std::uint64_t local_ms) {
        require_binding();

        if (m_register.seq == 0 || m_register.setup_hash == setup_hash)
            return true;

        auto next = m_register;
        next.setup_hash = setup_hash;
        return command(std::move(next), local_ms);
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
            throw HardError(Error::Clock, "session clock exhausted u32");

        return static_cast<std::uint32_t>(m_event_floor);
    }

    /// The session clock at `local_ms`, as `time` would stamp it, without advancing it.
    std::uint32_t session_time(std::uint64_t local_ms) const {
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(std::max(m_event_floor, m_clock.now(local_ms)), UINT32_MAX));
    }

    /**
     * @brief Game time now: how long the session has been running, by the timeline this device knows.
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
     * Recovered records were written before this boot: a new session starts an empty session of the journal, and a session
     * is never loaded twice in one boot. So the time had passed at local time 0.
     */
    void recovered_time(std::uint32_t time) {
        m_event_floor = std::max(m_event_floor, std::uint64_t{time});
        m_clock.passed(m_event_floor, 0);
    }

    /**
     * @brief The device journal, open in the register's session: adopting a register of another session started a new
     * session of it, so a history opened on it sees only this session's records.
     */
    BasicDeviceJournal<Log>& journal() {
        return m_journal;
    }

    /// The journal refused a control or clock record: input stops until a new session starts; `_error` says why.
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
    /// The whole register goes to a neighbour that is behind within this, at random, unless another sends it first.
    static constexpr std::uint64_t s_full_spread_ms = 200;
    /// For so long after a register with a command not known yet came, Trickle turns send it whole, as neighbours
    /// likely lack it: six or seven turns. Later turns send summaries.
    static constexpr std::uint64_t s_news_ms = 10'000;
    /// The root speaks at its Trickle turn, agreeing neighbours or not, once it has been quiet this long.
    static constexpr std::uint64_t s_root_quiet_ms = 4000;
    /// A device behind asks with its own summary this often, until it has what it heard of or for `s_ask_for_ms` after
    /// it last heard of it, as an ask or its answer may be lost.
    static constexpr std::uint64_t s_ask_gap_ms = 250;
    static constexpr std::uint64_t s_ask_for_ms = 3000;
    /// A restarted root moves to a later clock it hears only so long after its boot; a device keeps a clock of its own
    /// that ran further than the root's so long, for the root to move there.
    static constexpr std::uint64_t s_move_window_ms = 60'000;
    /// A device follows the clock of a neighbour nearer the root for so long after it last heard it. Neighbours that
    /// agree keep quiet for many Trickle intervals in a crowd; the root speaks at least every 4 s or so.
    static constexpr std::uint64_t s_depth_hold_ms = 48'000;
    /// The latest of the clock samples of this long is the best: a copy only lags, by the time its frame took.
    static constexpr std::uint64_t s_filter_ms = 30'000;
    /// How fast a clock moves toward its best sample, in ms a second (`slew`).
    static constexpr std::uint64_t s_slew_ms_per_s = 100;
    /// The marker of a control record: "TC" and the format version (`format_version`).
    static constexpr std::uint32_t control_format = 0x54430000u | format_version;
    std::function<void(const Register&)> m_authorize_root_session;
    BasicDeviceJournal<Log> m_journal;
    Register m_register;
    GameClock m_clock;
    std::optional<std::int64_t> m_later; ///< The latest clock of this session that another had, minus the local one.
    std::uint64_t m_writer;
    std::size_t m_limit;
    bool m_is_root;
    bool m_restarted = false;
    bool m_resumed = false; ///< The root took up this session at boot, rather than began it.
    std::optional<std::uint64_t> m_boot_ms;
    std::optional<std::uint64_t> m_last_alive;
    std::uint64_t m_local_ms = 0; ///< The latest local time this device was polled or commanded at.
    std::vector<ScheduleStep> m_steps; ///< The game's schedule (`schedule_steps`).
    std::uint64_t m_saved_time = 0;
    std::uint64_t m_floor = 0; ///< See `floor()`.
    std::uint64_t m_next_save_ms = 0;
    std::uint64_t m_event_floor = 0;
    std::function<std::uint64_t()> m_random;
    Trickle m_trickle;
    bool m_restart_paused = false; ///< The register's last pause was a root restart's; stored with it.
    std::optional<std::string> m_relinked; ///< See `relinked`; stored with the register.
    /// The journal refused a control or clock record in this session, or the timeline a restart's pause.
    bool m_full = false;
    bool m_push_due = false;       ///< A command not pushed yet.
    bool m_register_due = false;   ///< The Trickle timer's turn came and found too few agreeing neighbours.
    std::optional<std::uint64_t> m_held_ms; ///< Since when it keeps a clock of its own that ran further than the root's.
    std::uint64_t m_spoke_ms = 0;  ///< When this device last told its neighbours of its register.
    std::optional<std::uint64_t> m_news_ms; ///< When a register came with a command not known yet.
    std::optional<std::uint16_t> m_foreign; ///< The format version of the last register heard, if not this firmware's.
    bool m_whole_turn = false;     ///< This turn sends the whole register, not a summary.
    std::optional<std::uint64_t> m_full_at; ///< When to send the whole register to a neighbour that is behind.
    std::uint64_t m_ahead_seq = 0;          ///< The newest counter a neighbour's summary had.
    std::uint64_t m_ask_until_ms = 0;       ///< Asks for it until then, unless it has it by then.
    std::uint64_t m_ask_after_ms = 0;       ///< Asks again no sooner.
    std::uint8_t m_depth = RegisterSummary::unknown_depth; ///< Of the clock this device follows.
    std::uint64_t m_depth_until_ms = 0;     ///< When it stops following it, unless it hears it again.
    std::optional<std::int64_t> m_best;     ///< The latest clock sample lately, minus the local clock.
    std::uint64_t m_best_ms = 0;            ///< When it was taken.
    std::optional<std::uint64_t> m_slewed_ms;
    Sender<true> m_commands;
    Sender<false> m_neighbours;

    /**
     * The format marker of the newest control record of any session; 0 if the journal holds records but no control record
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
            m_authorize_root_session(m_register);

        if (m_register.seq != 0)
            require_binding();

        begin_command(local_ms);

        if (m_register.seq == 0)
            throw std::runtime_error("no session is loaded");

        if (m_register.timeline.running(now_session()) == running)
            return;

        if (m_register.timeline.provisioning())
            throw std::runtime_error("leave provisioning first");

        auto next = m_register;
        organizer_toggle(next.timeline, local_ms);

        if (!command(std::move(next), local_ms))
            throw std::runtime_error(_error);
    }

    /// An organizer's start or pause. It leaves room for a root restart's pause, the start after it and one more
    /// restart's pause; a start right after a restart pause leaves room for the last of these only. See
    /// docs/sessions.md.
    void organizer_toggle(Timeline& timeline, std::uint64_t local_ms) {
        const auto now = std::max(m_clock.now(local_ms), m_event_floor);
        const bool after_restart = m_restart_paused && !timeline.running(now);
        const auto reserve = after_restart ? Timeline::boundary_bytes : Timeline::restart_reserve;
        timeline.toggle(now, reserve);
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

        slew(local_ms);
        save_clock(local_ms);
        m_local_ms = std::max(m_local_ms, local_ms);
    }

    void note_boot(std::uint64_t local_ms) {
        if (!m_boot_ms)
            m_boot_ms = local_ms;
    }

    /// If nobody knows the time, the root goes on from where it stopped, at most `s_save_period_ms` after it saved the
    /// clock last. It moves on once it hears of a later one (`move_clock`).
    void define_clock(std::uint64_t local_ms) {
        std::uint64_t earliest = 0;

        if (m_register.seq != 0) {
            if (!m_clock._synchronized)
                m_last_alive = earliest_time();

            earliest = earliest_time() + s_save_period_ms;
        }

        m_clock.define(earliest, local_ms);
    }

    /// The latest clock of this session that this device knows of: its own, which is never too late, or another's.
    std::uint64_t latest(std::uint64_t local_ms) const {
        return std::max(m_clock.now(local_ms),
                        m_later ? static_cast<std::uint64_t>(std::max<std::int64_t>(static_cast<std::int64_t>(local_ms) + *m_later, 1)) : 0);
    }

    /// The root, within `s_move_window_ms` of a boot that took up its session: if someone had a later clock, the root
    /// had resumed its own too early. Moves it there and tells everyone. A session that is going is paused in between,
    /// if those two boundaries leave the room that game events leave, so that game time does not count what was
    /// skipped. Later, the root's clock is the session's, and nobody else's moves it.
    void move_clock(std::uint64_t local_ms) {
        const auto now = m_clock.now(local_ms);
        const auto time = latest(local_ms);

        if (!m_resumed || local_ms >= *m_boot_ms + s_move_window_ms || m_restarted || !GameClock::ahead(time, now))
            return;

        auto next = m_register;

        if (next.timeline.running(now) &&
            next.timeline.bytes() + 2 * Timeline::boundary_bytes + reserve() <= Timeline::capacity) {
            next.timeline.toggle(now);
            next.timeline.toggle(time);
        }

        m_clock.set(time, local_ms);
        command(std::move(next), local_ms, m_restart_paused);
    }

    /**
     * A register or summary of this session came, with counter `seq`, the sender's clock `time` and the latest it
     * knows of; `is_new` if with a command not known yet. The whole rule is docs/sessions.md: a device has the time
     * once someone who has it has told it since the latest command. A clock of its own that ran further may be the
     * session's, if the root restarted and resumed too early: the device keeps it, and passes it on as the latest it
     * knows of, for the root to move there.
     */
    void hear_clock(std::uint64_t seq, std::uint64_t time, std::uint64_t latest_time, std::uint64_t local_ms,
                    bool is_new) {
        const auto own = m_clock.now(local_ms);
        const auto heard = std::max(time, latest_time);

        if (GameClock::ahead(heard, own) && heard > latest(local_ms))
            m_later = static_cast<std::int64_t>(heard) - static_cast<std::int64_t>(local_ms);

        // One who does not know the latest command does not know the time either.
        if (seq < m_register.seq)
            return;

        if (is_new)
            m_clock._synchronized = false;

        if (m_clock._synchronized || time == 0)
            return;

        m_clock._earliest = std::min(m_clock._earliest, time);

        // A clock of its own that ran further it keeps, unsure, so that it tells nobody it is the root's; later it
        // slews back (`slew`). It never steps back.
        if (GameClock::ahead(own, time)) {
            m_best = static_cast<std::int64_t>(time) - static_cast<std::int64_t>(local_ms);
            m_best_ms = local_ms;

            if (!m_held_ms)
                m_held_ms = local_ms;

            return;
        }

        // Samples from before are older than the clock it now has.
        m_held_ms.reset();
        m_best.reset();
        m_clock.set(time, local_ms);
    }

    /**
     * A summary of this session with the sender's clock, `depth` devices from the root's. A device follows the clock
     * of the neighbour nearest the root it heard lately, one deeper than that one; a nearer one takes over at once. A
     * copy of a clock only lags it, by however long its frame took, so the latest sample of `s_filter_ms` is the
     * best (`slew`). Following only nearer clocks keeps two devices from pulling each other ahead.
     */
    void follow(const RegisterSummary& summary, std::uint64_t local_ms) {
        if (commands_session() || !m_clock._synchronized || summary.time == 0 ||
            summary.depth >= RegisterSummary::unknown_depth - 1)
            return;

        const auto depth = static_cast<std::uint8_t>(summary.depth + 1);
        const bool lapsed = local_ms >= m_depth_until_ms;

        if (depth > m_depth && !lapsed)
            return;

        const auto sample = static_cast<std::int64_t>(summary.time) - static_cast<std::int64_t>(local_ms);

        if (depth < m_depth || lapsed || !m_best || local_ms >= m_best_ms + s_filter_ms || sample > *m_best) {
            m_best = sample;
            m_best_ms = local_ms;
        }

        m_depth = depth;
        m_depth_until_ms = local_ms + s_depth_hold_ms;
    }

    /// The depth this device's clock has from the root's, as its summaries say.
    std::uint8_t depth(std::uint64_t local_ms) const {
        if (commands_session())
            return m_clock._synchronized ? 0 : RegisterSummary::unknown_depth;

        return m_clock._synchronized && local_ms < m_depth_until_ms ? m_depth : RegisterSummary::unknown_depth;
    }

    /// Moves the clock toward the best sample of the clock it follows, at `s_slew_ms_per_s`, so that game time neither
    /// jumps nor steps back. A clock further behind than `GameClock::tolerance_ms` waits for the root's next command,
    /// which a pause brackets. One that far ahead first holds for `s_move_window_ms`, as it may be the session's, which
    /// a restarted root moves to, and goes on as the latest this device knows of; then it slews back. The root's clock
    /// is never moved so.
    void slew(std::uint64_t local_ms) {
        const auto since = std::exchange(m_slewed_ms, local_ms);

        if (commands_session() || !m_best)
            return;

        const auto error = *m_best - m_clock._offset;
        const auto tolerance = static_cast<std::int64_t>(GameClock::tolerance_ms);

        // Unsure, as its own clock ran further than the root's: once within reach of the root's, it is sure.
        if (!m_clock._synchronized) {
            if (!m_held_ms || !since || local_ms < *m_held_ms + s_move_window_ms)
                return;

            m_clock._offset += std::clamp(error, -step(*since, local_ms), step(*since, local_ms));

            if (*m_best - m_clock._offset >= -tolerance) {
                m_clock._synchronized = true;
                m_held_ms.reset();
            }

            return;
        }

        if (local_ms >= m_depth_until_ms)
            return;

        // Further ahead, it holds for a while, for a restarted root to move there; then it slews back.
        if (error >= -tolerance)
            m_held_ms.reset();
        else if (!m_held_ms)
            m_held_ms = local_ms;

        if (m_held_ms && local_ms < *m_held_ms + s_move_window_ms)
            return;

        if (error > tolerance || !since)
            return;

        m_clock._offset += std::clamp(error, -step(*since, local_ms), step(*since, local_ms));
    }

    /// How far `slew` moves the clock between two polls.
    static std::int64_t step(std::uint64_t since, std::uint64_t local_ms) {
        return static_cast<std::int64_t>((local_ms - std::min(since, local_ms)) * s_slew_ms_per_s / 1000);
    }

    /// Clocks of another session say nothing.
    void forget_clocks() {
        m_later.reset();
        m_best.reset();
        m_held_ms.reset();
        m_depth = RegisterSummary::unknown_depth;
        m_depth_until_ms = 0;
    }

    /// A game never runs on across a restart of the root. The pause takes effect at the boot or, if the
    /// clock was lost, when it was last saved. Should the journal or the timeline refuse it, input stays stopped, and
    /// `full` says so.
    void pause_after_restart(std::uint64_t local_ms) {
        if (!m_restarted || m_full)
            return;

        if (!m_register.timeline.running(m_clock.now(local_ms))) {
            m_restarted = false;
            return;
        }

        // As of the last save; or now, if a scheduled start took effect since.
        const auto now = m_clock.now(local_ms);
        const auto saved = std::max(m_last_alive.value_or(m_clock.now(*m_boot_ms)), m_register.timeline.last_time());
        auto next = m_register;

        // The schedule and the organizer leave room for it; should a timeline still have none, it is full, as a
        // journal that refuses the pause is.
        try {
            if (next.timeline.running(saved))
                next.timeline.set(false, saved);

            if (next.timeline.running(now)) {
                next = m_register;
                next.timeline.set(false, now);
            }
        } catch (const std::runtime_error&) {
            m_full = true;
            _error = "the timeline is full: a root restart's pause not stored; input stops until a new session";
            return;
        }

        if (command(std::move(next), local_ms, true))
            m_restarted = false;
    }

    void begin_command(std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        m_local_ms = std::max(m_local_ms, local_ms);
        note_boot(local_ms);
        define_clock(local_ms);
        pause_after_restart(local_ms);
    }

    /// A full journal stops input: an event could not be told apart from one made after a command it missed.
    bool running() const {
        return m_register.timeline.running(now_session()) && !m_restarted && !m_full;
    }

    /// The session clock as of the latest local time this device saw, as `time` would stamp it: what `running` judges
    /// a scheduled start or pause by.
    std::uint64_t now_session() const {
        return std::max(m_event_floor, m_clock.now(m_local_ms));
    }

    /// Whether a start is scheduled that has not taken effect yet.
    bool scheduled_start() const {
        const auto& entries = m_register.timeline._entries;
        const auto gone = m_register.timeline.cancelled();
        const auto now = now_session();

        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].type == TimelineEntry::scheduled_start && !gone[i] && entries[i].effective() > now)
                return true;
        }

        return false;
    }

    /**
     * Does step `step` of the schedule now, cancelling its scheduled entry `entry` if it has one not in effect yet: a
     * start or pause, as the organizer's, unless the session is so already; provisioning begins, from a pause into which
     * a running session goes first, or ends; and a `step_done` after it. A step's timeline event is sent after. A start
     * waits for provisioning to end. All of it, and for a `send` step `bytes(step)`, the most its timeline event takes,
     * leaves the room that game events leave, so that the event is never refused after the mark; else the step waits.
     * @return Whether it was done; false if it did not fit or the journal refused it.
     */
    bool do_step(std::size_t step, std::optional<std::size_t> entry, std::uint64_t local_ms,
                 const std::function<void(std::size_t step)>& send, const StepBytes& bytes) {
        using Action = ScheduleStep::Action;
        const auto action = m_steps.at(step).action;
        const auto now = now_session();
        auto next = m_register;
        auto& timeline = next.timeline;

        // A start waits for provisioning to end, and provisioning for a scheduled start to take effect.
        if ((action == Action::Start && timeline.provisioning()) || (action == Action::Provision && scheduled_start()))
            return false;

        bool runs = false;

        try {
            if (entry)
                timeline.cancel(*entry, now);

            runs = timeline.running(std::max(now, timeline.last_time()));

            if ((action == Action::Start && !runs) ||
                ((action == Action::Pause || action == Action::Provision) && runs))
                timeline.set(action == Action::Start, now);

            if (action == Action::Provision && !timeline.provisioning())
                timeline.provision(true, now, Timeline::provisioning_bytes + Timeline::boundary_bytes + Timeline::restart_reserve);

            if (action == Action::Provisioned && timeline.provisioning())
                timeline.provision(false, now, Timeline::boundary_bytes + Timeline::restart_reserve);

            timeline.done(step, now);
        } catch (const std::runtime_error&) {
            return false;
        }

        // Everything the step writes, and the timeline event it sends, leaves the room that game events leave; a start
        // right after a restart's pause, as the organizer's, leaves room for one more restart's pause only.
        const auto room = action == Action::Start && m_restart_paused && !runs ? Timeline::boundary_bytes : reserve();
        const auto event = action == Action::Send && bytes ? bytes(step) : 0;

        if (timeline.bytes() + room + event > Timeline::capacity)
            return false;

        const bool restart_pause = m_restart_paused && !next.timeline.running(now);

        if (!command(std::move(next), local_ms, restart_pause))
            return false;

        if (action == Action::Send && send)
            send(step);

        return true;
    }

    /// Before an organizer's scheduled start or pause, or cancel: as `set_running`, and not in provisioning.
    void organizer_command(std::uint64_t local_ms) {
        if (m_register.seq != 0)
            require_binding();

        begin_command(local_ms);

        if (m_register.seq == 0)
            throw std::runtime_error("no session is loaded");

        if (m_register.timeline.provisioning())
            throw std::runtime_error("leave provisioning first");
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
        return std::max(time, m_register.timeline.last_boundary(time));
    }

    /**
     * @param restart_pause Whether this is a root restart's pause, which lets the organizer's next start through.
     * @return False if the journal refused it; nothing changed.
     */
    bool command(Register next, std::uint64_t local_ms, bool restart_pause = false) {
        ++next.seq;

        if (!adopt(std::move(next), restart_pause))
            return false;

        m_trickle.reset(local_ms);
        m_push_due = true;
        return true;
    }

    Receive receive_register(std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                             std::optional<std::uint64_t> sender) {
        m_local_ms = std::max(m_local_ms, local_ms);
        RegisterPacket packet;

        try {
            packet = decode_register_packet(bytes);
        } catch (const FormatMismatch& mismatch) {
            m_foreign = mismatch.found();
            return Receive::Rejected;
        } catch (const std::exception&) {
            return Receive::Rejected;
        }

        m_foreign.reset();
        auto& received = packet.state;

        // A root plays no other root's session: two roots in reach are the organizer's to settle. It numbers its next
        // session above it.
        if (m_is_root && received.root != m_writer) {
            raise_floor(received.seq);
            return Receive::Rejected;
        }

        const bool same = same_session(received);
        const bool is_new = received.seq > m_register.seq;

        if (is_new) {
            const bool switched = !same;

            if (!adopt(received))
                return Receive::Rejected;

            // Another session's clock says nothing, nor does how long this device is on.
            if (switched) {
                forget_clocks();

                if (!m_is_root)
                    m_clock = {._offset = -static_cast<std::int64_t>(local_ms)};
            }

            m_trickle.reset(local_ms);
            m_news_ms = local_ms;

            if (!m_register.timeline._entries.empty())
                m_clock.passed(m_register.timeline.last_time(), local_ms);
        }

        if (m_register.seq != 0 && same_session(received))
            hear_clock(received.seq, packet.time, packet.latest, local_ms, is_new);
        else if (m_register.seq == 0 && !m_clock._synchronized)
            m_clock.set(packet.time, local_ms);

        judge(received.seq, received.session, received.root, packet.time, packet.latest, local_ms);

        // Someone else told the neighbourhood the whole register already.
        if (received.seq == m_register.seq && same_session(received))
            m_full_at.reset();

        return is_new ? Receive::Accepted : Receive::Duplicate;
    }

    Receive receive_summary(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        const auto summary = RegisterSummary::read(bytes);

        if (!summary)
            return Receive::Rejected;

        // Of another root's session, a root only learns how far its commands went; it answers one behind its own.
        if (m_is_root && summary->root != 0 && summary->root != m_writer) {
            raise_floor(summary->seq);

            if (summary->seq < m_register.seq)
                judge(summary->seq, summary->session, summary->root, summary->time, summary->latest, local_ms);

            return Receive::Duplicate;
        }

        if (same_session(summary->session, summary->root)) {
            hear_clock(summary->seq, summary->time, summary->latest, local_ms, false);

            if (summary->seq == m_register.seq)
                follow(*summary, local_ms);
        }

        judge(summary->seq, summary->session, summary->root, summary->time, summary->latest, local_ms);
        return Receive::Duplicate;
    }

    static std::optional<Airtime::Frame> write(const std::vector<std::uint8_t>& bytes, std::span<std::uint8_t> output,
                                               bool nearby) {
        if (bytes.size() > output.size())
            throw std::runtime_error("session-control frame exceeds the airtime frame");

        std::copy(bytes.begin(), bytes.end(), output.begin());
        return Airtime::Frame{.bytes = bytes.size(), .nearby = nearby};
    }

    std::vector<std::uint8_t> register_packet(std::uint64_t local_ms) const {
        return encode(RegisterPacket{.state = m_register, .time = m_clock.stamp(local_ms), .latest = latest(local_ms)});
    }

    /// The register, once.
    std::optional<Airtime::Frame> transmit_command(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (!std::exchange(m_push_due, false))
            return std::nullopt;

        return write(register_packet(local_ms), output, false);
    }

    RegisterSummary summary(std::uint64_t local_ms) const {
        return {.seq = m_register.seq,
                .session = m_register.session,
                .root = m_register.root,
                .time = m_clock.stamp(local_ms),
                .latest = latest(local_ms),
                .depth = depth(local_ms)};
    }

    /**
     * The whole register to a neighbour that is behind, once its time came, or at the first Trickle turn after news, as
     * neighbours likely lack it; else a summary at the Trickle timer's turn, or to ask a neighbour that is ahead.
     */
    std::optional<Airtime::Frame> transmit_nearby(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        const bool whole_turn = m_register_due && m_whole_turn;

        if (m_register.seq != 0 && ((m_full_at && local_ms >= *m_full_at) || whole_turn)) {
            m_full_at.reset();
            m_register_due = false;
            m_whole_turn = false;
            m_spoke_ms = local_ms;
            return write(register_packet(local_ms), output, true);
        }

        const bool asks = m_register.seq < m_ahead_seq && local_ms < m_ask_until_ms && local_ms >= m_ask_after_ms;

        if (!(m_register.seq != 0 && std::exchange(m_register_due, false)) && !asks)
            return std::nullopt;

        if (asks) {
            m_ask_after_ms = local_ms + s_ask_gap_ms;
        }

        m_spoke_ms = local_ms;
        return write(summary(local_ms).encode(), output, true);
    }

    /// Whether `other` is a register of the loaded session: its number from the same root.
    bool same_session(const Register& other) const {
        return same_session(other.session, other.root);
    }

    bool same_session(std::uint32_t session, DeviceId root) const {
        return m_register.seq != 0 && session == m_register.session && root == m_register.root;
    }

    /// Whether a neighbour with the clock `time` and `latest` would learn from this device's clock, or of a later one.
    bool tells_time(std::uint64_t time, std::uint64_t latest_time, std::uint64_t local_ms) const {
        const auto now = m_clock.now(local_ms);
        const auto lacks = m_clock._synchronized && time == 0 && !GameClock::ahead(latest_time, now);
        return lacks || (latest_time != 0 && GameClock::ahead(latest(local_ms), latest_time));
    }

    /// Tell the Trickle timer whether a neighbour agrees, so that agreeing neighbourhoods go quiet. A neighbour with an
    /// older register gets the whole register soon; one without a clock a summary at once. Of a newer register, a
    /// device that heard it whole adopted it first; one that heard only its summary says what it has, to be answered.
    void judge(std::uint64_t seq, std::uint32_t session, DeviceId root, std::uint64_t time, std::uint64_t latest_time,
               std::uint64_t local_ms) {
        if (seq < m_register.seq) {
            m_trickle.inconsistent(local_ms);

            if (!m_full_at)
                m_full_at = local_ms + m_random() % s_full_spread_ms;

            return;
        }

        if (seq > m_register.seq) {
            m_trickle.inconsistent(local_ms);
            m_ahead_seq = std::max(m_ahead_seq, seq);
            m_ask_until_ms = local_ms + s_ask_for_ms;
            return;
        }

        // Equal counters of different sessions are two roots' commands; neither wins, so neither repeats.
        if (!same_session(session, root)) {
            m_trickle.heard(local_ms);
            return;
        }

        if (tells_time(time, latest_time, local_ms))
            m_trickle.inconsistent(local_ms);
        else
            m_trickle.consistent(local_ms);
    }

    /**
     * A change of the register within its session, an `I` record's payload, if `next` only adds timeline entries to the
     * stored register: the new seq as a varint, whether its last pause was a root restart's, a varint count of the new
     * entries and the entries, as the register encodes them, the first entry's time after the stored last. Nothing if
     * `next` changes anything else, which a `K` of the whole state then stores.
     */
    std::optional<std::vector<std::uint8_t>> increment_record(const Register& next, bool restart_paused) const {
        const auto& before = m_register.timeline._entries;
        const auto& after = next.timeline._entries;

        if (!same_session(next) || next.seq < m_register.seq || after.size() < before.size() ||
            !std::equal(before.begin(), before.end(), after.begin()))
            return std::nullopt;

        std::vector<std::uint8_t> bytes;
        detail::put_varint(bytes, next.seq);
        detail::put(bytes, restart_paused, 1);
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
        detail::get_entries(in, detail::get_varint(in, 14), m_register.timeline._entries);

        if (in.remaining() != 0 || seq < m_register.seq || !m_register.timeline.valid())
            throw std::runtime_error("invalid session-control increment");

        m_register.seq = seq;
    }

    /**
     * The whole control state, an `S` or `K` record's payload: the format marker, the time saved last, the register,
     * and one byte, whether the register's last pause was a root restart's. The session of the journal is not stored:
     * the journal's session is the register's session.
     */
    std::vector<std::uint8_t> control_record(const Register& state, bool restart_paused, std::uint64_t saved_time) const {
        return control_record(state, restart_paused, saved_time, same_session(state) ? m_relinked : std::nullopt);
    }

    std::vector<std::uint8_t> control_record(const Register& state, bool restart_paused, std::uint64_t saved_time,
                                             const std::optional<std::string>& relinked) const {
        std::vector<std::uint8_t> bytes;
        detail::put(bytes, control_format, 4);
        detail::put(bytes, saved_time, 8);

        const auto encoded = encode(state);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
        detail::put(bytes, restart_paused, 1);
        detail::put(bytes, relinked.has_value(), 1);

        if (relinked)
            detail::put_string(bytes, *relinked, 1);

        return bytes;
    }

    /// The journal refused a record: the device stops input and says so until a new session starts.
    void refused(const char* what) {
        m_full = true;
        _error = std::string("device journal full: ") + what + " not stored; input stops until a new session";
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
     * session starts a new session of the journal, whose start record holds it; the previous session's records are released
     * only once that record is durable, so a crash before keeps the previous session in force with its records. Within a
     * session, a register that only adds timeline entries is stored as an `I` of the new entries, anything else as a `K` of
     * the whole state, so a session's timeline is written about once, not once per command.
     * @return False if the journal refused it; nothing changed.
     */
    bool adopt(Register next, bool restart_pause = false) {
        if (next.session == 0 || encode(RegisterPacket{.state = next, .time = m_saved_time}).size() > m_limit)
            throw std::runtime_error("session register exceeds packet or identity limit");

        const bool switched = !same_session(next);
        const auto increment = switched ? std::nullopt : increment_record(next, restart_pause);

        // Admissions are stored by `admit` alone: a new session has none yet.
        next.admitted = switched ? std::vector<Admission>{} : m_register.admitted;

        // In force while it is stored, so a copy-forward the write sets off compacts the new state, not the old.
        auto previous = std::exchange(m_register, next);
        const auto previous_restart = std::exchange(m_restart_paused, restart_pause);
        const auto restore = [&] {
            m_register = std::move(previous);
            m_restart_paused = previous_restart;
        };
        bool stored = false;

        try {
            stored = switched    ? m_journal.start_session(control_record(next, restart_pause, 0, std::nullopt))
                     : increment ? m_journal.store_increment(*increment)
                                 : m_journal.store_control(control_record(next, restart_pause, m_saved_time));
        } catch (...) {
            restore();
            throw;
        }

        if (!stored) {
            restore();
            refused("session control");
            return false;
        }

        if (m_register.root != m_writer)
            m_restarted = false;

        if (switched) {
            m_relinked.reset();
            _error.clear();
            m_full = false;
            m_event_floor = 0;
            m_saved_time = 0;
        }

        return true;
    }
};

using Device = BasicDevice<chronicler::Chronicler>;

} // namespace bricks::tet
