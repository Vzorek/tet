#pragma once

#include <algorithm>
#include <cstdint>

namespace bricks::tet {

/**
 * @brief The session's clock in milliseconds, within a second of the root's.
 *
 * It runs through pauses; game time follows from it and the timeline. Every register comes with the
 * sender's clock, so a device that learns of a start knows the time as well.
 */
struct GameClock {
    static constexpr std::uint64_t tolerance_ms = 1000;
    /// A clock further ahead than this is wrong: the whole range of a session's clock, which frames carry in 32 bits,
    /// so 49.7 days.
    static constexpr std::uint64_t max_ahead_ms = UINT32_MAX;

    std::int64_t _offset = 0; ///< Clock minus local clock.
    bool _synchronized = false;
    std::uint64_t _earliest = 0; ///< A time known to have passed.

    /// Whether `time` is later than `now`, and may be right.
    static bool ahead(std::uint64_t time, std::uint64_t now) {
        return time > now + tolerance_ms && time <= now + max_ahead_ms;
    }

    std::uint64_t now(std::uint64_t local_ms) const {
        return static_cast<std::uint64_t>(std::max<std::int64_t>(static_cast<std::int64_t>(local_ms) + _offset, 1));
    }

    /**
     * @brief Time to stamp an event or packet with: 0 while the clock is unknown.
     */
    std::uint64_t stamp(std::uint64_t local_ms) const {
        return _synchronized ? now(local_ms) : 0;
    }

    /**
     * @brief Set the clock. Ignored if the time is unknown (0) or known to have passed long ago.
     */
    void set(std::uint64_t time, std::uint64_t local_ms) {
        if (time == 0 || time + tolerance_ms < _earliest)
            return;

        _offset = static_cast<std::int64_t>(time) - static_cast<std::int64_t>(local_ms);
        _synchronized = true;
    }

    /**
     * @brief Root: define the clock, unless it is known.
     * @param earliest A time known to have passed.
     */
    void define(std::uint64_t earliest, std::uint64_t local_ms) {
        if (!_synchronized)
            set(std::max(earliest, now(local_ms)), local_ms);
    }

    /**
     * @brief Note a time that has passed. A clock that is behind it is wrong, and given up.
     *
     * While the clock is unknown, `now` is the least it can be.
     */
    void passed(std::uint64_t time, std::uint64_t local_ms) {
        _earliest = std::max(_earliest, time);

        if (_synchronized && now(local_ms) + tolerance_ms >= time)
            return;

        _synchronized = false;

        if (now(local_ms) < time)
            _offset = static_cast<std::int64_t>(time) - static_cast<std::int64_t>(local_ms);
    }
};

} // namespace bricks::tet
