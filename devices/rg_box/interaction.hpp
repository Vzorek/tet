#pragma once

#include "shell.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace bricks::tet::rg_box {

inline constexpr std::array<std::string_view, 3> inputs{"primary", "secondary", "back"};

struct Button {
    std::string label;
    bool enabled = true;
    bool operator==(const Button&) const = default;
};

struct Popup {
    std::string title;
    std::string body;
    std::array<Button, 3> buttons{};
    bool operator==(const Popup&) const = default;
};

struct Screen {
    std::string title;
    std::string body;
    std::array<Button, 3> buttons{};
    StatusContribution status{};
    std::optional<Popup> popup{};
    bool operator==(const Screen&) const = default;
};

// Owns presentation and pending clicks, without LVGL or a game VM. A changed active
// panel invalidates old clicks; native status and obscured main-screen updates do not. All calls belong to the main loop.
class Interaction {
  public:
    bool show(Screen screen) {
        if (screen == m_screen)
            return false;
        const bool changed = screen.popup.has_value() != m_screen.popup.has_value()
            || (screen.popup ? screen.popup != m_screen.popup
                             : screen.title != m_screen.title || screen.body != m_screen.body
                                 || screen.buttons != m_screen.buttons);
        if (changed) {
            ++m_revision;
            m_pending.clear();
        }
        m_screen = std::move(screen);
        return true;
    }

    void cancel_touches() { ++m_revision; m_pending.clear(); }

    const Screen& screen() const { return m_screen; }

    std::uint64_t revision() const { return m_revision; }

    bool press(std::size_t slot) { return press(slot, m_revision); }

    bool press(std::size_t slot, std::uint64_t pressed_revision) {
        return press(slot, pressed_revision, m_screen.popup.has_value());
    }

    bool press(std::size_t slot, std::uint64_t pressed_revision, bool popup) {
        if (popup != m_screen.popup.has_value())
            return false;
        if (pressed_revision != m_revision)
            return false;
        if (slot >= inputs.size() || m_pending.size() == 8)
            return false;
        const auto& button = (m_screen.popup ? m_screen.popup->buttons : m_screen.buttons)[slot];
        if (button.label.empty() || !button.enabled)
            return false;
        m_pending.push_back(slot);
        return true;
    }

    std::optional<std::string_view> next() {
        if (m_pending.empty())
            return std::nullopt;
        const auto slot = m_pending.front();
        m_pending.pop_front();
        return inputs[slot];
    }

  private:
    Screen m_screen;
    std::uint64_t m_revision = 0;
    std::deque<std::size_t> m_pending;
};

/// The box's own sounds, which `playSound` plays (devices/rg_box/audio).
inline constexpr std::array<std::string_view, 5> cues{"accept", "beep", "drop", "error", "points"};

/// What a box shows without a game.
inline Screen waiting() {
    return {.title = "TET", .body = "Waiting for a game"};
}

/**
 * What the game set on the box's screen through its render API (docs/screens.md#the-rg-box): each call changes a part of
 * `screen()`, and what a render does not change stays. Texts longer than their limits are cut at a whole character; a
 * call out of range does nothing.
 */
class Picture {
  public:
    static constexpr std::size_t title_bytes = 80, body_bytes = 2048, label_bytes = 24, status_bytes = 12;

    const Screen& screen() const { return m_screen; }

    /// A run ends or begins: the box waits for a game.
    void reset() { m_screen = waiting(); }

    /// `screen.clear()`: no title, body, buttons or popup.
    void clear() {
        m_screen.title.clear();
        m_screen.body.clear();
        m_screen.buttons = {};
        m_screen.popup.reset();
    }

    void title(std::string text) { m_screen.title = cut(std::move(text), title_bytes); }
    void body(std::string text) { m_screen.body = cut(std::move(text), body_bytes); }

    /// `screen.button(slot, label, enabled)`: an empty label hides the button; `enabled` left out (NaN) is true.
    void button(std::string_view slot, std::string label, double enabled) {
        set(m_screen.buttons, slot, std::move(label), enabled);
    }

    /// `screen.popup(title, body)`: a panel over the main one, whose buttons take the place of its buttons.
    void popup(std::string title, std::string body) {
        if (!m_screen.popup)
            m_screen.popup = Popup{};

        m_screen.popup->title = cut(std::move(title), title_bytes);
        m_screen.popup->body = cut(std::move(body), body_bytes);
    }

    /// `screen.popupButton(slot, label, enabled)`: a button of the popup, which it opens if none is open.
    void popup_button(std::string_view slot, std::string label, double enabled) {
        if (!m_screen.popup)
            m_screen.popup = Popup{};

        set(m_screen.popup->buttons, slot, std::move(label), enabled);
    }

    void close_popup() { m_screen.popup.reset(); }

    /// `screen.status(label, countdownSeconds)`: the native bar's label in place of the device's name, and a countdown in
    /// place of its clock; an empty label, and a countdown left out or negative, are none.
    void status(std::string label, double seconds) {
        m_screen.status.label = cut(std::move(label), status_bytes);
        m_screen.status.countdown_seconds =
            seconds >= 0 && seconds <= 0xffffffffu ? std::optional(static_cast<std::uint32_t>(seconds)) : std::nullopt;
    }

    /// `text` cut to at most `bytes`, at the start of a UTF-8 character.
    static std::string cut(std::string text, std::size_t bytes) {
        if (text.size() <= bytes)
            return text;

        auto end = bytes;

        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
            --end;

        text.resize(end);
        return text;
    }

  private:
    Screen m_screen = waiting();

    static void set(std::array<Button, 3>& buttons, std::string_view slot, std::string label, double enabled) {
        for (std::size_t i = 0; i < inputs.size(); ++i)
            if (inputs[i] == slot)
                buttons[i] = Button{.label = cut(std::move(label), label_bytes), .enabled = enabled != 0};
    }
};

} // namespace bricks::tet::rg_box
