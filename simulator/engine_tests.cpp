#include "engine.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <limits>

using namespace bricks::tet::simulator;
namespace {
void require(bool condition, const char* why) {
    if (!condition)
        throw std::runtime_error(why);
}

void contains(const std::string& text, const std::string& expected) {
    if (text.find(expected) == std::string::npos) {
        std::cerr << text << '\n';
        throw std::runtime_error("missing: " + expected);
    }
}

template <typename Fn> void rejects(Fn fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return;
    }

    throw std::runtime_error("invalid request was accepted");
}

Scenario scenario() {
    return {.seed = 42,
            .range = 6,
            .devices = {{.name = "Referee", .class_name = "referee", .x = 0, .y = 0},
                        {.name = "Red", .class_name = "player", .x = 1.5, .y = 0, .values = {{"team", 0}}},
                        {.name = "Rose", .class_name = "player", .x = 3, .y = 0, .values = {{"team", 0}}},
                        {.name = "Blue", .class_name = "player", .x = 4.5, .y = 0, .values = {{"team", 1}}}}};
}

std::string round_trip(const std::vector<std::uint8_t>& package, const std::string& report = "") {
    Engine engine(package, scenario());
    engine.advance_to(3000);
    contains(engine.read_frame(), "\"shown\":\"open 1\"");
    contains(engine.read_frame(), "\"shown\":\"finished 0\"");
    require(!engine.dispatch(1, "pick"), "input before start must be gated");
    engine.command("start");
    engine.advance_to(4000);
    require(!engine.dispatch(1, "score"), "score guard must read real proximity state");
    for (unsigned device = 1; device < 4; ++device)
        require(engine.dispatch(device, "pick"), "pick runs the actual adapter");

    engine.advance_to(10000);
    for (unsigned step = 0; step < 5; ++step) {
        require(engine.dispatch(1, "score") && engine.dispatch(2, "score"), "red players score");
        engine.advance_to(10200 + 200 * step);
    }

    engine.advance_to(31000);
    require(!engine.dispatch(3, "claim"), "blue cannot claim the red score");
    require(engine.dispatch(1, "claim"), "red claims");
    engine.advance_to(41000);
    contains(engine.read_frame(), "\"shown\":\"open 0\"");
    contains(engine.read_frame(), "\"shown\":\"finished 1\"");
    contains(engine.read_frame(), "\"timelineEvents\":1");
    engine.command("pause");
    engine.advance_to(42000);
    require(!engine.dispatch(1, "pick"), "paused player cannot pick");
    require(engine.dispatch(0, "award-blue"), "arbitrary named root input remains available paused");
    engine.advance_to(52000);
    contains(engine.read_frame(), "\"timelineEvents\":2");
    contains(engine.read_frame(), "\"error\":null");
    contains(engine.export_trace(), "\"kind\":\"BroadcastSent\"");
    contains(engine.export_trace(), "\"kind\":\"PacketDelivered\"");
    rejects([&] { engine.advance_to(51999); });
    rejects([&] { engine.advance_to(std::numeric_limits<double>::quiet_NaN()); });
    rejects([&] { engine.advance_to(24.0 * 3600 * 1000 + 1); });
    rejects([&] { engine.dispatch(64, "pick"); });
    rejects([&] { engine.move(1, std::numeric_limits<double>::infinity(), 0); });
    rejects([&] { engine.command("unknown"); });
    engine.move(1, 200, 200);
    contains(engine.read_frame(), "\"x\":200,\"y\":200");
    if (!report.empty()) {
        std::ofstream output(report);
        output << "{\"frame\":" << engine.read_frame() << ",\"trace\":" << engine.export_trace() << '}';
    }

    return engine.export_trace();
}

void movement(const std::vector<std::uint8_t>& package) {
    using namespace std::chrono_literals;
    auto plan = scenario();
    plan.touch = 2;
    plan.near = 5;
    Engine engine(package, plan);
    std::size_t reached = 0;
    engine.start_objective_movement(1,
                                    {.objectives = {{.position = {10, 0}, .dwell_seconds = {}, .transitions = {{.target = 1}}},
                                                    {.position = {20, 0}}},
                                     .speed = {1, 1}},
                                    [&](std::size_t objective) { reached = objective; });
    engine.power(3, false);
    engine.advance_to(4000);
    contains(engine.read_frame(), "\"objective\":1,\"travelling\":true,\"taken\":false");
    contains(engine.read_frame(), "\"status\":\"Off\"");
    require(!engine.console("status").find("TET STATUS ") && !engine.console("what").find("TET ERROR what:"),
            "the root's console answers");
    engine.take_over(1, true);
    engine.move(1, 18, 0);
    engine.power(3, true);
    engine.advance_to(8000);
    contains(engine.read_frame(), "\"x\":18,\"y\":0");
    contains(engine.read_frame(), "\"taken\":true");
    engine.take_over(1, false);
    engine.advance_to(15000);
    require(reached == 1 && engine.read_frame().find("\"status\":\"Off\"") == std::string::npos, "it arrives");
}

void full_root(const std::vector<std::uint8_t>& package) {
    auto plan = scenario();
    for (auto& device : plan.devices)
        device.values.clear();

    Engine engine(package, plan);
    engine.advance_to(3000);
    engine.command("start");
    engine.advance_to(4000);
    for (unsigned device = 1; device < 4; ++device)
        require(engine.dispatch(device, "claim"), "full-root claim is an owner-history event");

    engine.advance_to(20000);
    require(engine.dispatch(0, "call"), "full-root organizer reads committed contributions");
    engine.advance_to(40000);
    contains(engine.read_frame(), "\"shown\":\"rounds=1\"");
    // The call pushes the rounds before it (atomic events), so the first round carries 0.
    contains(engine.read_frame(), "\"shown\":\"heard=1 last=0\"");
    std::cout << "Real full-root archived histories and notification reactions passed\n";
}

void control_root(const std::vector<std::uint8_t>& package) {
    Scenario plan{.seed = 7,
                  .range = 35,
                  .devices = {{.name = "Root", .class_name = "", .x = 0, .y = 0},
                              {.name = "Red player", .class_name = "player", .x = 15, .y = 0},
                              {.name = "Blue player", .class_name = "player", .x = 25, .y = 15}}};
    Engine engine(package, plan);
    engine.advance_to(3000);
    contains(engine.read_frame(), "\"status\":\"Loaded\"");
    contains(engine.read_frame(), "\"className\":\"\"");
    engine.command("start");
    engine.advance_to(4500);
    require(engine.dispatch(1, "discover"), "resident plays with a control-only root");
    engine.advance_to(5500);
    require(engine.dispatch(2, "discover"), "second resident plays with a control-only root");
    contains(engine.read_frame(), "Discoveries: 1");
    std::cout << "Control-only root and real Studio starter package passed\n";
}

std::vector<std::uint8_t> binary(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("cannot read package");

    return {std::istreambuf_iterator<char>(input), {}};
}
} // namespace
int main(int argc, char** argv) {
    require(argc >= 2 && argc <= 5, "expected golden fixture path");
    std::ifstream input(argv[1]);
    const std::string hex{std::istreambuf_iterator<char>(input), {}};
    const auto package = Engine::decode_hex(hex);
    contains(Engine::inspect_package(package), "\"name\":\"player\"");
    Engine whole(package, scenario());
    Engine split(package, scenario());
    whole.advance_to(3000);
    for (unsigned time = 0; time <= 3000; time += 5)
        split.advance_to(time);

    require(whole.read_frame() == split.read_frame() && whole.export_trace() == split.export_trace(),
            "advanceTo chunk size must not change rendering, device state or network scheduling");
    movement(package);
    require(round_trip(package, argc >= 3 ? argv[2] : "") == round_trip(package),
            "same seed and actions must produce identical Schwi trace");
    rejects([] { Engine::decode_hex("G0"); });
    rejects([] { Engine::decode_hex("0"); });
    auto duplicate = scenario();
    duplicate.devices[0].mac = duplicate.devices[1].mac = 3;
    rejects([&] { Engine engine(package, duplicate); });
    if (argc >= 4)
        full_root(binary(argv[3]));

    if (argc >= 5)
        control_root(binary(argv[4]));

    std::cout << "Real TET partial-root round trip and deterministic simulator checks passed\n";
}
