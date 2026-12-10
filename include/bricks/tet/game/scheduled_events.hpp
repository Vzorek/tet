#pragma once

#include <compare>
#include <cstdint>
#include <optional>

namespace bricks::tet::bayou {

/// A pending scheduled event: the game time it is due at (0: none), and its code. They fire in this order.
struct Due {
    std::uint32_t at = 0;
    std::uint8_t code = 0;

    auto operator<=>(const Due&) const = default;
};

/**
 * @brief Which of a device's due scheduled events to try next, at most one per poll.
 *
 * They go in order of due time. A refused one lets the later ones have their turn; once none is left, the refused ones
 * are tried again when the state changes or a second of game time has passed. See
 * tet/docs/game-time.md#scheduled-events.
 */
class ScheduledEvents {
  public:
    /// The event of `game` in `state` to try at `game_time`, if any. `revision` differs after every change of the state.
    template <class Game>
    std::optional<Due> next(const Game& game, const typename Game::State& state, std::uint32_t game_time,
                            std::uint32_t revision) {
        const auto due = game.due(state, game_time, m_refused);

        // Game time that went back, after a pause learned late, wraps to a long wait passed.
        if (due || !m_refused.code || (revision == m_revision && game_time - m_tried < retry_ms))
            return due;

        reset();
        return game.due(state, game_time);
    }

    /// Whether the event `due` that `next` gave was applied; one refused for any reason lets the later ones pass.
    void tried(Due due, bool applied, std::uint32_t game_time, std::uint32_t revision) {
        if (applied)
            return reset();

        // A change of the state while the later events have their turns gives the refused ones theirs right after.
        if (!m_refused.code)
            m_revision = revision;

        m_refused = due;
        m_tried = game_time;
    }

    void reset() {
        *this = {};
    }

  private:
    static constexpr std::uint32_t retry_ms = 1000;

    Due m_refused{}; ///< The event refused last, if any.
    std::uint32_t m_tried = 0;
    std::uint32_t m_revision = 0;
};

} // namespace bricks::tet::bayou
