#include "../devices/logic/screen.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include <string>
#include <vector>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::logic;

int main() {
    const Colour red{._red = 0xff};
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};
    constexpr double none = std::numeric_limits<double>::quiet_NaN();

    // What the render set: an LED of either strip, all of one; what it does not set stays, a call out of range does
    // nothing.
    Picture picture;
    require(picture == Picture{});
    picture.fill_display(0x12ab0c);
    picture.set_display(3, 1, 0xff0000);
    picture.set_status(4, 0xff0000);
    require(picture._display[13] == red && picture._display[12] == mixed && picture._display[99] == mixed);
    require(picture._status[4] == red && picture._status[0] == Colour{});
    const auto before = picture;
    picture.set_display(10, 0, 0xffffff);
    picture.set_display(0, -1, 0xffffff);
    picture.set_status(5, 0xffffff);
    picture.set_status(0, 0x1000000);
    picture.fill_status(none);
    require(picture == before);
    picture.fill_status(0xff0000);
    require(std::ranges::all_of(picture._status, [&](Colour c) { return c == red; }));

    // The held tone: cut to 50 to 10000 Hz, 0 none; the volume 0 to 100, 100 when left out.
    picture.set_tone(440, none);
    require(picture._hz == 440 && picture._volume == 100);
    picture.set_tone(20, 30);
    require(picture._hz == Tone::min_hz && picture._volume == 30);
    picture.set_tone(20000, 300);
    require(picture._hz == Tone::max_hz && picture._volume == 100);
    picture.set_tone(0, none);
    require(picture._hz == 0);

    // The melody: each tone in turn by the clock it is given, rests silent, then done.
    Melody melody;
    require(!melody.busy() && melody.at(0) == Melody::Step{});
    const std::vector<Tone> tune{{440, 100}, {0, 50}, {880, 0}, {660, 30}};
    melody.play(tune, 1000);
    require(melody.busy());
    require((melody.at(1000) == Melody::Step{._hz = 440, ._until_ms = 1100}));
    require((melody.at(1099) == Melody::Step{._hz = 440, ._until_ms = 1100}));
    require((melody.at(1100) == Melody::Step{._hz = 0, ._until_ms = 1150}));
    require((melody.at(1150) == Melody::Step{._hz = 660, ._until_ms = 1180})); // A tone of 0 ms is skipped.
    require(melody.at(1180) == Melody::Step{} && !melody.busy());

    // A late call skips what has ended and keeps the times the tones had.
    melody.play(tune, 0);
    require((melody.at(160) == Melody::Step{._hz = 660, ._until_ms = 180}));
    melody.play(tune, 0);
    require(melody.at(500) == Melody::Step{} && !melody.busy());

    // A new sequence replaces the one playing, from its start.
    melody.play(tune, 0);
    require(melody.at(10)._hz == 440);
    melody.play(cue_tones("beep"), 20);
    require((melody.at(20) == Melody::Step{._hz = 4000, ._until_ms = 100}));
    melody.play({}, 30);
    require(melody.at(30) == Melody::Step{} && !melody.busy());

    // The board's own sounds differ from every cue. Cues stay near the v2.1 piezo's 4 kHz resonance; the hard error's
    // tone is below all of them.
    for (const auto& name : cues) {
        const auto tones = cue_tones(name);

        for (const auto tone : tones)
            require(tone._hz == 0 || (tone._hz >= 3000 && tone._hz <= 4800 && tone._hz > hard_error_tones[0]._hz));

        require(!std::equal(tones.begin(), tones.end(), locate_tones.begin(), locate_tones.end()));
        require(!std::equal(tones.begin(), tones.end(), hard_error_tones.begin(), hard_error_tones.end()));
    }

    std::cout << "logic screen tests passed\n";
}
