#pragma once

#include "bricks/buttons/group.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/utility/typelist.hpp"

#include <array>
#include <cstddef>
#include <string_view>
#include <type_traits>
#include <utility>

namespace bricks::tet::robodeck {

/**
 * The names a RoboDeck's buttons give their events and readings (docs/devices.md). BOOT makes `boot` when pressed. The
 * D-pad is a `bricks::buttons::Group<4>`, read as a Logic board's cross without its enter: each button makes
 * `<button>_<gesture>`; clicks of two or more make `chord`, with the parameter `buttons`, their mask in the order of
 * `dpad_buttons`. Each button's name is its reading.
 */
/// In the order of the D-pad's group, and of a chord's mask: bit 0 up, 1 down, 2 left, 3 right, as on a Logic board.
inline constexpr std::array<std::string_view, 4> dpad_buttons{"up", "down", "left", "right"};
inline constexpr std::size_t dpad_size = dpad_buttons.size();

using DPad = bricks::buttons::Group<dpad_size>;

/// The deck's buttons, by the names of their readings: the Saturn's BOOT button, then the D-pad's.
inline constexpr std::array<std::string_view, 5> buttons{"boot", "up", "down", "left", "right"};

/// What each D-pad button makes, in the order of `bricks::buttons::Events`.
inline constexpr std::array<std::string_view, 6> gestures{"pressed",        "released",     "clicked",
                                                          "double_clicked", "hold_started", "hold_ended"};

/// The parameter of a chord: the mask of its buttons.
inline constexpr std::string_view chord_parameter = "buttons";

/// `boot`, then each D-pad button's gestures, then the chord.
inline constexpr std::size_t boot_event = 0;
inline constexpr std::size_t chord_event = 1 + dpad_size * gestures.size();
inline constexpr std::size_t event_count = chord_event + 1;

/// The index in `event_names` of a D-pad button's gesture.
template <typename Gesture>
constexpr std::size_t button_event(std::size_t button) {
    return 1 + button * gestures.size() + bricks::buttons::Events::template index_of<Gesture>();
}

/// The index in `event_names` of an event of the D-pad's group.
template <typename Event>
constexpr std::size_t event_index(const Event& event) {
    if constexpr (std::is_same_v<Event, bricks::buttons::ChordClicked>)
        return chord_event;
    else
        return button_event<Event>(event._button);
}

struct EventName {
    std::array<char, 24> _text{};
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
    names[boot_event].add("boot");

    for (std::size_t button = 0; button < dpad_size; ++button) {
        for (std::size_t gesture = 0; gesture < gestures.size(); ++gesture) {
            auto& name = names[1 + button * gestures.size() + gesture];
            name.add(dpad_buttons[button]);
            name.add("_");
            name.add(gestures[gesture]);
        }
    }

    names[chord_event].add("chord");
    return names;
}

/// Every event of the deck, by its index.
inline constexpr auto event_names = make_event_names();

static_assert(event_names[1].view() == "up_pressed");
static_assert(event_names[event_count - 1].view() == "chord");

/// Event `Index` of `event_names`, as the node binds it: `boot` and a gesture have no parameters.
template <std::size_t Index, bool = Index == chord_event> struct Input {
    static constexpr std::string_view name = event_names[Index].view();
};

/// The chord, with the mask of its buttons as its parameter `buttons`.
template <std::size_t Index> struct Input<Index, true> {
    static constexpr std::string_view name = event_names[Index].view();

    bricks::buttons::Mask _buttons = 0;

    std::array<EventParameter, 1> parameters() const {
        return {EventParameter{._name = chord_parameter, ._value = _buttons}};
    }
};

template <typename> struct InputList;

template <std::size_t... Index> struct InputList<std::index_sequence<Index...>> {
    using type = bricks::utility::type_list::type<Input<Index>...>;
};

/// Every event of the deck, as types.
using Inputs = InputList<std::make_index_sequence<event_count>>::type;

} // namespace bricks::tet::robodeck
