#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bricks::tet::logic2 {

/// The board's buttons, by the names its device adapters know: the left cross, then the right one.
inline constexpr std::array<std::string_view, 10> buttons{"left_up",  "left_down",  "left_left",  "left_right",
                                                          "left_enter", "right_up", "right_down", "right_left",
                                                          "right_right", "right_enter"};

struct Colour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;

    bool operator==(const Colour&) const = default;
};

/// Each LED's colour, in the order of its strip's wiring: the 5 LEDs on top, and the 10×10 below them.
struct Screen {
    std::array<Colour, 5> _status{};
    std::array<Colour, 100> _display{};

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

/// `rrggbb`.
inline std::optional<Colour> colour(std::string_view digits) {
    const auto red = hex_byte(digits.substr(0, 2));
    const auto green = hex_byte(digits.substr(2, 2));
    const auto blue = hex_byte(digits.substr(4, 2));

    if (!red || !green || !blue)
        return std::nullopt;

    return Colour{._red = *red, ._green = *green, ._blue = *blue};
}

/// A strip from `#rrggbb`, for all its LEDs, or from `rrggbb` for each LED in turn; false for anything else.
template <std::size_t Count> bool strip(std::string_view text, std::array<Colour, Count>& out) {
    if (text.size() == 7 && text[0] == '#') {
        const auto all = colour(text.substr(1));

        if (all)
            out.fill(*all);

        return all.has_value();
    }

    if (text.size() != 6 * Count)
        return false;

    for (std::size_t i = 0; i < Count; ++i) {
        const auto one = colour(text.substr(6 * i, 6));

        if (!one)
            return false;

        out[i] = *one;
    }

    return true;
}

} // namespace detail

/**
 * What a render shows (docs/screens.md): `{"status": ..., "display": ...}`, each `#rrggbb` for the whole strip or 6 hex
 * digits for each of its LEDs in wiring order (5 and 100); either key left out for dark. Text that is not an object,
 * and no render at all, are dark too. Nothing for anything else.
 */
inline std::optional<Screen> decode_screen(const std::optional<std::string_view>& text) {
    if (!text)
        return Screen{};

    detail::Reader in(*text);

    if (!in.take('{'))
        return Screen{};

    Screen out;
    bool seen[2] = {false, false};

    if (in.take('}'))
        return in.done() ? std::optional(out) : std::nullopt;

    do {
        const auto key = in.string();

        if (!key || !in.take(':'))
            return std::nullopt;

        const auto value = in.string();
        const int index = *key == "status" ? 0 : *key == "display" ? 1 : -1;

        if (!value || index < 0 || seen[index])
            return std::nullopt;

        seen[index] = true;

        if (!(index == 0 ? detail::strip(*value, out._status) : detail::strip(*value, out._display)))
            return std::nullopt;
    } while (in.take(','));

    if (!in.take('}') || !in.done())
        return std::nullopt;

    return out;
}

} // namespace bricks::tet::logic2
