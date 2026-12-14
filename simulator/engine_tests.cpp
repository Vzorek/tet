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
            .devices = {{.name = "Referee", .class_name = "game", .x = 0, .y = 0},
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

/// Device `device`'s first value in a frame: its code and value.
std::pair<std::uint32_t, std::uint32_t> first_field(const std::string& frame, std::size_t device) {
    auto at = frame.find("{\"index\":" + std::to_string(device) + ",");
    at = frame.find("\"fields\":[[", at);
    require(at != std::string::npos, "the device has values");
    at += 11;
    const auto comma = frame.find(',', at);
    return {static_cast<std::uint32_t>(std::stoul(frame.substr(at, comma - at))),
            static_cast<std::uint32_t>(std::stoul(frame.substr(comma + 1)))};
}

/// Provisioning (docs/sessions.md) through the root's console: before the first start, devices show what their render
/// makes of it (`game.provisioning`) and take no input; the organizer sets a value of a device under a partial root; no start until it ends.
void provisioning(const std::vector<std::uint8_t>& package) {
    Engine engine(package, scenario());
    engine.advance_to(3000);
    contains(engine.console("provision on"), "TET OK provision");
    contains(engine.console("status"), "running=0 started=0 provisioning=1");
    engine.advance_to(5000);
    contains(engine.read_frame(), "\"provisioning\":true");
    contains(engine.read_frame(), "\"shown\":\"finished 0\"");
    require(!engine.dispatch(1, "pick"), "no input in provisioning");
    contains(engine.console("start"), "TET ERROR start: leave provisioning first");

    // Red's first value, one more than it is; Red has no reader, so the value is hers.
    const auto frame = engine.read_frame();
    const auto [code, value] = first_field(frame, 1);
    auto at = frame.find("\"mac\":\"", frame.find("{\"index\":1,")) + 7;
    std::string mac = frame.substr(at, frame.find('"', at) - at);
    std::erase(mac, ':');
    contains(engine.console("correct " + mac + " " + std::to_string(code) + " " + std::to_string(value + 1)),
             "TET OK correct 1");
    engine.advance_to(8000);
    require(first_field(engine.read_frame(), 1).second == value + 1, "the device took the organizer's value");
    contains(engine.console("corrections"), "TET CORRECTION 1 " + mac + " pending");

    contains(engine.console("provision off"), "TET OK provision");
    contains(engine.console("corrections"), "TET CORRECTION 1 " + mac + " sent");
    contains(engine.console("correct " + mac + " " + std::to_string(code) + " 0"), "TET ERROR correct:");
    engine.advance_to(9000);
    contains(engine.read_frame(), "\"provisioning\":false");
    contains(engine.console("start"), "TET OK start");
    engine.advance_to(10000);
    require(engine.dispatch(1, "pick"), "and the game goes on");
    std::cout << "Provisioning through the root's console passed\n";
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
        require(engine.dispatch(device, "claim"), "a full-root claim is an event");

    engine.advance_to(20000);
    require(engine.dispatch(0, "call"), "the full root's organizer reads the claims");
    engine.advance_to(40000);
    contains(engine.read_frame(), "\"shown\":\"rounds=1\"");
    // The call pushes the rounds before it (atomic events), so the first round carries 0.
    contains(engine.read_frame(), "\"shown\":\"heard=1 last=0\"");
    std::cout << "A game with a full root and its timeline event reactions passed\n";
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
    provisioning(package);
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
