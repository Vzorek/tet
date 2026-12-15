#pragma once

#include "bricks/tet/hardware.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/session_control.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's side of the timeline: applies the game's timeline events in the order of the register's timeline,
 * and begins and ends those underway by its own clock.
 *
 * The root pushes each event into the register, which every device stores and passes on (docs/sessions.md,
 * the timeline). A device numbers the timeline's game events from 1 in order and applies event n only once it has
 * applied n − 1, at the game time the timeline gives the event's position (`Timeline::elapsed`), so its reaction is the
 * same on every device and in every replay, whether it came before or after a pause. An event not applied (the
 * device's journal or outbox is full) is tried again at the next poll.
 *
 * A game event prepared for later (`TimelineEntry::prepared`) that has not taken effect by the device's session clock
 * when it is applied is applied pending, and begins when the clock reaches it, at the game time then; one whose entry
 * was cancelled first is dropped. A lasting one ends when the device's game time reaches its end
 * (`Timeline::lasting_end`), with no message, at the game time of its end (docs/sessions.md#lasting-events).
 */
class TimelineEvents {
  public:
    /// Applies one event at the game time of its position, pending if prepared for later; false to try it again later.
    using Apply = std::function<bool(const TimelineEvent& event, std::uint32_t game_time, bool pending)>;
    /// What befalls an event underway: it begins, it ends, or it is dropped.
    enum class Change : std::uint8_t { Begin, End, Drop };
    /// Changes the event underway numbered `number` at a game time; false to try it again later.
    using Underway = std::function<bool(std::uint32_t number, Change change, std::uint32_t game_time)>;
    /// A lasting type's length in ms of game time, from its data; none for a type that does not last.
    using Length = std::function<std::optional<std::uint32_t>(std::uint8_t type, std::span<const std::uint8_t> data)>;

    /// Events applied in one poll, so a device that joins late catches up over a few polls; as many changes besides.
    static constexpr std::size_t per_poll = 4;

    /// The bytes of a timeline event type's data, or nothing for a type the package does not declare.
    using DataBytes = std::function<std::optional<std::size_t>(std::uint8_t type)>;

    /// Opens with `applied` events already applied and each type's data bytes, which check the arguments.
    void open(std::uint32_t applied, DataBytes data_bytes, Apply apply, Underway underway = {}, Length length = {}) {
        m_applied = applied;
        m_data_bytes = std::move(data_bytes);
        m_apply = std::move(apply);
        m_underway = std::move(underway);
        m_length = std::move(length);
        m_open = true;
    }

    void close() {
        m_open = false;
        m_apply = {};
        m_underway = {};
        m_length = {};
        m_applied = 0;
    }

    std::uint32_t applied() const {
        return m_applied;
    }

    /**
     * Applies the game events of `timeline` after those applied, at most `per_poll`, then begins, drops or ends those of
     * `ongoing` whose time came by the session clock `now`, in order of game time, at most `per_poll`.
     * @throws HardError Error::Package if an event's type or argument bytes are not the package's.
     */
    void poll(const Timeline& timeline, std::uint64_t now = 0, const bayou::OngoingEvents& ongoing = none) {
        if (!m_open)
            return;

        if (!apply(timeline, now) || !m_underway)
            return;

        // What the events just applied hold too: an event heard after its end ends in the same poll, before the device
        // judges what it heard late.
        for (const auto& item : due(timeline, now, ongoing)) {
            const auto game_time = static_cast<std::uint32_t>(std::min<std::uint64_t>(item.game_time, UINT32_MAX));

            if (!m_underway(item.number, item.change, game_time))
                return;
        }
    }

    /// What is due of `ongoing` at session clock `now`, by `timeline` and the lasting lengths `length`, in order of
    /// game time, at most `per_poll`.
    struct Due {
        std::uint64_t game_time = 0;
        std::uint32_t number = 0;
        Change change = Change::Begin;

        bool operator==(const Due&) const = default;
    };

    static std::vector<Due> due(const Timeline& timeline, std::uint64_t now, std::span<const bayou::Ongoing> ongoing,
                                const Length& length) {
        std::vector<Due> out;
        const auto gone = timeline.cancelled();
        const auto game_now = timeline.elapsed(now);

        for (const auto& held : ongoing) {
            const auto index = timeline.game_index(held.number);

            if (!index)
                continue;

            const auto& entry = timeline._entries[*index];

            if (!held.started) {
                if (gone[*index])
                    out.push_back({.game_time = 0, .number = held.number, .change = Change::Drop});
                else if (entry.effective() <= now)
                    out.push_back(
                        {.game_time = timeline.elapsed(entry.effective()), .number = held.number, .change = Change::Begin});

                continue;
            }

            const auto ms = length ? length(held.type, held.data) : std::nullopt;

            if (!ms)
                continue;

            const auto end = timeline.lasting_end(*index, *ms);

            if (end <= game_now)
                out.push_back({.game_time = end, .number = held.number, .change = Change::End});
        }

        std::ranges::stable_sort(out, {}, [](const Due& item) { return std::pair(item.game_time, item.number); });

        if (out.size() > per_poll)
            out.resize(per_poll);

        return out;
    }

  private:
    inline static const bayou::OngoingEvents none{};

    bool m_open = false;
    std::uint32_t m_applied = 0;
    DataBytes m_data_bytes;
    Apply m_apply;
    Underway m_underway;
    Length m_length;

    /// The game events after those applied, at most `per_poll`; false if one waits.
    bool apply(const Timeline& timeline, std::uint64_t now) {
        std::uint32_t number = 0;
        std::size_t done = 0;
        const auto gone = timeline.cancelled();

        for (std::size_t index = 0; index < timeline._entries.size(); ++index) {
            const auto& event = timeline._entries[index];

            if (!event.game() || ++number <= m_applied)
                continue;

            if (done == per_poll)
                return true;

            // The arguments are the timeline event's data at their widths (docs/storage.md).
            if (m_data_bytes(event.type) != event.args.size())
                throw HardError(Error::Package, "a timeline event this package does not declare");

            const TimelineEvent timeline_event{
                .number = number, .type = event.type, .data = {event.args.begin(), event.args.end()}};
            const auto pending = event.prepared() && (event.effective() > now || gone[index]);
            const auto game_time = std::min<std::uint64_t>(timeline.elapsed(event.effective()), UINT32_MAX);

            if (!m_apply(timeline_event, static_cast<std::uint32_t>(game_time), pending))
                return false;

            m_applied = number;
            ++done;
        }

        return true;
    }

    std::vector<Due> due(const Timeline& timeline, std::uint64_t now, std::span<const bayou::Ongoing> ongoing) const {
        return due(timeline, now, ongoing, m_length);
    }
};

/**
 * @brief The lasting timeline events underway at session time `made` by `timeline` as the root pushed it before then:
 * those pushed earlier, in effect by then and not cancelled, whose end, by the changes pushed earlier, has not come
 * (docs/sessions.md#lasting-events). What the root's rules and its device adapter read as `.active()`; the same for a
 * record replayed, as the timeline only grows.
 */
template <class Game>
bayou::OngoingEvents underway_at(const Timeline& timeline, const Game& game, std::uint64_t made) {
    bayou::OngoingEvents out;
    const auto game_now = timeline.elapsed(made);
    std::vector<bool> gone(timeline._entries.size());
    std::uint32_t number = 0;

    for (const auto& entry : timeline._entries) {
        if (entry.time >= made)
            break;

        if (entry.type == TimelineEntry::cancel && entry.target < gone.size())
            gone[entry.target] = true;
    }

    for (std::size_t i = 0; i < timeline._entries.size() && timeline._entries[i].time < made; ++i) {
        const auto& entry = timeline._entries[i];

        if (!entry.game())
            continue;

        ++number;
        const auto lasting = game.lasting(entry.type);

        if (!lasting || gone[i] || entry.effective() > made)
            continue;

        const auto end = timeline.lasting_end(i, game.lasting_ms(*lasting, entry.args), made);

        if (end > game_now && timeline.elapsed(entry.effective()) <= game_now)
            out.push_back({.number = number, .type = entry.type, .data = entry.args});
    }

    return out;
}

} // namespace bricks::tet::partial
