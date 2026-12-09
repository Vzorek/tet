#pragma once

#include "card_workflow.hpp"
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

struct Sound {
    std::string cue;
    std::string id;
    bool operator==(const Sound&) const = default;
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
    CardPlan card{{{"tap"}, 1}};
    Sound sound{};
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

} // namespace bricks::tet::rg_box
