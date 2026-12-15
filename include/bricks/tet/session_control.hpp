#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/tet/format.hpp"
#include "bricks/tet/root_type.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet {

namespace detail {

/// Bytes of `value` as a varint.
constexpr std::size_t varint_size(std::uint64_t value) {
    std::size_t out = 1;

    for (; value >= 128; value >>= 7)
        ++out;

    return out;
}

inline void put_varint(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (; value >= 128; value >>= 7)
        out.push_back(static_cast<std::uint8_t>((value & 127u) | 128u));

    out.push_back(static_cast<std::uint8_t>(value));
}

/// A canonical varint of at most `max_bits`.
inline std::uint64_t get_varint(Reader& in, unsigned max_bits) {
    std::uint64_t out = 0;

    for (unsigned shift = 0;; shift += 7) {
        const auto byte = in.get(1);

        if (shift >= max_bits || (shift > 0 && byte == 0) || (shift + 7 > max_bits && (byte & 127u) >> (max_bits - shift)))
            throw std::runtime_error("invalid varint");

        out |= (byte & 127u) << shift;

        if (byte < 128)
            return out;
    }
}

} // namespace detail

/// Bytes of a register packet before its entry count: the magic, format version, seq, session, root, game, setup and
/// root type.
inline constexpr std::size_t register_header_bytes = 1 + 2 + 8 + 4 + device_id_bytes + 8 + 2 + 8 + 1;

/**
 * @brief One entry of a session's timeline: a start or a pause, for now or scheduled for later, the cancel of a
 * scheduled one, the begin or end of provisioning, an event the game's root pushed, with its arguments, for now or
 * prepared for later, or the change of a lasting event's end.
 *
 * `time` is the session time the root pushed it at. A scheduled start or pause, and a prepared game event, take effect
 * at `at`, later than `time`; any other entry at `time`. Only game events carry arguments, and only a cancel and an end
 * change a `target`. See docs/sessions.md.
 */
struct TimelineEntry {
    static constexpr std::uint8_t start = 0xfe; ///< The session runs from here: its first start, or a resume.
    static constexpr std::uint8_t pause = 0xff;
    /// Provisioning begins, in a pause: a kind of pause in which no rules run and values are set freely.
    static constexpr std::uint8_t provision = 0xfd;
    /// Provisioning ends, back to the pause.
    static constexpr std::uint8_t provisioned = 0xfc;
    /// An earlier scheduled start or pause, the entry at index `target`, no longer counts.
    static constexpr std::uint8_t cancel = 0xfb;
    /// A start that takes effect at `at`, by each device's own clock.
    static constexpr std::uint8_t scheduled_start = 0xfa;
    /// A pause that takes effect at `at`, by each device's own clock.
    static constexpr std::uint8_t scheduled_pause = 0xf9;
    /// Step `target` of the game's schedule was done, or skipped, at `time` (docs/rules.md#schedule); only the root
    /// reads it.
    static constexpr std::uint8_t step_done = 0xf8;
    /// The lasting game event at index `target` ends `length` ms of game time after it started: earlier than it would,
    /// later, or at its start (docs/sessions.md#lasting-events). The latest change of an event counts.
    static constexpr std::uint8_t end = 0xf7;
    /// On the wire only: a game event prepared ahead, which takes effect at `at` by each device's own clock; in memory a
    /// game event whose `at` is not 0 (docs/rules.md#schedule).
    static constexpr std::uint8_t prepared_event = 0xf6;
    /// Game types are 1 to this; the build numbers them by name from 1.
    static constexpr std::uint8_t last_game_type = 0xf5;
    /// Argument bytes of one game event: one byte counts them, a transport length.
    static constexpr std::size_t max_args = 255;

    std::uint8_t type = 0;
    std::uint64_t time = 0;
    /// A scheduled start's or pause's, or a prepared game event's, session time; 0 for any other entry.
    std::uint64_t at = 0;
    /// A cancel's: the index of the entry it cancels; a `step_done`'s: the step; an `end`'s: the index of the lasting
    /// event it ends.
    std::uint32_t target = 0;
    /// A scheduled start's or pause's, or a prepared game event's: 0 if the organizer scheduled it, else 1 + the step of
    /// the game's schedule that prepared it.
    std::uint32_t step = 0;
    /// An `end`'s: the event's new length, in ms of game time from its start.
    std::uint32_t length = 0;
    /// A game event's data at the widths its package declares, which a device decodes with the package and a relay
    /// passes on without it: docs/storage.md.
    std::vector<std::uint8_t> args{};

    bool starts() const {
        return type == start || type == scheduled_start;
    }

    bool pauses() const {
        return type == pause || type == scheduled_pause;
    }

    /// Whether a start or a pause, for now or scheduled, which decide when the session was running.
    bool boundary() const {
        return starts() || pauses();
    }

    /// Whether a start or pause scheduled for `at`.
    bool scheduled() const {
        return type == scheduled_start || type == scheduled_pause;
    }

    /// Whether a game event prepared ahead, which takes effect at `at`.
    bool prepared() const {
        return game() && at != 0;
    }

    /// Whether it takes effect at `at`, later than it was pushed: a scheduled start or pause, or a prepared game event.
    bool ahead() const {
        return scheduled() || prepared();
    }

    /// When it takes effect: `at` if scheduled or prepared, else `time`.
    std::uint64_t effective() const {
        return ahead() ? at : time;
    }

    /// Whether the begin or end of provisioning.
    bool provisioning() const {
        return type == provision || type == provisioned;
    }

    /// Whether an event of the game, which carries arguments.
    bool game() const {
        return type >= 1 && type <= last_game_type;
    }

    /// Encoded bytes after an entry at `previous`, or as the first entry when there is none.
    std::size_t bytes(std::optional<std::uint64_t> previous) const {
        std::size_t out = 1 + detail::varint_size(previous ? time - *previous : time);

        if (ahead())
            out += detail::varint_size(at - time) + detail::varint_size(step);

        if (type == cancel || type == step_done || type == end)
            out += detail::varint_size(target);

        if (type == end)
            out += detail::varint_size(length);

        // A prepared game event's wire type, then its own.
        if (prepared())
            out += 1;

        if (!game())
            return out;

        return out + 1 + args.size();
    }

    bool operator==(const TimelineEntry&) const = default;
};

/**
 * @brief The list of what the root pushed in one session: its starts and pauses, for now or scheduled for later, the
 * cancels of scheduled ones, the begins and ends of provisioning, and the game's own events.
 *
 * Entries are kept in the order the root pushed them, and their push times never decrease, no entry more than a u32 of
 * milliseconds after the one before. Game events, provisioning and cancels count by position. Starts and pauses count
 * by when they take effect (`effective`), which for a scheduled one may be later than entries after it: each sets the
 * session running or paused from then on, the later in effect winning, and position breaking ties. A start while running
 * and a pause while paused change nothing. A session loads paused. A start or pause for now takes effect on a device
 * once it has it, as its time is the root's now; a scheduled one when the device's own clock reaches it (`running`). A
 * cancelled one no longer counts, but stays in the list. Provisioning begins and ends only while paused, the two
 * alternate, and no start or pause, nor cancel, is pushed in it. The list lives in the session-control register, so one
 * datagram bounds it in bytes (`capacity`).
 */
struct Timeline {
    /// Bytes the register packet leaves in one datagram for its entries: 1,447 less its header, the entry count and
    /// the packet's clock (50), 1,397.
    static constexpr std::size_t capacity = bayou::max_datagram_bytes - (register_header_bytes + 2 + 8);
    /// Bytes of a start or pause after another entry, at its widest: the type and a difference of up to a u32.
    static constexpr std::size_t boundary_bytes = 1 + 5;
    /// Bytes of a scheduled start or pause at its widest: a start's, how much later it takes effect, up to a u32, and
    /// the step of the game's schedule that prepared it, of at most 255.
    static constexpr std::size_t scheduled_bytes = 1 + 5 + 5 + 2;
    /// Bytes of a `step_done` at its widest: the type, a difference of up to a u32, and the step.
    static constexpr std::size_t step_bytes = 1 + 5 + 2;
    /// Bytes of a cancel at its widest: the type, a difference of up to a u32, and the index of an entry: fewer than
    /// 16,384 fit (`capacity`), two varint bytes.
    static constexpr std::size_t cancel_bytes = 1 + 5 + 2;
    /// Room an organizer's start or pause leaves: a root restart's pause, the start after it and one more restart's
    /// pause, which only the root's own session control pushes.
    static constexpr std::size_t restart_reserve = 3 * boundary_bytes;
    /// Room a game event, a scheduled start or pause and a cancel leave besides: one more organizer pause and resume.
    static constexpr std::size_t organizer_reserve = 2 * boundary_bytes;
    /// Bytes of a begin or end of provisioning, at its widest: as a start's.
    static constexpr std::size_t provisioning_bytes = boundary_bytes;
    /// Bytes of a game event's type, time difference and argument count at their widest, before its arguments.
    static constexpr std::size_t event_fixed_bytes = 1 + 5 + 1;
    /// What a prepared game event takes beyond the same event for now, at its widest: its own type after the prepared
    /// type, how much later it takes effect, up to a u32, and its step, of at most 255.
    static constexpr std::size_t prepared_bytes = 1 + 5 + 2;
    /// Bytes of a change of a lasting event's end at its widest: the type, a difference of up to a u32, the index of an
    /// entry (two varint bytes) and the new length, up to a u32.
    static constexpr std::size_t end_bytes = 1 + 5 + 2 + 5;

    std::vector<TimelineEntry> _entries{};

    /// The entries' encoded bytes, after the count.
    std::size_t bytes() const {
        std::size_t out = 0;
        std::optional<std::uint64_t> previous;

        for (const auto& event : _entries) {
            out += event.bytes(previous);
            previous = event.time;
        }

        return out;
    }

    /// Bytes `event` would add as the next entry.
    std::size_t bytes(const TimelineEntry& event) const {
        return event.bytes(_entries.empty() ? std::nullopt : std::optional(_entries.back().time));
    }

    bool valid() const {
        bool provisioning = false;
        std::optional<std::uint64_t> previous;
        std::vector<bool> cancelled(_entries.size());

        for (std::size_t i = 0; i < _entries.size(); ++i) {
            const auto& event = _entries[i];

            if (!event.game() && !event.boundary() && !event.provisioning() && event.type != TimelineEntry::cancel &&
                event.type != TimelineEntry::step_done && event.type != TimelineEntry::end)
                return false;

            if ((!event.game() && !event.args.empty()) || event.args.size() > TimelineEntry::max_args)
                return false;

            const auto targets = event.type == TimelineEntry::cancel || event.type == TimelineEntry::step_done ||
                                 event.type == TimelineEntry::end;

            if ((!event.ahead() && (event.at != 0 || event.step != 0)) || (!targets && event.target != 0) ||
                (event.type != TimelineEntry::end && event.length != 0) || event.step > 256 ||
                (event.type == TimelineEntry::step_done && event.target > 255))
                return false;

            if (previous && (event.time < *previous || event.time - *previous > std::numeric_limits<std::uint32_t>::max()))
                return false;

            if (event.ahead() &&
                (event.at <= event.time || event.at - event.time > std::numeric_limits<std::uint32_t>::max()))
                return false;

            // An end names a game event before it; which types last, the package says (`Device::change_end`).
            if (event.type == TimelineEntry::end && (event.target >= i || !_entries[event.target].game()))
                return false;

            if (event.boundary() && (event.effective() == 0 || provisioning))
                return false;

            // A start or pause for now turns the session the other way.
            if (event.boundary() && !event.scheduled() &&
                Timeline{{_entries.begin(), _entries.begin() + i}}.running(event.time) == event.starts())
                return false;

            if (event.type == TimelineEntry::cancel) {
                if (event.target >= i || !_entries[event.target].ahead() || cancelled[event.target])
                    return false;

                cancelled[event.target] = true;
            }

            if (event.provisioning()) {
                const auto expected = provisioning ? TimelineEntry::provisioned : TimelineEntry::provision;

                if (event.type != expected || (!provisioning && Timeline{{_entries.begin(), _entries.begin() + i}}.running(event.time)))
                    return false;

                provisioning = !provisioning;
            }

            previous = event.time;
        }

        return bytes() <= capacity;
    }

    /// Which entries a cancel cancelled, by index.
    std::vector<bool> cancelled() const {
        std::vector<bool> out(_entries.size());

        for (const auto& event : _entries) {
            if (event.type == TimelineEntry::cancel && event.target < out.size())
                out[event.target] = true;
        }

        return out;
    }

    /// The starts and pauses no cancel cancelled, by index, in the order they take effect: by `effective`, then by
    /// position.
    std::vector<std::size_t> in_effect() const {
        const auto gone = cancelled();
        std::vector<std::size_t> out;

        for (std::size_t i = 0; i < _entries.size(); ++i) {
            if (_entries[i].boundary() && !gone[i])
                out.push_back(i);
        }

        std::ranges::stable_sort(out, {}, [this](std::size_t i) { return _entries[i].effective(); });
        return out;
    }

    /// Starts and pauses that no cancel cancelled, scheduled ones among them.
    std::size_t boundaries() const {
        return in_effect().size();
    }

    /**
     * @brief The game time at which the lasting game event at index `index` ends: its start's game time plus its
     * length, `default_ms` unless an `end` pushed before session time `before` changed it, the latest counting
     * (docs/sessions.md#lasting-events).
     */
    std::uint64_t lasting_end(std::size_t index, std::uint64_t default_ms,
                              std::uint64_t before = std::numeric_limits<std::uint64_t>::max()) const {
        auto length = default_ms;

        for (std::size_t i = index + 1; i < _entries.size() && _entries[i].time < before; ++i) {
            if (_entries[i].type == TimelineEntry::end && _entries[i].target == index)
                length = _entries[i].length;
        }

        return elapsed(_entries[index].effective()) + length;
    }

    /// The index of the `number`-th game event, from 1; none if there is none.
    std::optional<std::size_t> game_index(std::uint32_t number) const {
        std::uint32_t seen = 0;

        for (std::size_t i = 0; i < _entries.size(); ++i) {
            if (_entries[i].game() && ++seen == number)
                return i;
        }

        return std::nullopt;
    }

    /// The game's own events.
    std::uint32_t game_events() const {
        return static_cast<std::uint32_t>(std::ranges::count_if(_entries, [](const auto& event) { return event.game(); }));
    }

    /**
     * @brief Whether the session runs on a device whose clock says `now`: by the start or pause latest in effect among
     * those it has, a scheduled one only once `now` reached it.
     *
     * A start or pause for now counts at once, also on a device whose clock is a little behind the root's.
     */
    bool running(std::uint64_t now) const {
        std::optional<std::size_t> last;

        for (const auto i : in_effect()) {
            if (!_entries[i].scheduled() || _entries[i].effective() <= now)
                last = i;
        }

        return last && _entries[*last].starts();
    }

    /// Whether the session runs once every entry took effect, scheduled ones too.
    bool running() const {
        return running(std::numeric_limits<std::uint64_t>::max());
    }

    /// Whether in provisioning: a kind of pause (docs/sessions.md).
    bool provisioning() const {
        return std::ranges::count_if(_entries, [](const auto& event) { return event.provisioning(); }) % 2 == 1;
    }

    /// The phase the session is in: its starts, pauses, cancels, and begins and ends of provisioning pushed so far, a
    /// scheduled start or pause counted when pushed; not the schedule's marks. A correction belongs to one
    /// (`partial::Correction`).
    std::uint32_t phase() const {
        const auto marks = std::ranges::count_if(_entries, [](const TimelineEntry& entry) {
            return entry.type == TimelineEntry::step_done || entry.type == TimelineEntry::end;
        });
        return static_cast<std::uint32_t>(_entries.size() - game_events() - marks);
    }

    /// The latest time a start or pause took effect, among those in effect on a device whose clock says `now`
    /// (`running`); 0 before the first start.
    std::uint64_t last_boundary(std::uint64_t now = std::numeric_limits<std::uint64_t>::max()) const {
        std::uint64_t out = 0;

        for (const auto i : in_effect()) {
            if (!_entries[i].scheduled() || _entries[i].effective() <= now)
                out = std::max(out, _entries[i].effective());
        }

        return out;
    }

    /// The last entry's time; 0 while there is none.
    std::uint64_t last_time() const {
        return _entries.empty() ? 0 : _entries.back().time;
    }

    /**
     * @brief Whether the session was running at a time, by when its starts and pauses took effect. An unknown time (0)
     * counts as running.
     */
    bool running_at(std::uint64_t time) const {
        if (time == 0)
            return true;

        bool out = false;

        for (const auto i : in_effect()) {
            if (_entries[i].effective() > time)
                break;

            out = _entries[i].starts();
        }

        return out;
    }

    /**
     * @brief Game time at a time: for how long the session had been running, by when its starts and pauses took effect.
     */
    std::uint64_t elapsed(std::uint64_t time) const {
        std::uint64_t out = 0;
        std::optional<std::uint64_t> started;

        for (const auto i : in_effect()) {
            const auto& event = _entries[i];

            if (event.effective() >= time)
                break;

            if (event.starts() && !started)
                started = event.effective();
            else if (event.pauses() && started) {
                out += event.effective() - *started;
                started.reset();
            }
        }

        return started ? out + (time - *started) : out;
    }

    /**
     * @brief The game time at which a scheduled pause after `now` next stops the session, or nothing if none does: the
     * first such pause that comes while it runs. `game.left` counts down to it (docs/screens.md).
     */
    std::optional<std::uint64_t> next_stop(std::uint64_t now) const {
        bool runs = false;

        for (const auto i : in_effect()) {
            const auto& event = _entries[i];

            if (event.scheduled() && event.pauses() && event.effective() > now && runs)
                return elapsed(event.effective());

            runs = event.starts();
        }

        return std::nullopt;
    }

    /**
     * @brief Whether `event` fits as the next entry with `reserve` bytes left after it.
     */
    bool fits(const TimelineEntry& event, std::size_t reserve) const {
        return bytes() + bytes(event) + reserve <= capacity;
    }

    /**
     * @brief Appends a start or a pause for now, whichever turns the session at `time` the other way, at `time` or at
     * the last entry's time if later.
     * @throws std::runtime_error If it does not fit with `reserve` bytes left, or the session lasted too long.
     */
    void toggle(std::uint64_t time, std::size_t reserve = 0) {
        set(!running(std::max(time, last_time())), time, reserve);
    }

    /**
     * @brief Appends a start or a pause for now at `time`, or at the last entry's time if later.
     * @throws std::runtime_error If the session already runs, or is already paused, then; if it does not fit with
     * `reserve` bytes left, or the session lasted too long.
     */
    void set(bool start, std::uint64_t time, std::size_t reserve = 0) {
        time = std::max(time, last_time());

        if (running(time) == start)
            throw std::runtime_error(start ? "the session runs already" : "the session is paused already");

        append({.type = start ? TimelineEntry::start : TimelineEntry::pause, .time = time}, reserve);
    }

    /**
     * @brief Appends a start or a pause pushed at `time`, which takes effect at `at`, a later session time.
     * @throws std::runtime_error If `at` is not later, it is more than a u32 of ms later, it does not fit with
     * `reserve` bytes left, or the session lasted too long.
     */
    void schedule(bool start, std::uint64_t time, std::uint64_t at, std::size_t reserve = 0, std::uint32_t step = 0) {
        time = std::max(time, last_time());

        if (at <= time)
            throw std::runtime_error("that time has passed");

        if (at - time > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("that time is too far ahead");

        append({.type = start ? TimelineEntry::scheduled_start : TimelineEntry::scheduled_pause, .time = time, .at = at,
                .step = step},
               reserve);
    }

    /**
     * @brief Appends, at `time`, that step `step` of the game's schedule was done or skipped.
     * @throws std::runtime_error If it does not fit with `reserve` bytes left, or the session lasted too long.
     */
    void done(std::size_t step, std::uint64_t time, std::size_t reserve = 0) {
        append({.type = TimelineEntry::step_done, .time = std::max(time, last_time()),
                .target = static_cast<std::uint32_t>(step)},
               reserve);
    }

    /**
     * @brief The session time at which game time reaches `game_time`, by the starts and pauses in effect; nothing if the
     * session is paused before it, with no start after.
     */
    std::optional<std::uint64_t> reach(std::uint64_t game_time) const {
        std::uint64_t elapsed = 0;
        std::optional<std::uint64_t> started;

        for (const auto i : in_effect()) {
            const auto& event = _entries[i];

            if (event.starts() && !started) {
                started = event.effective();
            } else if (event.pauses() && started) {
                if (elapsed + (event.effective() - *started) >= game_time)
                    return *started + (game_time - elapsed);

                elapsed += event.effective() - *started;
                started.reset();
            }
        }

        if (started)
            return *started + (game_time - std::min(game_time, elapsed));

        return std::nullopt;
    }

    /**
     * @brief Appends, at `time`, that the lasting game event at index `target` lasts `length` ms of game time from its
     * start.
     * @throws std::runtime_error If `target` is no game event, it does not fit with `reserve` bytes left, or the session
     * lasted too long.
     */
    void change_end(std::size_t target, std::uint32_t length, std::uint64_t time, std::size_t reserve = 0) {
        if (target >= _entries.size() || !_entries[target].game())
            throw std::runtime_error("no timeline event has that number");

        append({.type = TimelineEntry::end, .time = std::max(time, last_time()),
                .target = static_cast<std::uint32_t>(target), .length = length},
               reserve);
    }

    /**
     * @brief Appends the cancel, at `time`, of the scheduled start or pause, or the prepared game event, at index
     * `target`.
     * @throws std::runtime_error If there is no such entry, it was cancelled already, it does not fit with `reserve`
     * bytes left, or the session lasted too long.
     */
    void cancel(std::size_t target, std::uint64_t time, std::size_t reserve = 0) {
        if (target >= _entries.size() || !_entries[target].ahead())
            throw std::runtime_error("no scheduled start or pause, or prepared event, has that number");

        if (cancelled()[target])
            throw std::runtime_error("that entry is cancelled already");

        append({.type = TimelineEntry::cancel, .time = std::max(time, last_time()),
                .target = static_cast<std::uint32_t>(target)},
               reserve);
    }

    /**
     * @brief Appends the begin or the end of provisioning at `time`, or at the last entry's time if later.
     * @throws std::runtime_error If the session runs, it is already so, it does not fit with `reserve` bytes left, or
     * the session lasted too long.
     */
    void provision(bool on, std::uint64_t time, std::size_t reserve = 0) {
        time = std::max(time, last_time());

        if (running(time))
            throw std::runtime_error("provisioning begins only while the session is paused");

        if (provisioning() == on)
            throw std::runtime_error(on ? "already in provisioning" : "not in provisioning");

        append({.type = on ? TimelineEntry::provision : TimelineEntry::provisioned, .time = time}, reserve);
    }

    bool operator==(const Timeline&) const = default;

  private:
    void append(TimelineEntry next, std::size_t reserve) {
        if (!_entries.empty() && next.time - last_time() > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("the session lasted too long");

        if (!fits(next, reserve))
            throw std::runtime_error("the timeline is full: too many pauses in one session");

        _entries.push_back(std::move(next));
    }
};

/**
 * @brief A device the root admitted to the session, with its class and the setup row that matched it, as its join said
 * (docs/sessions.md). Only the root keeps them. Under a full root its owner number is its position among them plus two;
 * a device whose class the organizer changed is admitted again, and its latest admission counts.
 */
struct Admission {
    static constexpr std::size_t bytes = device_id_bytes + 2;
    static constexpr std::uint8_t no_row = 0xff; ///< No setup row matched the device.

    DeviceId id = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = no_row;
    std::uint32_t owner = 0; ///< The device's owner number: its place among the root's admissions plus 2.

    /// Whether `other` admits the same device with the same class and row, whatever its owner number.
    bool same(const Admission& other) const {
        return id == other.id && class_index == other.class_index && row == other.row;
    }

    bool operator==(const Admission&) const = default;
};

/**
 * @brief What the network plays: one session of a setup. Written only by the root: the highest `seq` wins.
 *
 * Format, little endian: 'R', u64 seq, u32 session, the root's 6-byte id, u64 game, u16 setup, u64 setup hash, u8 root
 * type, then a varint count of timeline entries, each: u8 type, the time as a varint (the first absolute, the others the
 * difference from the one before), for a scheduled start or pause the varint ms from that time to when it takes
 * effect and the varint step of the game's schedule that prepared it (0: none), for a cancel the varint index of the
 * entry it cancels, for a `step_done` the varint step, for an `end` the varint index of the event it ends and its varint
 * new length in ms, for a game event a u8 argument count and the arguments, and for a prepared game event (type
 * `prepared_event`) the varint ms from its time to when it takes effect, its varint step, then its own type and a game
 * event's argument count and arguments. The admissions are not in
 * it: the journal keeps each in a record of its own (`encode(const Admission&)`), and they do not travel.
 */
struct Register {
    std::uint64_t seq = 0;     ///< Zero before the first command.
    std::uint32_t session = 0; ///< The root's number for the session; a new one is higher.
    std::uint64_t root = 0;    ///< The root the session is bound to, the only one that may command it.
    std::uint64_t game = 0;    ///< The game's id in the library.
    std::uint16_t setup = 0;   ///< The setup's number.
    std::uint64_t setup_hash = 0; ///< The setup's content as the root has it: `object_id` of its bytes.
    RootType root_type = RootType::Partial;
    /// On the root, the devices in the order it admitted them; on another device, its own admissions, from the root's
    /// answers.
    std::vector<Admission> admitted{};
    Timeline timeline{};

    /// The latest admission of device `id`, or null.
    const Admission* admission(DeviceId id) const {
        const auto found = std::ranges::find(admitted.rbegin(), admitted.rend(), id, &Admission::id);
        return found == admitted.rend() ? nullptr : &*found;
    }

    /// Under a full root: the owner number of device `id`'s latest admission, or 0.
    std::uint32_t owner(DeviceId id) const {
        const auto* found = admission(id);
        return found ? found->owner : 0;
    }

    /// The seed of the session's random start values, the same on every device.
    std::uint64_t seed() const {
        return root << 16 ^ session;
    }

    bool operator==(const Register&) const = default;
};

/**
 * @brief A register as sent to other devices, with the sender's clock.
 *
 * Wire format: the register's format, then u32 time, 0 if unknown, and u32 latest, little endian.
 */
struct RegisterPacket {
    /// Bytes of a packet whose timeline is full: one datagram.
    static constexpr std::size_t max_bytes = register_header_bytes + 2 + Timeline::capacity + 8;
    static_assert(max_bytes == bayou::max_datagram_bytes);

    Register state{}; ///< Without admissions when decoded.
    std::uint64_t time = 0;   ///< The sender's clock; 0 if it does not have the time.
    std::uint64_t latest = 0; ///< The latest clock it knows of, in a game that keeps time across a root's reboot, or 0.
};

namespace detail {

constexpr std::uint8_t register_magic = 'R';
/// What a device says of a register of another format version (`FormatMismatch`), and what to do when it is older.
constexpr std::string_view register_name = "the root's session";
constexpr std::string_view register_remedy = "reflash the root with the Tet of this device";

/**
 * Timeline entries as the register encodes them, without their count: each a u8 type, its time as a varint (the
 * difference from `previous`, absolute when there is none), for a scheduled start or pause how much later it takes
 * effect and its schedule step as varints, for a cancel the index of the entry it cancels and for a `step_done` its
 * step as a varint, and for a game event a u8 count of
 * argument bytes and the bytes.
 */
inline void put_entries(std::vector<std::uint8_t>& out, std::span<const TimelineEntry> events,
                        std::optional<std::uint64_t> previous) {
    for (const auto& event : events) {
        out.push_back(event.prepared() ? TimelineEntry::prepared_event : event.type);
        put_varint(out, previous ? event.time - *previous : event.time);
        previous = event.time;

        if (event.ahead()) {
            put_varint(out, event.at - event.time);
            put_varint(out, event.step);
        }

        if (event.type == TimelineEntry::cancel || event.type == TimelineEntry::step_done ||
            event.type == TimelineEntry::end)
            put_varint(out, event.target);

        if (event.type == TimelineEntry::end)
            put_varint(out, event.length);

        if (!event.game())
            continue;

        if (event.prepared())
            out.push_back(event.type);

        out.push_back(static_cast<std::uint8_t>(event.args.size()));
        out.insert(out.end(), event.args.begin(), event.args.end());
    }
}

/// Appends `count` entries to `events`, the first's time after the last one there, or absolute if there is none.
inline void get_entries(Reader& in, std::uint64_t count, std::vector<TimelineEntry>& events) {
    for (std::uint64_t i = 0; i < count; ++i) {
        TimelineEntry event{.type = static_cast<std::uint8_t>(in.get(1))};
        const auto prepared = event.type == TimelineEntry::prepared_event;
        const auto time = get_varint(in, events.empty() ? 61 : 32);
        event.time = events.empty() ? time : events.back().time + time;

        if (event.scheduled() || prepared) {
            event.at = event.time + get_varint(in, 32);
            event.step = static_cast<std::uint32_t>(get_varint(in, 14));

            // At 0 it would be one for now.
            if (event.at == event.time)
                throw std::runtime_error("invalid prepared timeline entry");
        }

        if (event.type == TimelineEntry::cancel || event.type == TimelineEntry::step_done ||
            event.type == TimelineEntry::end)
            event.target = static_cast<std::uint32_t>(get_varint(in, 14));

        if (event.type == TimelineEntry::end)
            event.length = static_cast<std::uint32_t>(get_varint(in, 32));

        if (prepared) {
            event.type = static_cast<std::uint8_t>(in.get(1));

            if (!event.game())
                throw std::runtime_error("invalid prepared timeline entry");
        }

        if (event.game()) {
            event.args.resize(in.get(1));

            for (auto& arg : event.args)
                arg = static_cast<std::uint8_t>(in.get(1));
        }

        events.push_back(std::move(event));
    }
}

inline std::vector<std::uint8_t> put_register(const Register& state) {
    std::vector<std::uint8_t> out{register_magic};
    put(out, format_version, 2);
    put(out, state.seq, 8);
    put(out, state.session, 4);
    put(out, state.root, device_id_bytes);
    put(out, state.game, 8);
    put(out, state.setup, 2);
    put(out, state.setup_hash, 8);
    out.push_back(static_cast<std::uint8_t>(state.root_type));
    put_varint(out, state.timeline._entries.size());
    put_entries(out, state.timeline._entries, std::nullopt);
    return out;
}

/// @throws std::runtime_error If the bytes are malformed.
inline Register get_register(Reader& in) {
    if (in.get(1) != register_magic)
        throw std::runtime_error("unknown register format");

    require_format(register_name, in.get(2), register_remedy);
    Register out;
    out.seq = in.get(8);
    out.session = static_cast<std::uint32_t>(in.get(4));
    out.root = in.get(device_id_bytes);
    out.game = in.get(8);
    out.setup = static_cast<std::uint16_t>(in.get(2));
    out.setup_hash = in.get(8);
    const auto root_type = in.get(1);
    get_entries(in, get_varint(in, 14), out.timeline._entries);

    if (out.seq == 0 || out.session == 0 || out.root == 0 || root_type > 1 ||
        !out.timeline.valid())
        throw std::runtime_error("invalid register");

    out.root_type = static_cast<RootType>(root_type);
    return out;
}

} // namespace detail

/// The register as the device journal stores it, without its admissions.
inline std::vector<std::uint8_t> encode(const Register& state) {
    return detail::put_register(state);
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register decode_register(detail::Reader& in) {
    return detail::get_register(in);
}

/// An admission as its journal record holds it: the 6-byte id, a u8 class index, a u8 setup row and the owner number as
/// a varint.
inline std::vector<std::uint8_t> encode(const Admission& admission) {
    std::vector<std::uint8_t> out;
    detail::put(out, admission.id, device_id_bytes);
    out.push_back(admission.class_index);
    out.push_back(admission.row);
    detail::put_varint(out, admission.owner);
    return out;
}

/// @throws std::runtime_error If the bytes are malformed.
inline Admission decode_admission(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};
    Admission out{.id = in.get(device_id_bytes), .class_index = static_cast<std::uint8_t>(in.get(1))};
    out.row = static_cast<std::uint8_t>(in.get(1));
    out.owner = static_cast<std::uint32_t>(detail::get_varint(in, 32));

    if (in.remaining() != 0)
        throw std::runtime_error("invalid admission");

    return out;
}

inline std::vector<std::uint8_t> encode(const RegisterPacket& packet) {
    auto out = detail::put_register(packet.state);

    for (const auto time : {packet.time, packet.latest})
        detail::put(out, std::min<std::uint64_t>(time, UINT32_MAX), 4);

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline RegisterPacket decode_register_packet(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};
    RegisterPacket out;
    out.state = detail::get_register(in);
    out.time = in.get(4);
    out.latest = in.get(4);

    if (in.remaining() != 0)
        throw std::runtime_error("invalid register packet");

    return out;
}

/**
 * @brief A register in short, as neighbours compare theirs at each Trickle turn, with the sender's clock and how far
 * that clock is from the root's.
 *
 * Wire format, little endian: `'r'`, u64 counter, u32 session, the root's 6-byte id, u32 time (0 if unknown), u32
 * latest, u8 depth: 0 from the root, one more per device that its clock came through, `unknown_depth` if it does not
 * follow the root's.
 */
struct RegisterSummary {
    static constexpr std::uint8_t tag = 'r';
    static constexpr std::uint8_t unknown_depth = 0xff;
    static constexpr std::size_t bytes = 1 + 8 + 4 + device_id_bytes + 4 + 4 + 1;

    std::uint64_t seq = 0;
    std::uint32_t session = 0;
    DeviceId root = 0;
    std::uint64_t time = 0;
    std::uint64_t latest = 0;
    std::uint8_t depth = unknown_depth;

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, seq, 8);
        detail::put(out, session, 4);
        detail::put(out, root, device_id_bytes);

        for (const auto value : {time, latest})
            detail::put(out, std::min<std::uint64_t>(value, UINT32_MAX), 4);

        out.push_back(depth);
        return out;
    }

    static std::optional<RegisterSummary> read(std::span<const std::uint8_t> frame) {
        if (frame.size() != bytes || frame[0] != tag)
            return std::nullopt;

        detail::Reader in{.bytes = frame, .offset = 1};
        RegisterSummary out{.seq = in.get(8), .session = static_cast<std::uint32_t>(in.get(4))};
        out.root = in.get(device_id_bytes);
        out.time = in.get(4);
        out.latest = in.get(4);
        out.depth = static_cast<std::uint8_t>(in.get(1));
        return out;
    }
};

/**
 * @brief `0xc3`: a device tells the root the class it plays and the setup row that matched it, until the root
 * answers, more rarely after the first minute (docs/sessions.md); or it has no class, and waits until the organizer
 * stores one on it.
 *
 * The device is the frame's sender, the mesh's origin of the message: the frame does not name it (docs/radio.md).
 *
 * Wire format, little endian: the tag, u32 session, u8 class index, u8 setup row, u8 flags (bit 0: the
 * organizer stored a class on it; bit 1: it started over in this session and was not admitted since), str8 device
 * type, str8 persistent name, u8 colour, u16 marking (0 and 0 unless given).
 */
struct JoinFrame {
    static constexpr std::uint8_t tag = 0xc3;
    static constexpr std::uint8_t no_class = 0xff; ///< It waits for one.

    std::uint32_t session = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = Admission::no_row;
    bool stored = false; ///< It has a class the organizer stored on it.
    bool fresh = false;  ///< Its journal started over in this session, after an admission it no longer plays.
    std::string type{};
    std::string name{};
    Marker marker{}; ///< Its own colour and marking.

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, session, 4);
        out.push_back(class_index);
        out.push_back(row);
        out.push_back(static_cast<std::uint8_t>(stored | fresh << 1));
        detail::put_string(out, type, 1);
        detail::put_string(out, name, 1);
        detail::put(out, marker.colour, 1);
        detail::put(out, marker.marking, 2);
        return out;
    }

    static std::optional<JoinFrame> read(std::span<const std::uint8_t> frame) {
        try {
            detail::Reader in{.bytes = frame};

            if (in.get(1) != tag)
                return std::nullopt;

            JoinFrame out{.session = static_cast<std::uint32_t>(in.get(4))};
            out.class_index = static_cast<std::uint8_t>(in.get(1));
            out.row = static_cast<std::uint8_t>(in.get(1));
            const auto flags = in.get(1);
            out.stored = (flags & 1) != 0;
            out.fresh = (flags & 2) != 0;
            out.type = in.get_string(1);
            out.name = in.get_string(1);
            out.marker = Marker{.colour = static_cast<std::uint8_t>(in.get(1)), .marking = static_cast<std::uint16_t>(in.get(2))};

            const auto valid =
                flags <= 3 && in.remaining() == 0 && valid_device_type(out.type) && valid_device_identifier(out.name);
            return valid ? std::optional(std::move(out)) : std::nullopt;
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
};

} // namespace bricks::tet
