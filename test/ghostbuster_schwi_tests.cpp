// GhostBuster (ts/games/ghostbuster) through Node over the Schwi radio, once under a partial root and once under a full
// one, the root playing the organizer. One device of each class and a second pack: a charger refills a pack at touch, a
// beam leaves a ghost untouched, an angry ghost drains a pack in reach and an artefact near it, and two packs beaming
// together charge an artefact that one alone cannot. A second artefact, out of reach at first, is charged alone while
// the first fades, then both together, until both are green at the same time: the players' win, which the organizer
// judges by eye. The game has no portals and no win of its own.
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

enum : std::size_t { Root, Charger, Ghost, Artefact, Pat, Quin, LateArtefact, Count };

/// The class each device declares.
constexpr std::array<const char*, Count> classes{"game", "charger", "ghost", "artefact", "pack", "pack", "artefact"};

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
    // As on a device: a 576 KiB journal (docs/storage.md).
    esp_partition_t journal{144 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;

    Resident(std::size_t i, tet::RootType root)
        : index(i), skew(1000 + 333'333 * i), random(i) {
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", classes[index], MeshNetwork::payload_bytes, index == Root,
            [this] { return random(); }, root);
        network->serve(*node);
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + skew;
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 12.5 m: tet's default thresholds, the
/// original's −50 and −70 dBm, make up to 5 m touch and up to 10 m near. The root in the middle reaches everyone 9 m
/// out; devices on opposite sides do not hear each other.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -80.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint16_t setup = 1;

    explicit Field(tet::RootType root) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}, root]() mutable { return State{.resident = std::make_unique<Resident>(index++, root)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->network->heard(mac(event.source.value), event.payload, dbm(event.rssi));
            }));

        // The charger north, the ghost south, the artefact east; the packs with the root in the middle; the late artefact
        // out of reach.
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 9}, {0, -9}, {9, 0}, {0, 0}, {0, 0}, {100, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        // The original's values.
        const auto index = tet::decode_package_index(package);
        const auto values = [&](std::initializer_list<std::pair<const char*, std::uint32_t>> named) {
            std::vector<tet::Setup::Value> out;

            for (const auto& [name, value] : named) {
                const auto key =
                    std::ranges::find(index.keys, std::string_view(name), [](const auto& k) { return k.name; });
                require(key != index.keys.end(), "a GhostBuster setup key");
                out.push_back({.key = key->key, .value = value});
            }

            return out;
        };
        const tet::Setup plan{
            .number = 1,
            .name = "ghostbuster",
            .game = index.name,
            .rows = {{.match = tet::Setup::Row::mac_match,
                      .id = mac(Artefact),
                      .values = values({{"chargeRate", 1}, {"drainRate", 2}})},
                     {.match = tet::Setup::Row::mac_match,
                      .id = mac(LateArtefact),
                      .values = values({{"chargeRate", 2}, {"drainRate", 2}})}}};

        // Every device was prepared near the root: it has the game and the setup.
        for (std::size_t i = 0; i < Count; ++i) {
            node(i).library().put(package);
            node(i).library().put(tet::encode(plan));
        }
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.network->bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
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

    /// Device `i`'s button, held or released.
    void hold(std::size_t i, bool held) {
        node(i).hardware().set("button", held ? 1 : 0);
    }

    bool input(std::size_t i, const std::string& name) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(name, local); });
        return applied;
    }

    std::string shown(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown.value_or("");
    }

    /// A state value, by its name in the render.
    std::uint64_t value(std::size_t i, const std::string& word) {
        const auto text = shown(i);
        const auto at = text.find(word + "=");
        require(at != std::string::npos, "the device renders the word");
        return std::stoull(text.substr(at + word.size() + 1));
    }

    /// Passes time a second at a time until `done`, for at most `limit`; whether it got done.
    bool settle(const std::function<bool()>& done, std::chrono::milliseconds limit = 30'000ms) {
        for (auto waited = 0ms; !done(); waited += 1000ms) {
            if (waited >= limit)
                return false;

            pass(1000ms);
        }

        return true;
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the default mode plays as a partial session");
        return *out;
    }
};

void play(tet::RootType root, const char* kind) {
    Field field(root);
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 1; i < LateArtefact; ++i)
        require(field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).partial(),
                "every device plays");

    for (const auto i : {Ghost, Pat, Quin})
        field.hold(i, false);

    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(field.value(Pat, "charge") == 0 && field.shown(Artefact).starts_with("red"), "packs start empty");
    require(field.shown(Charger) == "charger", "a charger says what it is");
    field.hold(Pat, true);
    field.pass(2000ms);
    require(field.value(Pat, "beam") == 0, "an empty pack does not beam");
    field.hold(Pat, false);

    // At touch of the charger the pack refills; there it beams and stays full.
    field.move(Pat, {1, 9});
    require(field.settle([&] { return field.value(Pat, "charge") == 360; }, 15'000ms), "the charger refills the pack");
    field.hold(Pat, true);
    field.pass(3000ms);
    require(field.value(Pat, "beam") == 1 && field.value(Pat, "charge") >= 340, "it beams, refilled at the charger");
    field.hold(Pat, false);
    field.pass(2000ms);
    require(field.value(Pat, "beam") == 0, "released, the beam is off");

    // The beam repels ghosts in the players' rules only: a ghost beamed at changes nothing and makes no record.
    field.move(Pat, {1, -9});
    field.hold(Pat, true);
    const auto ghost_records = field.run(Ghost).records().made();
    // The charger, out of reach, still counts until it leaves, 3 s after it was last heard.
    field.pass(8000ms);
    const auto beamed = field.value(Pat, "charge");
    require(field.value(Pat, "beam") == 1 && beamed < 330, "Pat beams at the ghost, draining ten a second");
    require(field.run(Ghost).records().made() == ghost_records && field.value(Ghost, "angry") == 0,
            "the ghost is not affected");
    field.hold(Pat, false);

    // An angry ghost drains a pack in reach, from 9 m too (near, the original's −70 dBm).
    field.move(Pat, {0, 0});
    field.hold(Ghost, true);
    require(field.settle([&] { return field.value(Ghost, "angry") == 1; }, 3000ms), "the ghost's button angers it");
    require(field.settle([&] { return field.value(Pat, "charge") == 0; }, 8000ms), "an angry ghost drains Pat");
    field.hold(Ghost, false);
    require(field.settle([&] { return field.value(Ghost, "angry") == 0; }, 3000ms), "released, it calms");

    // The organizer makes the artefacts smaller, so green at 90, and Right raises the charge rate to 2. One beam then
    // adds the 4 a second that the artefact fades, two beams twice as much.
    const auto change = [&](const char* param, std::uint32_t value) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.change(param, value, local); });
    };
    change("artefact.capacity", 100);
    require(field.input(Artefact, "right") && field.value(Artefact, "chargeRate") == 2, "Right raises the charge rate");
    field.move(Pat, {1, 9});
    field.move(Quin, {-1, 9});
    require(field.settle([&] { return field.value(Pat, "charge") == 360 && field.value(Quin, "charge") == 360; }, 15'000ms),
            "both refill");
    field.move(Pat, {9, 1});
    field.hold(Pat, true);
    field.pass(10'000ms);
    require(field.value(Artefact, "charge") <= 8 && field.value(Artefact, "beams") == 1, "one beam does not charge it");
    field.move(Quin, {9, -1});
    field.hold(Quin, true);
    require(field.settle([&] { return field.shown(Artefact).starts_with("green"); }, 30'000ms), "two beams do: green");
    require(field.value(Artefact, "charge") >= 90, "at 90 % of its capacity");
    change("pack.drain", 0);
    change("pack.fireDrain", 0);
    field.move(Charger, {9, 2});

    // The late one is charged alone, while the first fades below the goal: never both green at once.
    field.move(LateArtefact, {7, 8});
    require(field.settle([&] { return field.node(LateArtefact).status() == tet::test::Node::Status::Loaded; }, 30'000ms),
            "it joins");
    field.move(Pat, {7, 8});
    field.move(Quin, {7, 8});
    require(field.settle([&] { return field.shown(LateArtefact).starts_with("green"); }, 60'000ms), "it is charged");
    require(field.shown(Artefact).starts_with("red"), "the first has faded");

    // Between them both are beamed at, and both are green at the same time: the players' win, for the organizer to see.
    field.move(Pat, {8, 4});
    field.move(Quin, {8, 4});
    require(field.settle([&] { return field.shown(Artefact).starts_with("green") && field.shown(LateArtefact).starts_with("green"); },
                         60'000ms),
            "every artefact green at once");
    require(field.shown(Root).find("won") == std::string::npos, "the game keeps no win");
    field.hold(Pat, false);
    field.hold(Quin, false);
    change("pack.drain", 1);
    change("pack.fireDrain", 5);
    require(field.value(LateArtefact, "charge") > 0 && field.input(LateArtefact, "enter") &&
                field.value(LateArtefact, "charge") == 0,
            "Enter empties it");

    // An angry ghost near the artefact empties it at 200 a second.
    field.move(Ghost, {9, -1});
    field.hold(Ghost, true);
    require(field.settle([&] { return field.value(Artefact, "charge") == 0; }, 5000ms), "an angry ghost drains it");
    require(field.shown(Artefact).starts_with("red"), "red again");
    field.hold(Ghost, false);

    // The organizer's other buttons: left lowers the charge rate, up and down change the fade.
    require(field.input(Artefact, "left") && field.value(Artefact, "chargeRate") == 1, "Left lowers the charge rate");
    require(field.input(Artefact, "up") && field.value(Artefact, "drainRate") == 3, "Up raises the fade");
    require(field.input(Artefact, "down") && field.value(Artefact, "drainRate") == 2, "Down lowers it");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "ghostbuster under a " << kind << " root: every artefact green at once; records pack "
              << field.run(Pat).records().made() << ", artefact " << field.run(Artefact).records().made() << ", ghost "
              << field.run(Ghost).records().made() << "\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: ghostbuster_schwi_tests <bayou-js-dir>");
    package = read_package(argv[1], "ghostbuster");
    play(tet::RootType::Partial, "partial");
    play(tet::RootType::Full, "full");
    std::cout << "GhostBuster over Schwi passed\n";
}
