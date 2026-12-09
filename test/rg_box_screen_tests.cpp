#include "../devices/rg_box/main/screen_json.hpp"
#include <cassert>
#include <iostream>

using namespace bricks::tet::rg_box;

int main() {
    assert(decode_screen(std::nullopt).body == "Waiting for a game");
    assert(decode_screen("Existing text adapter").body == "Existing text adapter");
    const auto view = decode_screen(R"({"rg_box":1,"title":"Router A","body":"blue: 2\nIdle","buttons":{"primary":{"label":"Start"},"back":{"label":"Back","enabled":false}}})");
    assert(view.title == "Router A");
    assert(view.body == "blue: 2\nIdle");
    assert(view.buttons[0].enabled && view.buttons[0].label == "Start");
    assert(view.buttons[1].label.empty());
    assert(!view.buttons[2].enabled);
    for (const auto* invalid : {"{", "{}", "{\"rg_box\":2}", "{\"rg_box\":1.5}",
                               "{\"rg_box\":1,\"title\":5}", "{\"rg_box\":1}junk",
                               "{\"rg_box\":1,\"buttons\":[]}",
                               "{\"rg_box\":1,\"buttons\":{\"primary\":{\"enabled\":1}}}"}) {
        bool refused = false;
        try { decode_screen(invalid); } catch (const std::runtime_error&) { refused = true; }
        assert(refused);
    }
    const auto peripherals = decode_screen(R"({"rg_box":1,"card":[{"try":["first","hop"],"repeat":2}],"sound":{"cue":"points","id":"won"}})");
    assert(peripherals.card.size() == 1 && peripherals.card[0].repeat == 2);
    assert(peripherals.card[0].inputs[1] == "hop");
    assert(peripherals.sound.cue == "points" && peripherals.sound.id == "won");
    assert(decode_screen(R"({"rg_box":1,"card":[]})").card.empty());
    for (const auto* invalid : {R"({"rg_box":1,"card":[{"try":[]}]})", R"({"rg_box":1,"card":[{"try":["tap"],"repeat":9}]})",
                               R"({"rg_box":1,"sound":{"cue":"oops","id":"1"}})", R"({"rg_box":1,"sound":{"cue":"beep"}})"}) {
        bool failed = false;
        try { decode_screen(invalid); } catch (const std::runtime_error&) { failed = true; }
        assert(failed);
    }
    const auto shell = decode_screen(R"({"rg_box":1,"status":{"label":"A","countdownSeconds":15},"popup":{"title":"Visit","body":"Delivered","buttons":{"back":{"label":"Close"}}}})");
    assert(shell.status.label == "A" && shell.status.countdown_seconds == 15);
    assert(shell.popup && shell.popup->title == "Visit" && shell.popup->buttons[2].label == "Close");
    assert(!decode_screen(R"({"rg_box":1})").popup);
    for (const auto* invalid : {R"({"rg_box":1,"popup":[]})", R"({"rg_box":1,"status":{"countdownSeconds":-1}})",
                               R"({"rg_box":1,"status":{"countdownSeconds":1.5}})", R"({"rg_box":1,"status":{"countdownSeconds":4294967296}})",
                               R"({"rg_box":1,"status":{"label":"1234567890123"}})", R"({"rg_box":1,"popup":{"buttons":{"back":{"enabled":1}}}})"}) {
        bool failed = false;
        try { decode_screen(invalid); } catch (const std::runtime_error&) { failed = true; }
        assert(failed);
    }
    bool refused = false;
    try { decode_screen(std::string(4097, 'x')); } catch (const std::runtime_error&) { refused = true; }
    assert(refused);
    std::cout << "rg_box screen decoding tests passed\n";
}
