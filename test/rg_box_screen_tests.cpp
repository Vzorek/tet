#include "../devices/rg_box/interaction.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

constexpr double none = std::numeric_limits<double>::quiet_NaN();

} // namespace

using namespace bricks::tet::rg_box;

int main() {
    // Without a game the box waits for one; each call sets a part, and what no call changes stays.
    Picture picture;
    require(picture.screen() == waiting());
    picture.clear();
    picture.title("Router A");
    picture.body("blue: 2\nIdle");
    picture.button("primary", "Start", none);
    picture.button("back", "Back", 0);
    picture.button("middle", "No such slot", 1);
    const auto& view = picture.screen();
    require(view.title == "Router A" && view.body == "blue: 2\nIdle");
    require(view.buttons[0].enabled && view.buttons[0].label == "Start");
    require(view.buttons[1].label.empty());
    require(view.buttons[2].label == "Back" && !view.buttons[2].enabled);
    picture.body("Busy");
    require(view.title == "Router A" && view.body == "Busy" && view.buttons[0].label == "Start");

    // A popup over the main panel, with buttons of its own, until it is closed.
    picture.popup("Process", "Duration: 3s");
    picture.popup_button("back", "Close", 1);
    require(view.popup && view.popup->title == "Process" && view.popup->buttons[2].label == "Close");
    picture.close_popup();
    require(!view.popup && view.buttons[0].label == "Start");

    // The native bar: a label and a countdown, none for a negative one or one left out.
    picture.status("A", 12);
    require(view.status.label == "A" && view.status.countdown_seconds == 12u);
    picture.status("", none);
    require(view.status.label.empty() && !view.status.countdown_seconds);

    // Texts past their limits are cut at a whole character.
    picture.title(std::string(79, 'x') + "\xc3\xa9");
    require(view.title == std::string(79, 'x'));
    picture.button("primary", std::string(30, 'y'), 1);
    require(view.buttons[0].label.size() == Picture::label_bytes);

    // A run ends or begins: the box waits for a game again.
    picture.reset();
    require(picture.screen() == waiting());
}
