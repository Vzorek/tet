#include "../devices/logic2/screen.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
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

using namespace bricks::tet::logic2;

int main() {
    const auto filled = [](Colour colour) {
        Screen out;
        out._status.fill(colour);
        out._display.fill(colour);
        return out;
    };
    const Colour red{._red = 0xff};
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};

    // One colour for each whole strip, as JSON.stringify writes it, in either order and with spaces.
    Screen both;
    both._status.fill(red);
    both._display.fill(mixed);
    require(decode_screen(R"({"status":"#ff0000","display":"#12AB0c"})") == both);
    require(decode_screen(" { \"display\" : \"#12ab0C\" ,\n\"status\": \"#FF0000\" } ") == both);

    // A colour for each LED, in wiring order: the status strip's third, the 10×10's LED 42 (row 4, column 2).
    std::string status(30, '0');
    status.replace(12, 6, "ff0000");
    std::string display(600, '0');
    display.replace(6 * 42, 6, "12ab0c");
    const auto each = decode_screen("{\"status\":\"" + status + "\",\"display\":\"" + display + "\"}");
    require(each.has_value());
    Screen expected;
    expected._status[2] = red;
    expected._display[42] = mixed;
    require(*each == expected);
    require(decode_screen("{\"display\":\"" + std::string(600, 'f') + "\"}")->_display ==
            filled(Colour{._red = 0xff, ._green = 0xff, ._blue = 0xff})._display);

    // A strip left out, an empty object, plain text and no render: dark.
    require(decode_screen(R"({"display":"#0000ff"})") == [&] {
        Screen out;
        out._display.fill(Colour{._blue = 0xff});
        return out;
    }());
    require(decode_screen("{}") == Screen{});
    require(decode_screen("Waiting") == Screen{});
    require(decode_screen(std::nullopt) == Screen{});

    // Anything else is refused, wrong sizes included.
    for (const std::string& text : {std::string(R"({"status":"#ff000"})"), std::string(R"({"status":"ff0000"})"),
                                   std::string(R"({"status":"#gg0000"})"),
                                   std::string(R"({"status":"#ff0000","status":"#ff0000"})"),
                                   std::string(R"({"colour":"#ff0000"})"), std::string(R"({"status":1})"),
                                   std::string(R"({"status":"#ff0000",})"), std::string(R"({"status":"#ff0000"} x)"),
                                   std::string(R"({"status":"#ff0000")"), std::string(R"({"st\"atus":"#ff0000"})"),
                                   std::string("{"), "{\"status\":\"" + std::string(24, '0') + "\"}",
                                   "{\"status\":\"" + std::string(36, '0') + "\"}",
                                   "{\"display\":\"" + std::string(594, '0') + "\"}",
                                   "{\"display\":\"" + std::string(30, '0') + "\"}",
                                   "{\"display\":\"" + std::string(599, '0') + "g\"}"})
        require(!decode_screen(text));

    // A sound: one of the rg_box's cues, or tones of its own, with an id; beside the strips, in any order.
    const auto cue = decode_screen(R"({"display":"#0000ff", "sound" : { "id":"won","cue":"points" }})");
    require(cue && cue->_sound == Sound{._cue = "points", ._tones = {}, ._id = "won"});
    require(cue->_display[0] == Colour{._blue = 0xff});
    require(sound_tones(cue->_sound).size() == 4);

    const auto own = decode_screen(R"({"sound":{"tones":[[440,100],[0, 50] ,[10000,5000]],"id":"tune"},"status":"#ff0000"})");
    require(own && own->_sound._tones == std::vector<Tone>{{440, 100}, {0, 50}, {10000, 5000}});
    require(own->_status[4] == red && sound_tones(own->_sound).size() == 3);
    require(decode_screen(R"({"sound":{"tones":[],"id":"none"}})")->_sound._tones.empty());
    require(decode_screen(R"({"status":"#ff0000"})")->_sound.empty());

    for (const auto& name : cues)
        require(!cue_tones(name).empty() && decode_screen(R"({"sound":{"cue":")" + std::string(name) + R"(","id":"1"}})").has_value());

    std::string sixteen = "[50,1]";
    for (int i = 1; i < 16; ++i)
        sixteen += ",[50,1]";
    require(decode_screen(R"({"sound":{"tones":[)" + sixteen + R"(],"id":"x"}})")->_sound._tones.size() == 16);
    require(decode_screen(R"({"sound":{"cue":"beep","id":")" + std::string(64, 'i') + R"("}})").has_value());

    // A bad sound is refused like a bad strip: an unknown cue, no id, both or neither of cue and tones, numbers out of
    // range or not whole, too many tones, a long id.
    for (const std::string& text :
         {std::string(R"({"sound":{"cue":"oops","id":"1"}})"), std::string(R"({"sound":{"cue":"beep"}})"),
          std::string(R"({"sound":{"cue":"beep","id":""}})"), std::string(R"({"sound":{"id":"1"}})"),
          std::string(R"({"sound":{"cue":"beep","tones":[],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[49,10]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[10001,10]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[440,5001]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[440,-1]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[440.5,10]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[440]],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[440,10],"id":"1"}})"),
          std::string(R"({"sound":{"tones":[[99999999999999999999,1]],"id":"1"}})"),
          std::string(R"({"sound":{"cue":"beep","id":"1","volume":"9"}})"),
          std::string(R"({"sound":{"cue":"beep","id":"1"},"sound":{"cue":"beep","id":"1"}})"),
          std::string(R"({"sound":"beep"})"),
          R"({"sound":{"tones":[)" + sixteen + R"(,[50,1]],"id":"x"}})",
          R"({"sound":{"cue":"beep","id":")" + std::string(65, 'i') + R"("}})"})
        require(!decode_screen(text));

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

    // Ten buttons, each name once.
    for (std::size_t i = 0; i < buttons.size(); ++i)
        for (std::size_t j = i + 1; j < buttons.size(); ++j)
            require(buttons[i] != buttons[j]);

    std::cout << "logic2 screen tests passed\n";
}
