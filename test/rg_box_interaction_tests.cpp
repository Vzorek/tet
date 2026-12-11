#include "../devices/rg_box/interaction.hpp"
#include <cstdlib>
#include <source_location>
#include <iostream>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::rg_box;

int main() {
    Interaction ui;
    require(!ui.press(0));
    Screen view{.title = "Router A", .body = "Ready"};
    view.buttons[0] = {"Start", true};
    view.buttons[1] = {"Finish", false};
    view.buttons[2] = {"Back", true};
    require(ui.show(view));
    require(!ui.press(1));
    require(!ui.press(3));
    require(ui.press(0));
    require(ui.press(2));
    require(!ui.show(view)); // A periodic render does not lose a real click.
    require(ui.next() == "primary");
    require(ui.next() == "back");
    require(!ui.next());
    require(ui.press(0));
    const auto held_revision = ui.revision();
    view.body = "Different state";
    require(ui.show(view));
    require(!ui.next());                  // An old click cannot affect a new screen.
    require(!ui.press(0, held_revision)); // Nor a touch held across a screen change.
    for (int i = 0; i < 8; ++i)
        require(ui.press(0));
    require(!ui.press(0)); // Bounded queue, no repeat while held (LVGL emits CLICKED).
    require(ui.show({.title = "Game stopped", .body = "StorageFull"}));
    require(!ui.next());
    require(!ui.press(0)); // A native error has no actionable game controls.
    require(ui.show(view));
    require(ui.press(0)); // A new session can recover from the error screen.
    const auto main_revision = ui.revision();
    view.status.label = "A";
    view.status.countdown_seconds = 12;
    require(ui.show(view));
    require(ui.revision() == main_revision && ui.next() == "primary");
    require(ui.press(0));
    Popup popup{.title = "Details", .body = "Process ready"};
    popup.buttons[2] = {"Close", true};
    view.popup = popup;
    require(ui.show(view));
    require(!ui.next());                         // Opening a modal invalidates queued main-panel clicks.
    require(!ui.press(0));                       // Main Start is covered; modal primary is absent.
    require(!ui.press(2, ui.revision(), false)); // An obscured main button cannot target the modal slot.
    require(ui.press(2, ui.revision(), true));
    const auto popup_revision = ui.revision();
    view.body = "Underlying state changed";
    view.status.countdown_seconds = 11;
    require(ui.show(view));
    require(ui.revision() == popup_revision && ui.next() == "back");
    require(ui.press(2));
    view.popup.reset();
    require(ui.show(view));
    require(!ui.next()); // Closing does not deliver queued modal Back to the main panel.
    require(!ui.press(0, popup_revision));
    require(ui.press(0));
    view.popup = popup;
    require(ui.show(view));
    require(ui.show({.title = "Game stopped", .body = "Memory", .card = {}}));
    require(!ui.screen().popup && !ui.press(2));
    std::cout << "rg_box interaction tests passed\n";
}
