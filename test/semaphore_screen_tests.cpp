#include "../devices/semaphore/screen.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

/// 12 colours as screen.js writes them, LED `lit` in `colour` and the rest dark.
std::string array(std::size_t lit, const std::string& colour) {
    std::string out = "[";

    for (std::size_t i = 0; i < 12; ++i)
        out += std::string(i ? "," : "") + "\"" + (i == lit ? colour : "#000000") + "\"";

    return out + "]";
}

} // namespace

using namespace bricks::tet::semaphore;

int main() {
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};

    // A colour for each LED, LED 0 first, in either case and with spaces.
    Leds expected{};
    expected[3] = mixed;
    require(decode_leds(array(3, "#12ab0C")) == expected);
    require(decode_leds(" [ \"#000000\" ,\"#000000\",\"#000000\",\n\"#12AB0c\""
                        ",\"#000000\",\"#000000\",\"#000000\",\"#000000\",\"#000000\",\"#000000\",\"#000000\",\"#000000\" ] ") ==
            expected);

    // Plain text, no render, and anything that is not 12 colours: dark.
    require(decode_leds("charge=360 beam=0") == Leds{});
    require(decode_leds(std::nullopt) == Leds{});
    require(decode_leds(R"(["#ffffff"])") == Leds{});
    require(decode_leds(array(0, "#ffffff") + "x") == Leds{});
    require(decode_leds(array(0, "#fffffg")) == Leds{});
    require(decode_leds(array(0, "ffffff")) == Leds{});
    require(decode_leds(array(0, "#fff")) == Leds{});
    require(decode_leds(array(0, "#ffffff").replace(1, 10, "\"#ffffff\",\"#ffffff\",")) == Leds{});
    require(decode_leds("[") == Leds{});

    // The game's colours are dimmed to `level`; the root's glow, a hard error, its flash as it becomes the root and the
    // organizer's blink go over them, in that order.
    Leds game{};
    game[0] = Colour{._red = 255, ._green = 128};
    Leds dimmed{};
    dimmed[0] = Colour{._red = level, ._green = 128 * level / 255};
    require(shown(game, {}, 0) == dimmed);

    const auto all = [](Colour colour) {
        Leds out;
        out.fill(colour);
        return out;
    };
    Indications in{._root = true};
    require(shown(game, in, 0) == all({0, 0, root_level}));
    in._error = true;
    require(shown(game, in, 0) == all({level, 0, 0}));
    in._confirm_until_ms = 2000;
    require(shown(game, in, 0) == all({0, 0, level}));
    require(shown(game, in, phase_ms) == Leds{});
    in._blink_until_ms = 5000;
    require(shown(game, in, 0) == all({level, level, level}));
    require(shown(game, in, 5000) == all({level, 0, 0}));
}
