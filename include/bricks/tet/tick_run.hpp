#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace bricks::tet {

/**
 * @brief The run-length encoder of consecutive identical tick firings, shared by both kinds of root:
 * `count` periods of the same `firings`, `period` ms apart from game time `first`.
 *
 * A period extends the run when its firings and their recorded values are the run's and it comes next, within the run's
 * `span`; anything else closes the run. Every reader replays a run firing by firing. See
 * tet/docs/neighborhood-interactions.md#tick-merging.
 */
template <class Firing> struct TickRun {
    std::uint64_t first = 0;
    std::uint32_t period = 0;
    std::uint32_t span = 0;  ///< The longest game time it may span: the least `max_merge` of its ticks.
    std::uint32_t count = 0; ///< Periods it holds.
    std::vector<Firing> firings{};

    /// Whether `next`, the firings of one period of `next_period` at `game_time`, is this run's next period.
    bool extends(const std::vector<Firing>& next, std::uint32_t next_period, std::uint64_t game_time) const {
        return firings == next && period == next_period && game_time == first + std::uint64_t{count} * period && room();
    }

    /// Whether another period fits its span.
    bool room() const {
        return (std::uint64_t{count} + 1) * period <= span;
    }

    /// Whether its next period is still to come, the periods through `game_time` having been made.
    bool open(std::uint64_t game_time) const {
        return room() && game_time < first + std::uint64_t{count} * period;
    }
};

} // namespace bricks::tet
