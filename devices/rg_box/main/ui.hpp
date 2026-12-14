#pragma once

#include "../interaction.hpp"
#include "status_bar.hpp"
#include "lvgl.h"
#include "ui/fonts.hpp"

namespace bricks::tet::rg_box {

// Native device shell and game-owned panels, independent of panel/touch drivers.
class UserInterface {
  public:
    void init(lv_display_t* display) {
        auto* root = lv_display_get_screen_active(display);
        lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(root, 0, 0);
        auto* game = frame(root, 0, status_height, display_width, game_height);
        init_panel(m_main, game, display_width, game_height, false);
        // Both the scrim and dialog are clipped below the permanent device bar.
        m_overlay = frame(root, 0, status_height, display_width, game_height);
        lv_obj_add_flag(m_overlay, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(m_overlay, lv_color_hex(0), 0);
        lv_obj_set_style_bg_opa(m_overlay, LV_OPA_50, 0);
        auto* modal = frame(m_overlay, 10, 8, 300, 204);
        lv_obj_set_style_bg_color(modal, lv_color_hex(0x101010), 0);
        init_panel(m_popup, modal, 300, 204, true);
        lv_obj_add_flag(m_overlay, LV_OBJ_FLAG_HIDDEN);
        m_status_bar.init(root);
        lv_obj_add_flag(m_status_bar.object(), LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(m_status_bar.object(), [](lv_event_t* event) {
            static_cast<UserInterface*>(lv_event_get_user_data(event))->open_settings();
        }, LV_EVENT_CLICKED, this);
        init_settings(root);
        show({.title = "TET", .body = "Waiting for a game"});
    }

    const Screen& screen() const { return m_interaction.screen(); }
    std::optional<std::string_view> next() { return m_settings_open ? std::nullopt : m_interaction.next(); }
    /// What the settings panel sets: the box's persistent name, and its own colour and marking in decimal.
    struct Entered {
        std::string identifier;
        std::string colour;
        std::string marking;
        bool operator==(const Entered&) const = default;
    };

    bool settings_open() const { return m_settings_open; }
    void settings(Entered value) { m_entered = std::move(value); }
    std::optional<Entered> take_settings() {
        auto value = std::move(m_pending);
        m_pending.reset();
        return value;
    }
    void settings_saved(Entered value) {
        m_entered = std::move(value);
        close_settings();
    }
    void settings_error(const std::string& message) { lv_label_set_text(m_settings_message, message.c_str()); }

    void show(Screen screen) {
        if (!m_interaction.show(std::move(screen)))
            return;
        const auto& view = m_interaction.screen();
        render_panel(m_main, view.title, view.body, view.buttons);
        if (view.popup) {
            render_panel(m_popup, view.popup->title, view.popup->body, view.popup->buttons);
            lv_obj_remove_flag(m_overlay, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(m_overlay, LV_OBJ_FLAG_HIDDEN);
        }
        m_status_bar.update(m_native, view.status, lv_tick_get());
    }

    void update_shell(ShellState native, std::uint64_t now_ms) {
        m_native = std::move(native);
        m_status_bar.update(m_native, m_interaction.screen().status, now_ms);
    }

  private:
    struct Context { UserInterface* display; std::size_t slot; bool popup; std::uint64_t pressed_revision; };
    struct PanelWidgets {
        lv_obj_t* title{};
        lv_obj_t* body{};
        std::array<lv_obj_t*, 3> buttons{};
        std::array<lv_obj_t*, 3> labels{};
        std::array<Context, 3> contexts{};
    };
    Interaction m_interaction;
    Entered m_entered;
    std::optional<Entered> m_pending;
    bool m_settings_open = false;
    lv_obj_t* m_settings{};
    lv_obj_t* m_identifier_input{};
    lv_obj_t* m_colour_input{};
    lv_obj_t* m_marking_input{};
    lv_obj_t* m_keyboard{};
    lv_obj_t* m_settings_message{};

    void open_settings() {
        m_settings_open = true;
        m_interaction.cancel_touches();
        lv_textarea_set_text(m_identifier_input, m_entered.identifier.c_str());
        lv_textarea_set_text(m_colour_input, m_entered.colour.c_str());
        lv_textarea_set_text(m_marking_input, m_entered.marking.c_str());
        type_into(m_identifier_input);
        lv_label_set_text(m_settings_message, "Box name, colour, marking (saved locally)");
        lv_obj_remove_flag(m_settings, LV_OBJ_FLAG_HIDDEN);
    }
    void save_settings() {
        m_pending = Entered{.identifier = lv_textarea_get_text(m_identifier_input),
                            .colour = lv_textarea_get_text(m_colour_input),
                            .marking = lv_textarea_get_text(m_marking_input)};
    }
    /// The keyboard types into `input`, digits only into the colour and the marking.
    void type_into(lv_obj_t* input) {
        lv_keyboard_set_textarea(m_keyboard, input);
        lv_keyboard_set_mode(m_keyboard, input == m_identifier_input ? LV_KEYBOARD_MODE_TEXT_LOWER : LV_KEYBOARD_MODE_NUMBER);
    }
    lv_obj_t* input(int x, int width, std::uint32_t length, const char* accepted, const char* hint) {
        auto* out = lv_textarea_create(m_settings);
        lv_textarea_set_one_line(out, true);
        lv_textarea_set_max_length(out, length);
        lv_textarea_set_accepted_chars(out, accepted);
        lv_textarea_set_placeholder_text(out, hint);
        lv_obj_set_pos(out, x, 24);
        lv_obj_set_size(out, width, 38);
        lv_obj_add_event_cb(out, [](lv_event_t* event) {
            const auto code = lv_event_get_code(event);
            if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED)
                static_cast<UserInterface*>(lv_event_get_user_data(event))->type_into(lv_event_get_target_obj(event));
        }, LV_EVENT_ALL, this);
        return out;
    }
    void close_settings() {
        m_pending.reset();
        m_settings_open = false;
        m_interaction.cancel_touches();
        lv_obj_add_flag(m_settings, LV_OBJ_FLAG_HIDDEN);
    }
    void init_settings(lv_obj_t* root) {
        m_settings = frame(root, 0, status_height, display_width, game_height);
        m_settings_message = lv_label_create(m_settings);
        lv_obj_set_style_text_font(m_settings_message, &roboto_15, 0);
        lv_obj_set_pos(m_settings_message, 6, 2);
        lv_obj_set_width(m_settings_message, 308);
        // The name, the colour (up to 255) and the marking (up to 65535), by which a setup may link the box
        // (docs/devices.md#colour-and-marking).
        m_identifier_input = input(4, 140, 12, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_", "name");
        m_colour_input = input(148, 52, 3, "0123456789", "col.");
        m_marking_input = input(204, 64, 5, "0123456789", "mark");
        auto* save = lv_button_create(m_settings);
        lv_obj_set_pos(save, 272, 24);
        lv_obj_set_size(save, 44, 38);
        auto* text = lv_label_create(save);
        lv_obj_set_style_text_font(text, &roboto_15, 0);
        lv_label_set_text(text, LV_SYMBOL_OK);
        lv_obj_center(text);
        lv_obj_add_event_cb(save, [](lv_event_t* event) {
            static_cast<UserInterface*>(lv_event_get_user_data(event))->save_settings();
        }, LV_EVENT_CLICKED, this);
        m_keyboard = lv_keyboard_create(m_settings);
        lv_obj_set_align(m_keyboard, LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(m_keyboard, 0, 68);
        lv_obj_set_size(m_keyboard, display_width, game_height - 68);
        type_into(m_identifier_input);
        lv_obj_add_event_cb(m_keyboard, [](lv_event_t* event) {
            auto& self = *static_cast<UserInterface*>(lv_event_get_user_data(event));
            if (lv_event_get_code(event) == LV_EVENT_CANCEL)
                self.close_settings();
            else if (lv_event_get_code(event) == LV_EVENT_READY)
                self.save_settings();
        }, LV_EVENT_ALL, this);
        lv_obj_add_flag(m_settings, LV_OBJ_FLAG_HIDDEN);
    }
    ShellState m_native;
    StatusBar m_status_bar;
    PanelWidgets m_main, m_popup;
    lv_obj_t* m_overlay{};
    static lv_obj_t* frame(lv_obj_t* parent, int x, int y, int width, int height) {
        auto* out = lv_obj_create(parent);
        lv_obj_set_pos(out, x, y);
        lv_obj_set_size(out, width, height);
        lv_obj_set_style_pad_all(out, 0, 0);
        lv_obj_set_style_border_width(out, 0, 0);
        lv_obj_set_style_radius(out, 0, 0);
        lv_obj_remove_flag(out, LV_OBJ_FLAG_SCROLLABLE);
        return out;
    }

    void init_panel(PanelWidgets& panel, lv_obj_t* root, int width, int height, bool popup) {
        // The routing box's fonts: its message size for the title, its status bar's for the rest. The keyboard and
        // its text area keep LVGL's default font, which has the keyboard's symbols.
        panel.title = lv_label_create(root);
        lv_obj_set_style_text_font(panel.title, &roboto_25, 0);
        lv_obj_set_pos(panel.title, 8, 1);
        lv_obj_set_size(panel.title, width - 16, 32);
        lv_label_set_long_mode(panel.title, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(panel.title, lv_color_hex(popup ? 0xffffff : 0x181818), 0);
        auto* body_area = frame(root, 0, 34, width, height - 94);
        lv_obj_set_style_bg_opa(body_area, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(body_area, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(body_area, LV_DIR_VER);
        panel.body = lv_label_create(body_area);
        lv_obj_set_style_text_font(panel.body, &roboto_15, 0);
        lv_obj_set_pos(panel.body, 8, 4);
        lv_obj_set_width(panel.body, width - 24);
        lv_obj_set_style_text_color(panel.body, lv_color_hex(popup ? 0xffffff : 0x181818), 0);
        lv_label_set_long_mode(panel.body, LV_LABEL_LONG_WRAP);
        const int button_width = (width - 16) / 3;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            panel.contexts[i] = {this, i, popup, 0};
            panel.buttons[i] = lv_button_create(root);
            lv_obj_set_pos(panel.buttons[i], 4 + (button_width + 4) * i, height - 52);
            lv_obj_set_size(panel.buttons[i], button_width, 48);
            panel.labels[i] = lv_label_create(panel.buttons[i]);
            lv_obj_set_style_text_font(panel.labels[i], &roboto_15, 0);
            lv_obj_set_width(panel.labels[i], button_width - 10);
            lv_label_set_long_mode(panel.labels[i], LV_LABEL_LONG_DOT);
            lv_obj_center(panel.labels[i]);
            lv_obj_add_event_cb(panel.buttons[i], [](lv_event_t* event) {
                auto& context = *static_cast<Context*>(lv_event_get_user_data(event));
                if (context.display->m_settings_open) return;
                auto& interaction = context.display->m_interaction;
                if (lv_event_get_code(event) == LV_EVENT_PRESSED)
                    context.pressed_revision = interaction.revision();
                else if (lv_event_get_code(event) == LV_EVENT_CLICKED)
                    interaction.press(context.slot, context.pressed_revision, context.popup);
            }, LV_EVENT_ALL, &panel.contexts[i]);
        }
    }

    static void render_panel(PanelWidgets& panel, const std::string& title, const std::string& body,
                             const std::array<Button, 3>& buttons) {
        lv_label_set_text(panel.title, title.c_str());
        lv_label_set_text(panel.body, body.c_str());
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            lv_label_set_text(panel.labels[i], buttons[i].label.c_str());
            if (buttons[i].label.empty())
                lv_obj_add_flag(panel.buttons[i], LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_remove_flag(panel.buttons[i], LV_OBJ_FLAG_HIDDEN);
            if (buttons[i].enabled)
                lv_obj_remove_state(panel.buttons[i], LV_STATE_DISABLED);
            else
                lv_obj_add_state(panel.buttons[i], LV_STATE_DISABLED);
        }
    }

};

} // namespace bricks::tet::rg_box
