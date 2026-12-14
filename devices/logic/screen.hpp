#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bricks/tet/hardware.hpp"

namespace bricks::tet::logic {

using bricks::tet::render_colour;
using bricks::tet::render_index;
using bricks::tet::RenderColour;

struct Colour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;

    bool operator==(const Colour&) const = default;
};

/// A tone of the buzzer: `_hz` 0 is a rest.
struct Tone {
    std::uint16_t _hz = 0;
    std::uint16_t _ms = 0;

    bool operator==(const Tone&) const = default;

    static constexpr std::uint16_t min_hz = 50;
    static constexpr std::uint16_t max_hz = 10'000;
    static constexpr std::uint16_t max_ms = 5'000;
};

/// The rg_box's cues (docs/screens.md). Each is a few tones from 3 to 4.8 kHz, around the 4 kHz resonance of v2.1's
/// piezo, a Murata PKLCS1212E4001 (docs/devices.md); told apart by pitch, rise or fall, and rhythm.
inline constexpr std::array<std::string_view, 5> cues{"accept", "beep", "drop", "error", "points"};

namespace detail {

inline constexpr std::array<Tone, 2> accept{{{3500, 60}, {4500, 90}}};
inline constexpr std::array<Tone, 1> beep{{{4000, 80}}};
inline constexpr std::array<Tone, 2> drop{{{4500, 80}, {3200, 140}}};
inline constexpr std::array<Tone, 3> error{{{3000, 150}, {0, 60}, {3000, 150}}};
inline constexpr std::array<Tone, 4> points{{{3200, 60}, {3600, 60}, {4000, 60}, {4800, 160}}};
inline constexpr std::array<Tone, 5> locate{{{4000, 40}, {0, 60}, {4000, 40}, {0, 60}, {4000, 40}}};
inline constexpr std::array<Tone, 1> hard_error{{{2800, 600}}};

} // namespace detail

/// The tones of cue `name`; none for a name that is not one of `cues`.
inline std::span<const Tone> cue_tones(std::string_view name) {
    if (name == "accept")
        return detail::accept;
    if (name == "beep")
        return detail::beep;
    if (name == "drop")
        return detail::drop;
    if (name == "error")
        return detail::error;
    if (name == "points")
        return detail::points;

    return {};
}

/// When the organizer looks for the board: three short chirps at the resonance, the loudest it can, unlike any cue.
inline constexpr std::span<const Tone> locate_tones = detail::locate;
/// When the game stops on a hard error: one long tone, lower than any cue.
inline constexpr std::span<const Tone> hard_error_tones = detail::hard_error;

/**
 * What the game set through its render API (docs/screens.md#the-logic-boards): each LED's colour, in the order of its
 * strip's wiring, the 5 LEDs on top and the 10×10 below them, and the tone it holds. What a render does not set stays;
 * a call out of range does nothing.
 */
struct Picture {
    static constexpr std::size_t side = 10;

    std::array<Colour, 5> _status{};
    std::array<Colour, side * side> _display{};
    std::uint16_t _hz = 0;      ///< The tone held, 0 for none.
    std::uint8_t _volume = 100; ///< Its volume, 0 to 100.

    bool operator==(const Picture&) const = default;

    /// `display.set(x, y, colour)`: column `x` from the left, row `y` from the top.
    void set_display(double x, double y, double colour) {
        const auto column = render_index(x, side), row = render_index(y, side);
        const auto c = render_colour(colour);

        if (column && row && c)
            _display[*row * side + *column] = of(*c);
    }

    void fill_display(double colour) {
        if (const auto c = render_colour(colour))
            _display.fill(of(*c));
    }

    /// `status.set(i, colour)`: LED `i` from the left.
    void set_status(double index, double colour) {
        const auto i = render_index(index, _status.size());
        const auto c = render_colour(colour);

        if (i && c)
            _status[*i] = of(*c);
    }

    void fill_status(double colour) {
        if (const auto c = render_colour(colour))
            _status.fill(of(*c));
    }

    /**
     * `buzzer.setTone(hz, volume)`: holds a tone from 50 to 10000 Hz, cut to them, until the next; 0 Hz is none. The
     * volume is 0 to 100, cut to them, 100 when left out.
     */
    void set_tone(double hz, double volume) {
        if (!(hz > 0)) {
            _hz = 0;
            return;
        }

        _hz = static_cast<std::uint16_t>(hz < Tone::min_hz ? Tone::min_hz : hz > Tone::max_hz ? Tone::max_hz : hz);
        _volume = volume != volume ? 100 : volume < 0 ? 0 : volume > 100 ? 100 : static_cast<std::uint8_t>(volume);
    }

    static Colour of(RenderColour colour) {
        return Colour{._red = colour._red, ._green = colour._green, ._blue = colour._blue};
    }
};

/**
 * Plays one sequence of tones at a time, by the clock it is given; a new sequence replaces the one playing. Holds no
 * hardware: its owner sets the buzzer to `hz` and asks again at `until_ms`.
 */
class Melody {
  public:
    struct Step {
        std::uint16_t _hz = 0;                ///< 0: silent.
        std::optional<std::uint64_t> _until_ms; ///< When the step ends; nothing once the sequence is done.

        bool operator==(const Step&) const = default;
    };

    void play(std::span<const Tone> tones, std::uint64_t now_ms) {
        m_tones.assign(tones.begin(), tones.end());
        m_next = 0;
        m_until_ms = now_ms;
    }

    void stop() {
        m_tones.clear();
        m_next = 0;
    }

    /// What sounds at `now_ms`. Each tone keeps the time `play` gave it: a late call skips the tones that have ended.
    Step at(std::uint64_t now_ms) {
        while (m_next < m_tones.size() && now_ms >= m_until_ms) {
            m_until_ms += m_tones[m_next]._ms;
            ++m_next;
        }

        if (now_ms >= m_until_ms || m_next == 0) {
            stop();
            return {};
        }

        return {._hz = m_tones[m_next - 1]._hz, ._until_ms = m_until_ms};
    }

    bool busy() const {
        return !m_tones.empty();
    }

  private:
    std::vector<Tone> m_tones;
    std::size_t m_next = 0;
    std::uint64_t m_until_ms = 0;
};

} // namespace bricks::tet::logic
