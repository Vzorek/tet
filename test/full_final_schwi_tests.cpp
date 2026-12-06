// Local effects are final under a full root (tet/docs/neighborhood-interactions.md#local-effects-are-final), through
// Node over the Schwi radio: the full-ghosts example, its house (the singleton, with the global `lights`) played on the
// root and two player devices. A bust reads the lights as the player last heard them published (`observe.global`,
// with the owner's game time at publishing); its ectoplasm is final, its score tentative. A player out of reach busts
// after the house switched the lights off: the root keeps the ectoplasm, drops the score at commit and runs the merge
// action. The root may not send an operation into a player's history under remoteReconciliation "never"; under
// "duringPause" (full-ghosts-paused) only while the game is paused, and a device takes it only while it knows the game
// is paused.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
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

enum : std::size_t { Root, Ann, Ben, Count };

/// The player class's state words, its fields in name order.
enum : std::size_t { Ecto, Late, Score };

/// The player class's events: bust (1) records the lights and when they were published, then its game time.
constexpr std::uint32_t reset = 2;

std::filesystem::path archive_root;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

/// Owner ids follow the setup sorted by MAC: the root (the house) 2, the players 3 and 4.
constexpr std::uint32_t owner(std::size_t index) {
    return static_cast<std::uint32_t>(index + 2);
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::filesystem::path archive;
    std::uint64_t skew;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    Resident(std::size_t i, std::filesystem::path directory)
        : index(i), archive(std::move(directory)), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        // The root replays the players' class and plays the house itself: two engines.
        if (index == Root)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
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

struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    Field(const std::filesystem::path& directory, const std::vector<std::uint8_t>& package) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}, directory]() mutable {
                return State{.resident = std::make_unique<Resident>(index++, directory)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            near(i);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.name = "ghosts",
                              .revision = 1,
                              .game = index.name,
                              .entries = {{.mac = mac(Root), .class_name = "house"},
                                          {.mac = mac(Ann), .class_name = "player"},
                                          {.mac = mac(Ben), .class_name = "player"}}};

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

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    void near(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1.5 * static_cast<double>(i), .y = 0.0});
    }

    void away(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0, .y = 0.0});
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

    void open() {
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(3000ms);
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    bool input(std::size_t i, const std::string& event) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(event, local); });
        return applied;
    }

    /// The root's operation `reset` into a player's history.
    bayou::Result reset_from_root(std::size_t i) {
        auto result = bayou::Result::Invalid;
        act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            result = n.submit(owner(i), bayou::SessionGame::Payload{reset}, local);
        });
        return result;
    }

    const bayou::SessionReplica& history(std::size_t holder, std::size_t i) {
        const auto* replica = node(holder).owner(owner(i));
        require(replica != nullptr, "the history is held");
        return *replica;
    }

    /// Value `index` of owner `i`'s history on `holder`, read by its class's layout: its view, or its committed view.
    std::uint32_t value(std::size_t holder, std::size_t i, std::size_t index) {
        return node(holder).owner_game(owner(i))->value(history(holder, i).view(), index);
    }

    std::uint32_t committed(std::size_t holder, std::size_t i, std::size_t index) {
        return node(holder).owner_game(owner(i))->value(history(holder, i).committed_view(), index);
    }

    /// Passes time a second at a time until `done`, for at most `limit`; whether it got done.
    bool settle(const std::function<bool()>& done, std::chrono::milliseconds limit = 120'000ms) {
        for (auto waited = 0ms; !done(); waited += 1000ms) {
            if (waited >= limit)
                return false;

            pass(1000ms);
        }

        return true;
    }

    /// The root committed every operation of a player's history and the player holds the committed state.
    bool agreed(std::size_t i) {
        const auto& root = history(Root, i);
        const auto& progress = root.progress();
        return progress.committed == progress.received[0] + progress.received[1] &&
               root.view() == root.committed_view() &&
               history(i, i).view() == root.committed_view();
    }
};

/// The house's lights as `i` heard them published, with the owner's game time when it published them.
std::optional<bayou::PublicationTraffic::Value> lights(Field& field, std::size_t i) {
    const auto* run = field.node(i).full();
    require(run != nullptr, "a full run is loaded");
    return run->publications().global(owner(Root), 0x1'0000 + 1);
}

void final_effects(const std::vector<std::uint8_t>& package) {
    Field field(archive_root / "never", package);
    field.open();

    // The house publishes its lights; a player records them, as heard, with each bust.
    // Republished every refresh, each time with the owner's game time then.
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1 && lights(field, Ann)->time; }),
            "a global value carries the owner's game time at publishing");
    require(field.input(Ann, "bust"), "a bust with the lights on");
    require(field.settle([&] { return field.agreed(Ann); }), "the root commits it");
    require(field.committed(Root, Ann, Ecto) == 1 && field.committed(Root, Ann, Score) == 1,
            "the bust counts for the team");

    // Ann is out of reach when the house switches the lights off; she still sees them on and busts.
    field.away(Ann);
    field.pass(2000ms);
    require(field.input(Root, "off"), "the house switches the lights off");
    field.pass(2000ms);
    require(field.input(Ann, "bust"), "Ann busts with the lights she heard");
    require(field.value(Ann, Ann, Ecto) == 2 && field.value(Ann, Ann, Score) == 2, "on her device the bust is whole");

    // Ben heard the lights go off: his guard fails on his device, and nothing is made.
    require(field.settle([&] { return lights(field, Ben) && lights(field, Ben)->value == 0; }), "Ben heard them go off");
    require(!field.input(Ben, "bust"), "a bust with the lights off is refused on the device");

    // The root commits its own operations after the commit timeout, as nothing else seals its history.
    require(field.settle([&] { return field.committed(Root, Root, 0) == 0; }), "the root commits the off");

    // Back in reach, the root judges Ann's bust against the house's committed lights: off. It keeps the final part
    // (the ectoplasm), drops the tentative one (the score) and runs the merge action (a late bust).
    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root commits the late bust and Ann adopts it");
    require(field.committed(Root, Ann, Ecto) == 2, "the ectoplasm is final");
    require(field.committed(Root, Ann, Score) == 1, "the score of the late bust is dropped");
    require(field.committed(Root, Ann, Late) == 1, "the merge action counts it as late");

    // Under remoteReconciliation "never" the root writes no device's history.
    require(field.reset_from_root(Ann) == bayou::Result::Invalid, "the root may not send an operation down");
    field.pass(3000ms);
    require(field.value(Ann, Ann, Ecto) == 2, "the player's state stays its own");
    std::cout << "local effects are final: ecto " << field.committed(Root, Ann, Ecto) << ", score "
              << field.committed(Root, Ann, Score) << ", late " << field.committed(Root, Ann, Late) << "\n";
}

void during_pause(const std::vector<std::uint8_t>& package) {
    Field field(archive_root / "during-pause", package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root commits it");

    // While the game runs the root may not correct a player; while it is paused it may, and the player takes it.
    require(field.reset_from_root(Ann) == bayou::Result::Invalid, "no root operation while the game runs");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);
    require(field.reset_from_root(Ann) == bayou::Result::Applied, "a root operation while paused");
    require(field.settle([&] { return field.agreed(Ann) && field.value(Ann, Ann, Ecto) == 0; }),
            "the player adopts the root's correction during the pause");
    require(field.committed(Root, Ann, Score) == 1, "the correction writes only what it writes");
    std::cout << "remote reconciliation during a pause: the root's reset committed\n";
}

/**
 * Under "duringPause" a device takes the root's operations only while it is paused. Ann is out of
 * reach for the whole of a pause in which the root resets her: she never learns of that pause. Back in reach while the
 * game runs, she holds the reset unacknowledged and plays on; at the next pause she knows of she adopts it.
 */
void held_until_the_next_pause(const std::vector<std::uint8_t>& package) {
    Field field(archive_root / "held", package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root commits it");

    field.away(Ann);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);
    require(field.reset_from_root(Ann) == bayou::Result::Applied, "the root resets Ann while paused");
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);

    // In reach again while the game runs: the reset waits on her device, and she plays on.
    field.near(Ann);
    field.pass(20'000ms);
    require(field.value(Ann, Ann, Ecto) == 1, "no correction mid-play");
    require(field.history(Root, Ann).progress().received[0] == 1, "the root holds its reset");
    require(field.history(Ann, Ann).progress().received[0] == 0, "Ann does not take it while she plays");
    require(field.input(Ann, "bust"), "Ann busts again");
    field.pass(10'000ms);
    require(field.value(Ann, Ann, Ecto) == 2, "her own bust applies at once");
    require(field.history(Ann, Ann).progress().received[0] == 0, "still no correction");

    // The next pause she knows of: she takes the reset, ordered before her second bust.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    require(field.settle([&] { return field.agreed(Ann) && field.history(Ann, Ann).progress().received[0] == 1; }),
            "Ann adopts the reset at the next pause");
    require(field.value(Ann, Ann, Ecto) == 1, "the reset, then her second bust");
    std::cout << "duringPause: a reset heard mid-play waited for the next pause\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_final_schwi_tests <bayou-js-dir>");
    char pattern[] = "/tmp/tet-full-final-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive_root = directory;
    final_effects(read_package(argv[1], "full-ghosts"));
    during_pause(read_package(argv[1], "full-ghosts-paused"));
    held_until_the_next_pause(read_package(argv[1], "full-ghosts-paused"));
    std::filesystem::remove_all(archive_root);
    std::cout << "Final local effects under a full root passed\n";
}
