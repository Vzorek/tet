#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

/// A tone of the buzzer: `_hz` 0 is a rest.
struct Tone {
    std::uint16_t _hz = 0;
    std::uint16_t _ms = 0;

    bool operator==(const Tone&) const = default;

    static constexpr std::uint16_t min_hz = 50;
    static constexpr std::uint16_t max_hz = 10'000;
    static constexpr std::uint16_t max_ms = 5'000;
};

/// What a render asks the buzzer to play once, until `_cue`, `_tones` or `_id` changes: one of `cues`, or tones of its
/// own. All empty: nothing.
struct Sound {
    std::string _cue;
    std::vector<Tone> _tones;
    std::string _id;

    bool operator==(const Sound&) const = default;

    bool empty() const {
        return _id.empty();
    }

    static constexpr std::size_t max_tones = 16;
    static constexpr std::size_t max_id = 64;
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

/// The tones of `sound`: its cue's, or its own.
inline std::span<const Tone> sound_tones(const Sound& sound) {
    return sound._cue.empty() ? std::span<const Tone>(sound._tones) : cue_tones(sound._cue);
}

/// When the organizer looks for the board: three short chirps at the resonance, the loudest it can, unlike any cue.
inline constexpr std::span<const Tone> locate_tones = detail::locate;
/// When the game stops on a hard error: one long tone, lower than any cue.
inline constexpr std::span<const Tone> hard_error_tones = detail::hard_error;

/// Each LED's colour, in the order of its strip's wiring: the 5 LEDs on top, and the 10×10 below them; and the sound.
struct Screen {
    std::array<Colour, 5> _status{};
    std::array<Colour, 100> _display{};
    Sound _sound;

    bool operator==(const Screen&) const = default;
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

    /// A whole number from 0 to `max`, without sign, fraction or exponent; nothing for anything else.
    std::optional<std::uint32_t> number(std::uint32_t max) {
        skip_space();
        const auto begin = m_at;
        std::uint64_t out = 0;

        while (m_at < m_text.size() && m_text[m_at] >= '0' && m_text[m_at] <= '9' && out <= max) {
            out = out * 10 + (m_text[m_at] - '0');
            ++m_at;
        }

        if (m_at == begin || out > max)
            return std::nullopt;

        return static_cast<std::uint32_t>(out);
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

/// `[[hz, ms], ...]`: at most `Sound::max_tones`, each `hz` 0 or from `Tone::min_hz` to `Tone::max_hz`.
inline std::optional<std::vector<Tone>> tones(Reader& in) {
    std::vector<Tone> out;

    if (!in.take('['))
        return std::nullopt;

    if (in.take(']'))
        return out;

    do {
        if (!in.take('['))
            return std::nullopt;

        const auto hz = in.number(Tone::max_hz);

        if (!hz || (*hz != 0 && *hz < Tone::min_hz) || !in.take(','))
            return std::nullopt;

        const auto ms = in.number(Tone::max_ms);

        if (!ms || !in.take(']') || out.size() == Sound::max_tones)
            return std::nullopt;

        out.push_back({._hz = static_cast<std::uint16_t>(*hz), ._ms = static_cast<std::uint16_t>(*ms)});
    } while (in.take(','));

    if (!in.take(']'))
        return std::nullopt;

    return out;
}

/// `{"cue": ..., "id": ...}` or `{"tones": ..., "id": ...}`, in any order; the id from 1 to `Sound::max_id` bytes.
inline std::optional<Sound> sound(Reader& in) {
    Sound out;
    bool seen[3] = {false, false, false};

    if (!in.take('{'))
        return std::nullopt;

    do {
        const auto key = in.string();

        if (!key || !in.take(':'))
            return std::nullopt;

        const int index = *key == "cue" ? 0 : *key == "tones" ? 1 : *key == "id" ? 2 : -1;

        if (index < 0 || seen[index])
            return std::nullopt;

        seen[index] = true;

        if (index == 1) {
            auto list = tones(in);

            if (!list)
                return std::nullopt;

            out._tones = std::move(*list);
            continue;
        }

        const auto value = in.string();

        if (!value)
            return std::nullopt;

        (index == 0 ? out._cue : out._id) = std::string(*value);
    } while (in.take(','));

    if (!in.take('}') || seen[0] == seen[1] || out._id.empty() || out._id.size() > Sound::max_id)
        return std::nullopt;

    if (seen[0] && cue_tones(out._cue).empty())
        return std::nullopt;

    return out;
}

} // namespace detail

/**
 * What a render shows (docs/screens.md): `{"status": ..., "display": ..., "sound": ...}`, each strip `#rrggbb` for the
 * whole strip or 6 hex digits for each of its LEDs in wiring order (5 and 100), left out for dark; `sound` as
 * `detail::sound` reads it, left out for none. Text that is not an object, and no render at all, are dark and silent
 * too. Nothing for anything else.
 */
inline std::optional<Screen> decode_screen(const std::optional<std::string_view>& text) {
    if (!text)
        return Screen{};

    detail::Reader in(*text);

    if (!in.take('{'))
        return Screen{};

    Screen out;
    bool seen[3] = {false, false, false};

    if (in.take('}'))
        return in.done() ? std::optional(out) : std::nullopt;

    do {
        const auto key = in.string();

        if (!key || !in.take(':'))
            return std::nullopt;

        const int index = *key == "status" ? 0 : *key == "display" ? 1 : *key == "sound" ? 2 : -1;

        if (index < 0 || seen[index])
            return std::nullopt;

        seen[index] = true;

        if (index == 2) {
            auto sound = detail::sound(in);

            if (!sound)
                return std::nullopt;

            out._sound = std::move(*sound);
            continue;
        }

        const auto value = in.string();

        if (!value || !(index == 0 ? detail::strip(*value, out._status) : detail::strip(*value, out._display)))
            return std::nullopt;
    } while (in.take(','));

    if (!in.take('}') || !in.done())
        return std::nullopt;

    return out;
}

} // namespace bricks::tet::logic2
