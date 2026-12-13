#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bricks::tet::semaphore {

struct Colour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;

    bool operator==(const Colour&) const = default;
};

/// The semaphore's 12 LEDs, in the order of their wiring.
using Leds = std::array<Colour, 12>;

namespace detail {

inline std::optional<std::uint8_t> hex_digit(char digit) {
    if (digit >= '0' && digit <= '9')
        return digit - '0';

    if (digit >= 'a' && digit <= 'f')
        return digit - 'a' + 10;

    if (digit >= 'A' && digit <= 'F')
        return digit - 'A' + 10;

    return std::nullopt;
}

inline void skip_space(std::string_view text, std::size_t& at) {
    while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t'))
        ++at;
}

/// `"#rrggbb"` at `text[at]`, after spaces; moves `at` past it.
inline std::optional<Colour> colour(std::string_view text, std::size_t& at) {
    skip_space(text, at);

    if (text.size() - at < 9 || text.substr(at, 2) != "\"#" || text[at + 8] != '"')
        return std::nullopt;

    std::array<std::uint8_t, 3> bytes{};

    for (std::size_t i = 0; i < 6; ++i) {
        const auto digit = hex_digit(text[at + 2 + i]);

        if (!digit)
            return std::nullopt;

        bytes[i / 2] = static_cast<std::uint8_t>(bytes[i / 2] << 4 | *digit);
    }

    at += 9;
    return Colour{._red = bytes[0], ._green = bytes[1], ._blue = bytes[2]};
}

} // namespace detail

/**
 * What a render shows on the LEDs (docs/screens.md): a JSON array of 12 `"#rrggbb"`, LED 0 first. Plain text, no render,
 * and anything else, such as 11 colours, are dark.
 */
inline Leds decode_leds(const std::optional<std::string_view>& text) {
    if (!text)
        return {};

    Leds out;
    std::size_t at = 0;
    detail::skip_space(*text, at);

    if (at == text->size() || (*text)[at++] != '[')
        return {};

    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto colour = detail::colour(*text, at);
        detail::skip_space(*text, at);

        if (!colour || at == text->size() || (*text)[at++] != (i + 1 < out.size() ? ',' : ']'))
            return {};

        out[i] = *colour;
    }

    detail::skip_space(*text, at);
    return at == text->size() ? out : Leds{};
}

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
