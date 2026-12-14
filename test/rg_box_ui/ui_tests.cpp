#include "../../devices/rg_box/main/ui.hpp"
#include <array>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

using namespace bricks::tet::rg_box;

lv_obj_t* find_label(lv_obj_t* parent, const char* text) {
    if (lv_obj_check_type(parent, &lv_label_class) && std::strcmp(lv_label_get_text(parent), text) == 0)
        return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i)
        if (auto* found = find_label(lv_obj_get_child(parent, i), text)) return found;
    return nullptr;
}

int main(int argc, char** argv) {
    assert(argc == 2);
    lv_init();
    auto* display = lv_display_create(display_width, display_height);
    std::array<std::uint32_t, display_width * display_height> pixels{};
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, pixels.data(), nullptr, sizeof(pixels), LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, [](lv_display_t* display, const lv_area_t*, std::uint8_t*) {
        lv_display_flush_ready(display);
    });
    UserInterface ui;
    ui.init(display);
    ShellState native{.identity = "aabbcc", .firmware = "rg_box", .phase = Phase::Running,
                      .online = true, .game_seconds = 125};
    Screen game{.title = "Router A / source", .body = "Blue: 2\nReady to load a truck"};
    game.status.label = "A";
    game.buttons[0] = {"Start", true};
    game.buttons[1] = {"Details", true};
    ui.show(game);
    ui.update_shell(native, 0);
    const auto render = [&](const char* name) {
        lv_tick_inc(40);
        lv_timer_handler();
        std::ofstream out(std::filesystem::path(argv[1]) / name, std::ios::binary);
        out << "P6\n320 240\n255\n";
        for (auto pixel : pixels) {
            const char rgb[]{char(pixel >> 16), char(pixel >> 8), char(pixel)};
            out.write(rgb, 3);
        }
    };
    auto* root = lv_display_get_screen_active(display);
    render("main.ppm");
    assert(find_label(root, "A") && find_label(root, "02:05") && find_label(root, "rg_box"));
    assert((pixels[0] & 0xffffff) == 0); // Default device status bar is black.
    const auto main_pixels = pixels;
    auto* start = lv_obj_get_parent(find_label(root, "Start"));
    Popup popup{.title = "Truck arrived", .body = "Two units delivered\nYou may remove the card"};
    popup.buttons[2] = {"Close", true};
    game.popup = popup;
    ui.show(game);
    render("popup.ppm");
    assert(std::equal(pixels.begin(), pixels.begin() + display_width * status_height, main_pixels.begin()));
    assert(pixels != main_pixels); // Modal changes the game area, without covering the shell.
    lv_obj_send_event(start, LV_EVENT_PRESSED, nullptr);
    lv_obj_send_event(start, LV_EVENT_CLICKED, nullptr);
    assert(!ui.next()); // Covered main controls cannot deliver an action.
    auto* close = lv_obj_get_parent(find_label(root, "Close"));
    lv_obj_send_event(close, LV_EVENT_PRESSED, nullptr);
    game.status.countdown_seconds = 9;
    ui.show(game); // A game-owned countdown update also preserves this modal touch.
    native.game_seconds = 126;
    ui.update_shell(native, 500); // Clock/heartbeat update while the finger is down.
    lv_obj_send_event(close, LV_EVENT_CLICKED, nullptr);
    assert(ui.next() == "back");
    game.popup.reset();
    game.status.countdown_seconds.reset();
    ui.show(game);
    render("closed.ppm");
    assert(find_label(root, "02:06"));
    ui.show({.title = "Game stopped", .body = "Memory"});
    native.phase = Phase::Error;
    ui.update_shell(native, 1000);
    render("error.ppm");
    assert(find_label(root, "ERROR") && find_label(root, "rg_box"));
    assert(!ui.screen().popup && !ui.next());
    ui.settings({.identifier = "A", .colour = "0", .marking = "0"});
    auto* bar = lv_obj_get_parent(find_label(root, "rg_box"));
    lv_obj_send_event(bar, LV_EVENT_CLICKED, nullptr);
    assert(ui.settings_open()); // Device settings are available even after a game error.
    // The name, the colour and the marking, set together (docs/devices.md#colour-and-marking).
    std::vector<lv_obj_t*> inputs;
    auto* settings = lv_obj_get_child(root, -1);
    for (unsigned i = 0; i < lv_obj_get_child_count(settings); ++i) {
        auto* child = lv_obj_get_child(settings, i);
        if (lv_obj_check_type(child, &lv_textarea_class)) inputs.push_back(child);
    }
    assert(inputs.size() == 3 && std::strcmp(lv_textarea_get_text(inputs[0]), "A") == 0);
    assert(std::strcmp(lv_textarea_get_text(inputs[1]), "0") == 0 && std::strcmp(lv_textarea_get_text(inputs[2]), "0") == 0);
    lv_textarea_set_text(inputs[0], "Box-02");
    lv_textarea_set_text(inputs[1], "2");
    lv_textarea_set_text(inputs[2], "17x");
    auto* save = lv_obj_get_parent(find_label(settings, LV_SYMBOL_OK));
    lv_obj_send_event(save, LV_EVENT_CLICKED, nullptr);
    const UserInterface::Entered entered{.identifier = "Box-02", .colour = "2", .marking = "17"};
    assert(ui.take_settings() == entered); // Digits only in the colour and the marking.
    ui.settings_error("Storage full");
    assert(ui.settings_open() && find_label(settings, "Storage full"));
    ui.settings_saved(entered);
    assert(!ui.settings_open());
    lv_obj_send_event(bar, LV_EVENT_CLICKED, nullptr);
    assert(std::strcmp(lv_textarea_get_text(inputs[0]), "Box-02") == 0 && std::strcmp(lv_textarea_get_text(inputs[2]), "17") == 0);
    render("settings.ppm");
    lv_obj_t* keyboard = nullptr;
    for (unsigned i = 0; i < lv_obj_get_child_count(settings); ++i) {
        auto* child = lv_obj_get_child(settings, i);
        if (lv_obj_check_type(child, &lv_keyboard_class)) keyboard = child;
    }
    assert(keyboard);
    assert(lv_obj_get_y(keyboard) == 68 && lv_obj_get_y(keyboard) + lv_obj_get_height(keyboard) <= game_height);
    lv_obj_send_event(inputs[1], LV_EVENT_CLICKED, nullptr);
    assert(lv_keyboard_get_textarea(keyboard) == inputs[1] && lv_keyboard_get_mode(keyboard) == LV_KEYBOARD_MODE_NUMBER);
    lv_obj_send_event(save, LV_EVENT_CLICKED, nullptr);
    lv_obj_send_event(keyboard, LV_EVENT_CANCEL, nullptr);
    assert(!ui.settings_open() && !ui.take_settings()); // Cancel invalidates an undispatched save.

    std::cout << "rg_box LVGL shell/modal tests passed\n";
}
