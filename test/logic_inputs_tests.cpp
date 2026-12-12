// A Logic board's events (docs/devices.md): every name and parameter is the one in test/fixtures/logic-events.txt,
// which the TypeScript device types also check; and the crosses' bricks button groups, driven on scripted timelines,
// make the events a game's adapter names, a chord with the mask of its buttons, two crosses never one chord.
#include "../devices/logic/inputs.hpp"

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

using namespace bricks::tet::logic;

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

/// What the board's hardware tells the node: each event's name, and a chord's mask in hex after it.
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

/// The board's two crosses, ticked every 20 ms as the main loop does.
struct Board {
    std::array<Cross, 2> _crosses{Cross({}, 0, 0), Cross({}, 0, 1)};
    std::array<std::array<bool, cross_size>, 2> _held{};
    Heard _heard;
    bricks::buttons::Ms _now = 0;

    void run(bricks::buttons::Ms duration) {
        for (const auto end = _now + duration; _now < end;) {
            _now += 20;

            for (std::size_t cross = 0; cross < 2; ++cross)
                _crosses[cross].tick(_now, _held[cross], _heard);
        }
    }

    /// Presses the buttons named, holds them `ms`, and lets them go together.
    void press(std::initializer_list<std::string_view> names, bricks::buttons::Ms ms) {
        for (const bool held : {true, false}) {
            for (const auto name : names) {
                std::size_t index = 0;

                while (buttons[index] != name)
                    ++index;

                _held[index / cross_size][index % cross_size] = held;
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

        if (is_chord(index))
            line += " " + std::string(chord_parameter) + ":u8";

        actual.push_back(std::move(line));
    }

    require(actual == expected, "every event's name and parameter is the fixture's, in its order");
    require(std::set<std::string>(actual.begin(), actual.end()).size() == event_count, "and no two are alike");
    require(event_count == 62, "60 of buttons, a chord of each cross");
    require(std::set<std::string_view>(buttons.begin(), buttons.end()).size() == buttons.size(),
            "ten buttons, each name once");
}

void gestures_of_the_crosses() {
    Board board;
    board.press({"left_up"}, 100);
    require(board.take() == Names{"left_up_clicked"}, "a click");
    board.press({"right_enter"}, 700);
    require(board.take() == Names{"right_enter_hold_started", "right_enter_hold_ended"}, "a hold");

    board._heard._names.clear();
    board._held[0][4] = true;
    board.run(100);
    require(board._heard._names == Names{"left_enter_pressed"}, "a press, at once");
    require(board._crosses[0].status()[4] == bricks::buttons::Status::Pressed, "which reads 1");
    board._held[0][4] = false;
    board.run(800);
    board.take();

    board.press({"left_up", "left_down"}, 100);
    require(board.take() == Names{"left_chord 3"}, "a chord of one cross: up is bit 0, down bit 1");
    board.press({"right_left", "right_right", "right_enter"}, 100);
    require(board.take() == Names{"right_chord 1c"}, "of three: left, right and enter are bits 2, 3 and 4");
    board.press({"left_up", "left_down", "left_left", "left_right", "left_enter"}, 100);
    require(board.take() == Names{"left_chord 1f"}, "of all five");
    board.press({"left_enter", "right_enter"}, 100);
    require(board.take() == Names{"left_enter_clicked", "right_enter_clicked"}, "two crosses make no chord");
}

void held_at_start() {
    Board board;
    board._crosses[0] = Cross({true, false, false, false, false}, 0, 0);
    board._held[0][0] = true;
    board.run(1000);
    require(board._heard._names.empty(), "a button held as the board starts makes nothing");
    board._held[0][0] = false;
    board.run(1000);
    require(board._heard._names.empty(), "nor does its release");
    board.press({"left_up"}, 100);
    require(board.take() == Names{"left_up_clicked"}, "but it counts once pressed again");
}

/// A chord's parameter, as the node takes it from the event; a gesture has none.
void parameters() {
    const Input<chord_event(1)> chord{._buttons = 0b10010};
    const auto given = chord.parameters();
    require(given.size() == 1 && given[0]._name == "buttons" && given[0]._value == 0b10010,
            "a chord gives its mask as its parameter buttons");
    require(Input<chord_event(1)>::name == "right_chord", "by the cross's chord event");
    static_assert(bricks::tet::ParameterizedEvent<Input<chord_event(0)>>);
    static_assert(!bricks::tet::ParameterizedEvent<Input<0>>);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: logic_inputs_tests <logic-events.txt>");
    names(argv[1]);
    gestures_of_the_crosses();
    held_at_start();
    parameters();
    std::cout << "Logic inputs: names, clicks, holds, chords of each cross with their masks and buttons held at start "
                 "passed\n";
}
