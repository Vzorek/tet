#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bricks::tet::robodeck {

/// The deck's buttons, by the names its device adapters know: the Saturn's BOOT button, then the D-pad module's.
inline constexpr std::array<std::string_view, 5> buttons{"boot", "up", "down", "left", "right"};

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

namespace detail {

class Reader {
  public:
    explicit Reader(std::string_view text) : m_text(text) {}

    void skip_space() {
        while (m_at < m_text.size() && (m_text[m_at] == ' ' || m_text[m_at] == '\t' || m_text[m_at] == '\r' ||
                                        m_text[m_at] == '\n'))
            ++m_at;
    }

    bool take(char wanted) {
        skip_space();

        if (m_at >= m_text.size() || m_text[m_at] != wanted)
            return false;

        ++m_at;
        return true;
    }

    /// A string without escapes; nothing if there is none here.
    std::optional<std::string_view> string() {
        if (!take('"'))
            return std::nullopt;

        const auto end = m_text.find_first_of("\"\\", m_at);

        if (end == std::string_view::npos || m_text[end] != '"')
            return std::nullopt;

        const auto out = m_text.substr(m_at, end - m_at);
        m_at = end + 1;
        return out;
    }

    bool done() {
        skip_space();
        return m_at == m_text.size();
    }

  private:
    std::string_view m_text;
    std::size_t m_at = 0;
};

inline std::optional<std::uint8_t> hex_byte(std::string_view digits) {
    std::uint8_t out = 0;

    for (const char digit : digits) {
        out <<= 4;

        if (digit >= '0' && digit <= '9')
            out |= digit - '0';
        else if (digit >= 'a' && digit <= 'f')
            out |= digit - 'a' + 10;
        else if (digit >= 'A' && digit <= 'F')
            out |= digit - 'A' + 10;
        else
            return std::nullopt;
    }

    return out;
}

/// 1 to 16 colours, 6 hex digits (`rrggbb`) each; the count of them, or nothing.
inline std::optional<std::size_t> palette(std::string_view text, std::array<Colour, Screen::colours>& out) {
    if (text.empty() || text.size() % 6 != 0 || text.size() / 6 > Screen::colours)
        return std::nullopt;

    for (std::size_t i = 0; i < text.size() / 6; ++i) {
        const auto red = hex_byte(text.substr(6 * i, 2));
        const auto green = hex_byte(text.substr(6 * i + 2, 2));
        const auto blue = hex_byte(text.substr(6 * i + 4, 2));

        if (!red || !green || !blue)
            return std::nullopt;

        out[i] = Colour{._red = *red, ._green = *green, ._blue = *blue};
    }

    return text.size() / 6;
}

/// Runs of one colour, row by row from the top left: a count (decimal, 1 to 4096, without leading zeros; none for 1),
/// then the colour's letter, `a` for the palette's first to `p` for its sixteenth. Exactly 4096 pixels.
inline bool pixels(std::string_view text, std::size_t colours, std::array<std::uint8_t, Screen::side * Screen::side>& out) {
    std::size_t at = 0;
    std::size_t count = 0;
    bool counted = false;

    for (const char c : text) {
        if (c >= '0' && c <= '9') {
            if (!counted && c == '0')
                return false;

            counted = true;
            count = count * 10 + static_cast<std::size_t>(c - '0');

            if (count > out.size())
                return false;

            continue;
        }

        if (c < 'a' || static_cast<std::size_t>(c - 'a') >= colours)
            return false;

        const auto run = counted ? count : 1;

        if (run > out.size() - at)
            return false;

        for (std::size_t i = 0; i < run; ++i)
            out[at++] = static_cast<std::uint8_t>(c - 'a');

        count = 0;
        counted = false;
    }

    return !counted && at == out.size();
}

} // namespace detail

/**
 * What a render shows (docs/screens.md): `{"palette": ..., "pixels": ...}`, the palette 6 hex digits (`rrggbb`) for each
 * of 1 to 16 colours, the pixels runs of a palette letter (`detail::pixels`). Without `palette`, only black; without
 * `pixels`, the palette's first colour everywhere. Text that is not an object, and no render at all, are dark. False,
 * with `out` unspecified, for anything else.
 */
inline bool decode_screen(const std::optional<std::string_view>& text, Screen& out) {
    out = Screen{};

    if (!text)
        return true;

    detail::Reader in(*text);

    if (!in.take('{'))
        return true;

    if (in.take('}'))
        return in.done();

    std::optional<std::string_view> palette;
    std::optional<std::string_view> pixels;

    do {
        const auto key = in.string();

        if (!key || !in.take(':'))
            return false;

        const auto value = in.string();
        auto& slot = *key == "palette" ? palette : pixels;

        if (!value || (*key != "palette" && *key != "pixels") || slot)
            return false;

        slot = value;
    } while (in.take(','));

    if (!in.take('}') || !in.done())
        return false;

    std::size_t colours = 1;

    if (palette) {
        const auto count = detail::palette(*palette, out._palette);

        if (!count)
            return false;

        colours = *count;
    }

    return !pixels || detail::pixels(*pixels, colours, out._pixels);
}

} // namespace bricks::tet::robodeck
