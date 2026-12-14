#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <cmath>

#include "bricks/tet/hardware.hpp"

namespace bricks::tet::robodeck {

using bricks::tet::render_colour;
using bricks::tet::RenderColour;

struct Colour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;

    bool operator==(const Colour&) const = default;
};

/// The 64×64 panel as a picture of at most 16 colours: each pixel the index of its colour in `_palette`.
struct Screen {
    static constexpr std::size_t side = 64;
    static constexpr std::size_t colours = 16;

    std::array<Colour, colours> _palette{};
    /// Row by row from the top left: pixel `y * 64 + x`.
    std::array<std::uint8_t, side * side> _pixels{};

    Colour at(std::size_t x, std::size_t y) const {
        return _palette[_pixels[y * side + x]];
    }

    bool operator==(const Screen&) const = default;
};

/**
 * What the game set on the panel through its render API (docs/screens.md#the-robodeck): `panel.set(x, y, colour)`,
 * `panel.rect(x, y, w, h, colour)` and `panel.fill(colour)`, each colour 0xrrggbb. At most `Screen::colours` colours at
 * once, black among them: a colour past them, while every one is in use, is drawn as the nearest. What a render does not
 * set stays; a call out of range does nothing, and the part of a rectangle off the panel is left out.
 */
class Picture {
  public:
    const Screen& screen() const {
        return m_screen;
    }

    /// Raised by every change, so that the hardware sends a picture only when it changed.
    std::uint32_t version() const {
        return m_version;
    }

    void set(double x, double y, double colour) {
        rect(x, y, 1, 1, colour);
    }

    void rect(double x, double y, double w, double h, double colour) {
        const auto c = render_colour(colour);

        if (!c || x != x || y != y || w != w || h != h)
            return;

        const auto from = [](double v) { return v < 0 ? 0.0 : v > Screen::side ? double(Screen::side) : std::floor(v); };
        const auto left = from(x), top = from(y), right = from(x + w), bottom = from(y + h);

        if (left >= right || top >= bottom)
            return;

        const auto index = slot(of(*c));

        for (auto row = static_cast<std::size_t>(top); row < bottom; ++row)
            for (auto column = static_cast<std::size_t>(left); column < right; ++column)
                m_screen._pixels[row * Screen::side + column] = index;

        ++m_version;
    }

    void fill(double colour) {
        if (const auto c = render_colour(colour)) {
            m_screen = Screen{};
            m_screen._palette[0] = of(*c);
            m_used = 1;
            ++m_version;
        }
    }

    /// A run ends or begins: all black.
    void clear() {
        m_screen = Screen{};
        m_used = 1;
        ++m_version;
    }

  private:
    Screen m_screen;
    std::size_t m_used = 1; ///< Palette entries in use; the first is black at first.
    std::uint32_t m_version = 0;

    static Colour of(RenderColour colour) {
        return Colour{._red = colour._red, ._green = colour._green, ._blue = colour._blue};
    }

    /// The palette entry of `colour`: its own, a new one, a freed one, or else the nearest.
    std::uint8_t slot(Colour colour) {
        for (std::size_t i = 0; i < m_used; ++i)
            if (m_screen._palette[i] == colour)
                return static_cast<std::uint8_t>(i);

        // Entries no pixel uses any more are freed, keeping the indices of those in use.
        if (m_used == Screen::colours) {
            std::array<bool, Screen::colours> used{};

            for (const auto pixel : m_screen._pixels)
                used[pixel] = true;

            for (std::size_t i = 0; i < Screen::colours; ++i)
                if (!used[i]) {
                    m_screen._palette[i] = colour;
                    return static_cast<std::uint8_t>(i);
                }

            std::size_t nearest = 0;
            int best = 0x7fffffff;

            for (std::size_t i = 0; i < Screen::colours; ++i) {
                const auto& p = m_screen._palette[i];
                const int dr = p._red - colour._red, dg = p._green - colour._green, db = p._blue - colour._blue;

                if (const auto d = dr * dr + dg * dg + db * db; d < best) {
                    best = d;
                    nearest = i;
                }
            }

            return static_cast<std::uint8_t>(nearest);
        }

        m_screen._palette[m_used] = colour;
        return static_cast<std::uint8_t>(m_used++);
    }
};

} // namespace bricks::tet::robodeck
