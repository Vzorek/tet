// A RoboDeck's events (docs/devices.md): every name and parameter is the one in test/fixtures/robodeck-events.txt,
// which the TypeScript device types also check; and the D-pad's bricks button group, driven on scripted timelines, makes
// the events a game's adapter names, a chord with the mask of its buttons.
#include "../devices/robodeck/inputs.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <set>
#include <source_location>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace bricks::tet::robodeck;

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

/// What the deck's hardware tells the node: each event's name, and a chord's mask in hex after it.
struct Heard {
    std::vector<std::string> _names;

    template <typename Event>
    void send(const Event& event) {
        std::string name(event_names[event_index(event)].view());

        if constexpr (std::is_same_v<Event, bricks::buttons::ChordClicked>) {
            char mask[8];
            std::snprintf(mask, sizeof mask, " %x", static_cast<unsigned>(event._buttons));
            name += mask;
        }

        _names.push_back(std::move(name));
    }
};

/// The D-pad, ticked every 20 ms as the main loop does.
struct Deck {
    DPad _dpad{{}, 0};
    std::array<bool, dpad_size> _held{};
    Heard _heard;
    bricks::buttons::Ms _now = 0;

    void run(bricks::buttons::Ms duration) {
        for (const auto end = _now + duration; _now < end;) {
            _now += 20;
            _dpad.tick(_now, _held, _heard);
        }
    }

    /// Presses the buttons named, holds them `ms`, and lets them go together.
    void press(std::initializer_list<std::string_view> names, bricks::buttons::Ms ms) {
        for (const bool held : {true, false}) {
            for (const auto name : names) {
                std::size_t index = 0;

                while (dpad_buttons[index] != name)
                    ++index;

                _held[index] = held;
            }

            run(held ? ms : 800);
        }
    }

    /// The names heard since the last take, without presses and releases.
    std::vector<std::string> take() {
        auto names = std::exchange(_heard._names, {});
        std::erase_if(names, [](const std::string& name) {
            return name.ends_with("_pressed") || name.ends_with("_released");
        });
        return names;
    }
};

using Names = std::vector<std::string>;

void names(const char* fixture) {
    std::ifstream in(fixture);
    Names expected;

    for (std::string line; std::getline(in, line);)
        expected.push_back(line);

    Names actual;

    for (std::size_t index = 0; index < event_count; ++index) {
        std::string line(event_names[index].view());

        if (index == chord_event)
            line += " " + std::string(chord_parameter) + ":u8";

        actual.push_back(std::move(line));
    }

    require(actual == expected, "every event's name and parameter is the fixture's, in its order");
    require(std::set<std::string>(actual.begin(), actual.end()).size() == event_count, "and no two are alike");
    require(event_count == 26, "boot, 24 of the D-pad, its chord");
    require(std::set<std::string_view>(buttons.begin(), buttons.end()).size() == buttons.size(),
            "five buttons, each name once");
}

void gestures_of_the_dpad() {
    Deck deck;
    deck.press({"up"}, 100);
    require(deck.take() == Names{"up_clicked"}, "a click");
    deck.press({"right"}, 700);
    require(deck.take() == Names{"right_hold_started", "right_hold_ended"}, "a hold");

    deck._heard._names.clear();
    deck._held[2] = true;
    deck.run(100);
    require(deck._heard._names == Names{"left_pressed"}, "a press, at once");
    require(deck._dpad.status()[2] == bricks::buttons::Status::Pressed, "which reads 1");
    deck._held[2] = false;
    deck.run(800);
    deck.take();

    deck.press({"up", "down"}, 100);
    require(deck.take() == Names{"chord 3"}, "a chord: up is bit 0, down bit 1");
    deck.press({"left", "right"}, 100);
    require(deck.take() == Names{"chord c"}, "left and right are bits 2 and 3");
    deck.press({"up", "down", "left", "right"}, 100);
    require(deck.take() == Names{"chord f"}, "of all four");
}

void held_at_start() {
    Deck deck;
    deck._dpad = DPad({true, false, false, false}, 0);
    deck._held[0] = true;
    deck.run(1000);
    require(deck._heard._names.empty(), "a button held as the deck starts makes nothing");
    deck._held[0] = false;
    deck.run(1000);
    require(deck._heard._names.empty(), "nor does its release");
    deck.press({"up"}, 100);
    require(deck.take() == Names{"up_clicked"}, "but it counts once pressed again");
}

/// The chord's parameter, as the node takes it from the event; `boot` and a gesture have none.
void parameters() {
    const Input<chord_event> chord{._buttons = 0b0101};
    const auto given = chord.parameters();
    require(given.size() == 1 && given[0]._name == "buttons" && given[0]._value == 0b0101,
            "the chord gives its mask as its parameter buttons");
    require(Input<boot_event>::name == "boot", "BOOT's press is boot");
    static_assert(bricks::tet::ParameterizedEvent<Input<chord_event>>);
    static_assert(!bricks::tet::ParameterizedEvent<Input<boot_event>>);
    static_assert(!bricks::tet::ParameterizedEvent<Input<1>>);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: robodeck_inputs_tests <robodeck-events.txt>");
    names(argv[1]);
    gestures_of_the_dpad();
    held_at_start();
    parameters();
    std::cout << "RoboDeck inputs: names, clicks, holds, chords with their masks and buttons held at start passed\n";
}
