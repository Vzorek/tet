#pragma once

#include "bricks/buttons/group.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <string_view>
#include <type_traits>

namespace bricks::tet::logic {

/**
 * The names a Logic board's buttons give their events and readings (docs/devices.md). The board has two crosses of five
 * buttons, each its own `bricks::buttons::Group<5>` whose id is the cross's index, so that two players' crosses never make
 * one chord. Each button makes `<button>_<gesture>`; clicks of two or more buttons of one cross make
 * `<cross>_chord_<buttons>`, its buttons in the order of `cross_buttons`; `<button>` is the reading of its status.
 */
inline constexpr std::array<std::string_view, 2> crosses{"left", "right"};
/// In the order of a cross's group, and of a chord's mask: bit 0 up, ... bit 4 enter.
inline constexpr std::array<std::string_view, 5> cross_buttons{"up", "down", "left", "right", "enter"};
inline constexpr std::size_t cross_size = cross_buttons.size();

using Cross = bricks::buttons::Group<cross_size>;

/// The board's buttons, by the names of their readings: the left cross, then the right one.
inline constexpr std::array<std::string_view, 10> buttons{"left_up",  "left_down",  "left_left",  "left_right",
                                                          "left_enter", "right_up", "right_down", "right_left",
                                                          "right_right", "right_enter"};

/// What each button makes, in the order of `bricks::buttons::Events`.
inline constexpr std::array<std::string_view, 6> gestures{"pressed",        "released",     "clicked",
                                                          "double_clicked", "hold_started", "hold_ended"};

/// Every set of two or more of a cross's buttons.
inline constexpr std::size_t chords_per_cross = (1U << cross_size) - cross_size - 1;
inline constexpr std::size_t event_count = buttons.size() * gestures.size() + crosses.size() * chords_per_cross;

/// The place of a chord among its cross's, by its mask, in the order of the masks.
constexpr std::size_t chord_index(bricks::buttons::Mask mask) {
    std::size_t index = 0;

    for (unsigned smaller = 0; smaller < mask; ++smaller)
        index += std::popcount(smaller) >= 2;

    return index;
}

/// The index in `event_names` of a button's gesture, `button` counted over both crosses.
template <typename Gesture>
constexpr std::size_t button_event(std::size_t button) {
    return button * gestures.size() + bricks::buttons::Events::template index_of<Gesture>();
}

constexpr std::size_t chord_event(std::size_t cross, bricks::buttons::Mask mask) {
    return buttons.size() * gestures.size() + cross * chords_per_cross + chord_index(mask);
}

/// The index in `event_names` of an event of the cross whose group's id is `event._group`.
template <typename Event>
constexpr std::size_t event_index(const Event& event) {
    if constexpr (std::is_same_v<Event, bricks::buttons::ChordClicked>)
        return chord_event(event._group, event._buttons);
    else
        return button_event<Event>(event._group * cross_size + event._button);
}

struct EventName {
    std::array<char, 40> _text{};
    std::size_t _size = 0;

    constexpr void add(std::string_view part) {
        for (const char each : part)
            _text[_size++] = each;
    }

    constexpr std::string_view view() const {
        return {_text.data(), _size};
    }
};

constexpr std::array<EventName, event_count> make_event_names() {
    std::array<EventName, event_count> names{};

    for (std::size_t button = 0; button < buttons.size(); ++button) {
        for (std::size_t gesture = 0; gesture < gestures.size(); ++gesture) {
            auto& name = names[button * gestures.size() + gesture];
            name.add(buttons[button]);
            name.add("_");
            name.add(gestures[gesture]);
        }
    }

    for (std::size_t cross = 0; cross < crosses.size(); ++cross) {
        for (unsigned mask = 0; mask < (1U << cross_size); ++mask) {
            if (std::popcount(mask) < 2)
                continue;

            auto& name = names[chord_event(cross, static_cast<bricks::buttons::Mask>(mask))];
            name.add(crosses[cross]);
            name.add("_chord");

            for (std::size_t button = 0; button < cross_size; ++button) {
                if (mask & (1U << button)) {
                    name.add("_");
                    name.add(cross_buttons[button]);
                }
            }
        }
    }

    return names;
}

/// Every event of the board, by its index.
inline constexpr auto event_names = make_event_names();

static_assert(event_names[0].view() == "left_up_pressed");
static_assert(event_names[event_count - 1].view() == "right_chord_up_down_left_right_enter");

} // namespace bricks::tet::logic
