#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "bricks/tet/hardware.hpp"

namespace bricks::tet::semaphore {

using bricks::tet::render_colour;
using bricks::tet::render_index;
using bricks::tet::RenderColour;

struct Colour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;

    bool operator==(const Colour&) const = default;
};

/// The semaphore's 12 LEDs, in the order of their wiring.
using Leds = std::array<Colour, 12>;

/**
 * What the game set on the LEDs through its render API (docs/screens.md): `leds.set(i, colour)` one, `leds.fill(colour)`
 * all, each colour 0xrrggbb. What a render does not set stays; a call out of range does nothing.
 */
struct Picture {
    Leds _leds{};

    void set(double index, double colour) {
        const auto i = render_index(index, _leds.size());
        const auto c = render_colour(colour);

        if (i && c)
            _leds[*i] = of(*c);
    }

    void fill(double colour) {
        if (const auto c = render_colour(colour))
            _leds.fill(of(*c));
    }

    static Colour of(RenderColour colour) {
        return Colour{._red = colour._red, ._green = colour._green, ._blue = colour._blue};
    }
};

/// What goes over the game's colours, by priority (docs/devices.md#one-of-them-is-the-root).
struct Indications {
    std::uint64_t _blink_until_ms = 0;   ///< The organizer looks for the device: white flashes.
    std::uint64_t _confirm_until_ms = 0; ///< It has just become the root: blue flashes.
    bool _error = false;                 ///< A hard error stopped the game: red.
    bool _root = false;                  ///< It is the root: a dim blue glow.
};

/// Of 255: as 12 LEDs at full white take more than a board has.
inline constexpr std::uint8_t level = 32;
/// A glow that a board can keep up all game.
inline constexpr std::uint8_t root_level = 8;
inline constexpr std::uint64_t phase_ms = 250;

/**
 * What the LEDs show at `now_ms`, dimmed: the blink, else the root's flash, else a hard error, else the root's glow, each
 * on all 12; else the game's colours, scaled to at most `level`.
 */
inline Leds shown(const Leds& game, const Indications& indications, std::uint64_t now_ms) {
    const bool lit = now_ms / phase_ms % 2 == 0;
    const auto all = [](Colour colour) {
        Leds out;
        out.fill(colour);
        return out;
    };

    if (now_ms < indications._blink_until_ms)
        return all(lit ? Colour{level, level, level} : Colour{});

    if (now_ms < indications._confirm_until_ms)
        return all(lit ? Colour{0, 0, level} : Colour{});

    if (indications._error)
        return all(Colour{level, 0, 0});

    if (indications._root)
        return all(Colour{0, 0, root_level});

    Leds out;
    const auto dim = [](std::uint8_t value) { return static_cast<std::uint8_t>(value * level / 255); };

    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = Colour{dim(game[i]._red), dim(game[i]._green), dim(game[i]._blue)};

    return out;
}

} // namespace bricks::tet::semaphore
