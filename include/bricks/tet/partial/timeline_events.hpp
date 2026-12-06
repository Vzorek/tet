#pragma once

#include "bricks/tet/hardware.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/run_control.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>

namespace bricks::tet::partial {

/**
 * @brief A device's side of the timeline: applies the game's timeline events in the order of the register's timeline.
 *
 * The root pushes each event into the register, which every device stores and passes on (tet/docs/distribution.md
 * #the-timeline). A device numbers the timeline's game events from 1 in order and applies event n only once it has
 * applied n − 1, at the game time the timeline gives the event's position (`Timeline::elapsed`), so its reaction is the
 * same on every device and in every replay, whether it came before or after a pause. An event not applied (the
 * device's journal or outbox is full) is tried again at the next poll.
 */
class TimelineEvents {
  public:
    /// Applies one event at the game time of its position; false to try it again later.
    using Apply = std::function<bool(const TimelineEvent& event, std::uint32_t game_time)>;

    /// Events applied in one poll, so a device that joins late catches up over a few polls.
    static constexpr std::size_t per_poll = 4;

    /// The bytes of a timeline event type's data, or nothing for a type the package does not declare.
    using DataBytes = std::function<std::optional<std::size_t>(std::uint8_t type)>;

    /// Opens with `applied` events already applied and each type's data bytes, which check the arguments.
    void open(std::uint32_t applied, DataBytes data_bytes, Apply apply) {
        m_applied = applied;
        m_data_bytes = std::move(data_bytes);
        m_apply = std::move(apply);
        m_open = true;
    }

    void close() {
        m_open = false;
        m_apply = {};
        m_applied = 0;
    }

    std::uint32_t applied() const {
        return m_applied;
    }

    /**
     * Applies the game events of `timeline` after those applied, at most `per_poll`.
     * @throws HardError Error::Package if an event's type or argument bytes are not the package's.
     */
    void poll(const Timeline& timeline) {
        if (!m_open)
            return;

        std::uint32_t number = 0;
        std::size_t done = 0;

        for (const auto& event : timeline._entries) {
            if (event.boundary() || ++number <= m_applied)
                continue;

            if (done == per_poll)
                return;

            // The arguments are the timeline event's data at their widths (tet/docs/state-layout.md#records).
            if (m_data_bytes(event.type) != event.args.size())
                throw HardError(Error::Package, "a timeline event this package does not declare");

            const TimelineEvent timeline_event{
                .number = number, .type = event.type, .data = {event.args.begin(), event.args.end()}};

            const auto game_time = std::min<std::uint64_t>(timeline.elapsed(event.time), UINT32_MAX);

            if (!m_apply(timeline_event, static_cast<std::uint32_t>(game_time)))
                return;

            m_applied = number;
            ++done;
        }
    }

  private:
    bool m_open = false;
    std::uint32_t m_applied = 0;
    DataBytes m_data_bytes;
    Apply m_apply;
};

} // namespace bricks::tet::partial
