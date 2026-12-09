#include "../devices/rg_box/interaction.hpp"
#include <cassert>
#include <iostream>

using namespace bricks::tet::rg_box;

int main() {
    Interaction ui;
    assert(!ui.press(0));
    Screen view{.title = "Router A", .body = "Ready"};
    view.buttons[0] = {"Start", true};
    view.buttons[1] = {"Finish", false};
    view.buttons[2] = {"Back", true};
    assert(ui.show(view));
    assert(!ui.press(1));
    assert(!ui.press(3));
    assert(ui.press(0));
    assert(ui.press(2));
    assert(!ui.show(view)); // A periodic render does not lose a real click.
    assert(ui.next() == "primary");
    assert(ui.next() == "back");
    assert(!ui.next());
    assert(ui.press(0));
    const auto held_revision = ui.revision();
    view.body = "Different state";
    assert(ui.show(view));
    assert(!ui.next()); // An old click cannot affect a new screen.
    assert(!ui.press(0, held_revision)); // Nor a touch held across a screen change.
    for (int i = 0; i < 8; ++i) assert(ui.press(0));
    assert(!ui.press(0)); // Bounded queue, no repeat while held (LVGL emits CLICKED).
    assert(ui.show({.title = "Game stopped", .body = "StorageFull"}));
    assert(!ui.next());
    assert(!ui.press(0)); // A native error has no actionable game controls.
    assert(ui.show(view));
    assert(ui.press(0)); // A new run can recover from the error screen.
    const auto main_revision = ui.revision();
    view.status.label = "A";
    view.status.countdown_seconds = 12;
    assert(ui.show(view));
    assert(ui.revision() == main_revision && ui.next() == "primary");
    assert(ui.press(0));
    Popup popup{.title = "Details", .body = "Process ready"};
    popup.buttons[2] = {"Close", true};
    view.popup = popup;
    assert(ui.show(view));
    assert(!ui.next()); // Opening a modal invalidates queued main-panel clicks.
    assert(!ui.press(0)); // Main Start is covered; modal primary is absent.
    assert(!ui.press(2, ui.revision(), false)); // An obscured main button cannot target the modal slot.
    assert(ui.press(2, ui.revision(), true));
    const auto popup_revision = ui.revision();
    view.body = "Underlying state changed";
    view.status.countdown_seconds = 11;
    assert(ui.show(view));
    assert(ui.revision() == popup_revision && ui.next() == "back");
    assert(ui.press(2));
    view.popup.reset();
    assert(ui.show(view));
    assert(!ui.next()); // Closing does not deliver queued modal Back to the main panel.
    assert(!ui.press(0, popup_revision));
    assert(ui.press(0));
    view.popup = popup;
    assert(ui.show(view));
    assert(ui.show({.title = "Game stopped", .body = "Memory", .card = {}}));
    assert(!ui.screen().popup && !ui.press(2));
    std::cout << "rg_box interaction tests passed\n";
}
