#pragma once

#include "../shell.hpp"
#include "lvgl.h"
#include "ui/fonts.hpp"

namespace bricks::tet::rg_box {

// Original routing box's 20px black bar, in its font: connection dot, identity, clock and FW.
// This native layer survives game/main/popup changes and VM errors.
class StatusBar {
  public:
    void init(lv_obj_t* root) {
        m_bar = lv_obj_create(root);
        lv_obj_set_pos(m_bar, 0, 0);
        lv_obj_set_size(m_bar, display_width, status_height);
        lv_obj_remove_flag(m_bar, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_set_style_bg_color(m_bar, lv_color_hex(0), 0);
        lv_obj_set_style_bg_opa(m_bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(m_bar, 0, 0);
        lv_obj_set_style_radius(m_bar, 0, 0);
        lv_obj_set_style_pad_all(m_bar, 0, 0);
        m_dot = lv_obj_create(m_bar);
        lv_obj_remove_flag(m_dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
        lv_obj_set_style_radius(m_dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(m_dot, 0, 0);
        m_identity = label(22, 94);
        m_center = label(118, 90);
        m_firmware = label(212, 104);
        lv_obj_set_style_text_align(m_center, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_align(m_firmware, LV_TEXT_ALIGN_RIGHT, 0);
        m_progress = lv_obj_create(m_bar);
        lv_obj_remove_flag(m_progress, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
        lv_obj_set_size(m_progress, 54, 2);
        lv_obj_set_style_border_width(m_progress, 0, 0);
        lv_obj_set_style_radius(m_progress, 0, 0);
        lv_obj_set_style_bg_color(m_progress, lv_color_hex(0xffffff), 0);
        update({}, {}, 0);
    }

    void update(const ShellState& native, const StatusContribution& game, std::uint64_t now_ms) {
        const auto identity = status_identity(native, game);
        const auto center = status_center(native, game);
        if (identity != m_identity_text) {
            m_identity_text = identity;
            lv_label_set_text(m_identity, identity.c_str());
        }
        if (center != m_center_text) {
            m_center_text = center;
            lv_label_set_text(m_center, center.c_str());
        }
        if (native.firmware != m_firmware_text) {
            m_firmware_text = native.firmware;
            lv_label_set_text(m_firmware, native.firmware.c_str());
        }
        lv_obj_set_style_bg_color(m_bar, lv_color_hex(status_colour(native)), 0);
        lv_obj_set_style_text_color(m_center, lv_color_hex(native.phase == Phase::Error ? 0xff5555 : 0xffffff), 0);
        lv_obj_set_style_bg_color(m_dot, lv_color_hex(native.online ? 0x00ff00 : 0xff3333), 0);
        const int size = native.online && (now_ms / 500) % 2 ? 10 : 8;
        lv_obj_set_pos(m_dot, 10 - size / 2, 10 - size / 2);
        lv_obj_set_size(m_dot, size, size);
        if (native.phase == Phase::Loading) {
            lv_obj_remove_flag(m_progress, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(m_progress, (now_ms / 20) % (display_width - 54), status_height - 2);
        } else {
            lv_obj_add_flag(m_progress, LV_OBJ_FLAG_HIDDEN);
        }
    }

    lv_obj_t* object() const { return m_bar; }

  private:
    lv_obj_t* m_bar{};
    lv_obj_t* m_dot{};
    lv_obj_t* m_identity{};
    lv_obj_t* m_center{};
    lv_obj_t* m_firmware{};
    lv_obj_t* m_progress{};
    std::string m_identity_text, m_center_text, m_firmware_text;

    lv_obj_t* label(int x, int width) {
        auto* out = lv_label_create(m_bar);
        lv_obj_set_style_text_font(out, &roboto_15, 0);
        lv_obj_set_pos(out, x, 1);
        lv_obj_set_width(out, width);
        lv_obj_set_style_text_color(out, lv_color_hex(0xffffff), 0);
        lv_label_set_long_mode(out, LV_LABEL_LONG_DOT);
        lv_label_set_text(out, "");
        return out;
    }
};

} // namespace bricks::tet::rg_box
