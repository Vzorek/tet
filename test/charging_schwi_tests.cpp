// The charging example through Node over the Schwi radio (tet/docs/neighborhood-interactions.md): players walk up to
// chargers and away, so chargers enter and leave their neighborhood by signal strength, open and close, and a pause
// holds entering back until the run resumes. A button binds the nearest open charger; another copies the device id a
// charger advertises into a device id field.
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

using namespace bricks::tet::test;
namespace tet = bricks::tet;
using Node = tet::test::BasicNode<>;
using Status = Node::Status;

/// Owner ids are positions by MAC plus two: the base 2, chargers 3 and 4, players 5 and 6.
enum : std::size_t { Root, ChargerA, ChargerB, Pat, Quin, Count };

std::vector<std::uint8_t> package;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", Router::max_payload_size, index == Root, [this] { return random(); });
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
        });
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + skew;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 6 m: the example's thresholds make up
/// to 1 m touch and up to 3 m near, with half a metre of hysteresis.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    Field() {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload, dbm(event.rssi));
            }));

        // The base in the middle, 5 m from each charger and player: no player hears a charger yet.
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 5}, {0, -5}, {5, 0}, {-5, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.name = "charging",
                              .revision = 1,
                              .game = index.name,
                              .entries = {{.mac = mac(Root), .class_name = "base"},
                                          {.mac = mac(ChargerA), .class_name = "charger"},
                                          {.mac = mac(ChargerB), .class_name = "charger"},
                                          {.mac = mac(Pat), .class_name = "player"},
                                          {.mac = mac(Quin), .class_name = "player"}}};

        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(package);

        setup = node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    Node& node(std::size_t i) {
        return *resident(i).node;
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) { node(i).poll(local); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    void move(std::size_t i, schwi::Position to) {
        sim.set_position(nodes[i], to);
    }

    bool input(std::size_t i, const std::string& name) {
        bool applied = false;
        act(i, [&](Node& n, std::uint64_t local) { applied = n.input(name, local); });
        return applied;
    }

    std::string shown(std::size_t i) {
        act(i, [](Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown.value_or("");
    }

    /// A player's state word, by its name in the render.
    /// A rendered value: a word, or a device id field's 6-byte id.
    std::uint64_t player(std::size_t i, const std::string& word) {
        const auto text = shown(i);
        const auto at = text.find(word + "=");
        require(at != std::string::npos, "the player renders the word");
        return std::stoull(text.substr(at + word.size() + 1));
    }
};

void walk() {
    Field field;
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).partial(), "every device plays");

    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(5000ms);
    require(field.player(Pat, "docked") == 0 && field.player(Quin, "docked") == 0, "far chargers dock nobody");
    require(!field.input(Pat, "arrive"), "no button makes an arrival");

    // Pat walks up to charger A: it enters, at touch and open.
    field.move(Pat, {1, 5});
    field.pass(3000ms);
    require(field.player(Pat, "docked") == 1 && field.player(Pat, "station") == mac(ChargerA),
            "Pat docks at charger A, its station the charger's MAC");
    require(field.input(Pat, "draw") && field.player(Pat, "charge") == 10, "and draws from it");

    // A names itself its warden, a device id it advertises in its six bytes; Pat copies it from the charger it binds.
    require(field.input(ChargerA, "guard"), "A guards");
    field.pass(2000ms);
    require(field.input(Pat, "watch") && field.player(Pat, "ward") == mac(ChargerA),
            "Pat's device id field holds A's 6-byte id, as A advertised it");
    require(!field.input(Pat, "watch"), "and keeps it");

    // Pat walks off: still in reach, but far once its smoothed strength passes the hysteresis, so it leaves the dock;
    // the nearest open charger is still A.
    field.move(Pat, {4.5, 5});
    field.pass(8000ms);
    require(field.player(Pat, "undocked") == 1, "Pat undocks when A is far");
    require(field.input(Pat, "draw") && field.player(Pat, "charge") == 20, "draw binds any open charger in reach");

    // A closes: Quin walking up does not dock until it opens.
    require(field.input(ChargerA, "close"), "A closes");
    field.move(Quin, {-1, 5});
    field.pass(3000ms);
    require(field.player(Quin, "docked") == 0, "a closed charger docks nobody");
    require(field.input(ChargerA, "open"), "A opens");
    field.pass(3000ms);
    require(field.player(Quin, "docked") == 1, "Quin docks once it is open");

    // Paused: Pat walks to charger B and docks only when the run resumes.
    field.act(Root, [](Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    field.move(Pat, {1, -5});
    field.pass(5000ms);
    require(field.player(Pat, "docked") == 1, "nothing enters while paused");
    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(field.player(Pat, "docked") == 2 && field.player(Pat, "station") == mac(ChargerB), "B enters at resume");

    // Pat walks out of everyone's reach: B is not heard for the leave time.
    field.move(Pat, {40, 40});
    field.pass(6000ms);
    require(field.player(Pat, "undocked") == 2, "a charger not heard for 4 s left");
    require(!field.input(Pat, "draw"), "nobody to draw from");

    // Quin surveys: the best level among the chargers it hears, every one heard in the last 10 s.
    require(field.input(ChargerB, "boost"), "B boosts its level");
    field.move(Quin, {0, 0});
    field.pass(3000ms);
    require(field.input(Quin, "survey") && field.player(Quin, "best") == 20, "the best level in reach");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: charging_schwi_tests <charging/package.bin>");
    std::ifstream input(argv[1], std::ios::binary);
    package.assign(std::istreambuf_iterator<char>(input), {});
    walk();
    std::cout << "charging over Schwi passed\n";
}
