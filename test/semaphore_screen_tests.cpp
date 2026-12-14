#include "../devices/semaphore/screen.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::semaphore;

int main() {
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};

    // What the render set through `leds`: one LED, all of them; what it does not set stays, and a call out of range
    // does nothing.
    Picture picture;
    picture.set(3, 0x12ab0c);
    Leds expected{};
    expected[3] = mixed;
    require(picture._leds == expected);
    picture.set(12, 0xffffff);
    picture.set(-1, 0xffffff);
    picture.set(2.5, 0xffffff);
    picture.set(0, 0x1000000);
    picture.set(0, -1);
    require(picture._leds == expected);
    picture.fill(0x0000ff);
    Leds blue{};
    blue.fill(Colour{._blue = 255});
    require(picture._leds == blue);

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
