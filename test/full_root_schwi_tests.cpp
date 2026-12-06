// A game with a full root and a root class through Node over the Schwi radio
// (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root): the full-claims example, its referee on a
// full root and three player devices. A claim is a stable event of the player's history that adds to the claims LVar;
// the organizer's call is a root event that reads it and pushes a timeline event for every resident, and each
// resident's reaction is an operation of its own history. Covers the root event's LVar threshold, reactions committed
// once, a resident that missed the push and catches up, and a root restart replaying to the same state. A game with a
// full root has no requests.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
namespace partial = tet::partial;
using namespace tet::test;
using Status = tet::test::Node::Status;

/// Everyone in reach of everyone, unless moved away.
enum : std::size_t { Root, Ann, Ben, Cat, Count };

/// The player class's fields; its hidden timeline event number follows them (`JsGame::timeline_events`).
enum : std::size_t { Heard, Last };

std::vector<std::uint8_t> package;
std::filesystem::path archive_root;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

/// Owner ids follow the setup sorted by MAC: the root 2, the player devices 3 to 5.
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
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    std::map<std::uint8_t, std::size_t> sent; ///< Frames by tag.

    Resident(std::size_t i, std::filesystem::path directory)
        : index(i), archive(std::move(directory)), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        // The root replays the players' class and plays the referee itself: two engines.
        if (index == Root)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            ++sent[bytes[0]];
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            ++sent[bytes[0]];
            router->send(packet(bytes), 0);
        };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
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

    explicit Field(const std::filesystem::path& directory) {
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
        const tet::Setup plan{.name = "claims",
                              .revision = 1,
                              .game = index.name,
                              .entries = {{.mac = mac(Root), .class_name = "referee"},
                                          {.mac = mac(Ann), .class_name = "player"},
                                          {.mac = mac(Ben), .class_name = "player"},
                                          {.mac = mac(Cat), .class_name = "player"}}};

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

    const tet::FullRun& run(std::size_t i) {
        const auto* out = node(i).full();
        require(out != nullptr, "a full run is loaded");
        return *out;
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

    void create() {
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(3000ms);
    }

    void start() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    /// A press of the claim button; whether it became an event.
    bool claim(std::size_t i) {
        const auto before = node(i)._events;
        act(i, [](tet::test::Node& n, std::uint64_t) { n.hardware().post<Claim>(); });
        return node(i)._events == before + 1;
    }

    /// The organizer's call button on the root; whether its root event applied.
    bool call() {
        bool applied = false;
        act(Root, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input("call", local); });
        return applied;
    }

    std::optional<std::string> shown(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown;
    }

    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    const partial::RootPlay& root() {
        const auto* play = run(Root).root();
        require(play != nullptr, "the root plays the root class");
        return *play;
    }

    /// The root's committed state of a player's history.
    const bayou::SessionGame::State& committed(std::size_t i) {
        const auto* history = node(Root).owner(owner(i));
        require(history != nullptr, "the root holds every player's history");
        return history->committed_view();
    }

    /// Value `index` of the root's committed state of a player's history, read by its class's layout.
    std::uint32_t committed(std::size_t i, std::size_t index) {
        return node(Root).owner_game(owner(i))->value(committed(i), index);
    }

    /// The root's records of the class, in journal order.
    std::vector<partial::RootRecord> records() {
        std::vector<partial::RootRecord> out;
        node(Root).device().journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (partial::RootRecord::is(bytes))
                out.push_back(partial::RootRecord::decode(bytes, *node(Root).game()));

            return true;
        });
        return out;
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

    /// Every player's history holds `timeline_events` timeline events and the root committed them, each reaction once.
    void every_device_applied(std::uint32_t timeline_events, const std::string& what) {
        const auto committed_all = [&] {
            return std::ranges::all_of(std::array{Ann, Ben, Cat}, [&](std::size_t i) {
                return node(Root).owner_game(owner(i))->timeline_events(committed(i)) == timeline_events &&
                       node(Root).owner(owner(i))->view() == committed(i);
            });
        };
        require(settle(committed_all), (what + ": the root committed every resident's reactions").c_str());

        for (const auto i : {Ann, Ben, Cat}) {
            require(run(i).timeline_events() == timeline_events && run(i).timeline().applied() == timeline_events,
                    (what + ": the resident's history holds every timeline event").c_str());
            require(shown(i)->find("heard=" + std::to_string(timeline_events) + " ") != std::string::npos,
                    (what + ": its reaction ran once per timeline event").c_str());
            require(committed(i, Heard) == timeline_events, (what + ": the root committed each reaction once").c_str());
        }
    }
};

/// The root's records are root events only, each recording the claims it read, at least the threshold.
void require_calls(const std::vector<partial::RootRecord>& records, std::size_t count) {
    require(records.size() == count, "one record per call");

    for (const auto& record : records)
        require(record.kind == partial::RootRecord::event_kind && record.reads.size() == 1 &&
                    record.reads[0].value >= 3,
                "a root event that read the claims LVar");
}

void claims(const std::filesystem::path& directory) {
    Field field(directory);
    field.create();

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).full(), "every device plays a full run");

    require(field.node(Root).owner(owner(Root)) == nullptr, "the root class is no history");
    field.start();

    // The organizer's call reads the claims LVar, joined from the histories' contributions: refused below three.
    require(field.claim(Ann) && field.claim(Ben), "claims are events");
    field.pass(10'000ms);
    require(field.root().lvar(0) == 2, "the root read both claims");
    require(!field.call() && field.root().timeline_events() == 0, "two claims do not open a round");
    require(field.claim(Cat), "Cat claims");
    require(field.settle([&] { return field.call(); }, 30'000ms), "the third claim opens one");
    require(field.call(), "and every call after it");
    require(field.root().timeline_events() == 2 && field.shown(Root) == "rounds=2", "each call pushed once");
    require_calls(field.records(), 2);
    field.every_device_applied(2, "after two calls");
    // The call pushes the rounds before it (atomic events), so the second round carries 1.
    require(field.shown(Ann) == "heard=2 last=1", "the reaction took the timeline event's data");

    // A resident's events go up in uplink frames, as in a game with a partial root, and only the root acknowledges
    // them.
    for (std::size_t i = 0; i < Count; ++i) {
        if (i == Root) {
            require(!field.resident(i).sent.contains(0xc1) && field.resident(i).sent.contains(0xc2),
                    "the root acknowledges");
        } else {
            require(field.resident(i).sent.contains(0xc1) && !field.resident(i).sent.contains(0xc2),
                    "residents send uplinks");
        }
    }

    // Ben misses the push of the next timeline event and catches up from the register a neighbour passes on.
    field.away(Ben);
    field.pass(1000ms);
    require(field.call(), "the organizer calls a third round");
    field.pass(10'000ms);
    require(field.root().timeline_events() == 3 && field.run(Ben).timeline_events() == 2,
            "Ben, away, missed timeline event 3");
    field.near(Ben);
    field.pass(30'000ms);
    field.every_device_applied(3, "after Ben came back");

    // A restarted root replays its records to the same state and goes on.
    const auto before = field.shown(Root);
    field.restart(Root);
    field.pass(5000ms);
    require(field.node(Root).status() == Status::Loaded, "the root loads again");
    require(field.shown(Root) == before && field.root().timeline_events() == 3, "replayed to the same state");
    require(field.root().replayed() == 3, "from its three records");
    field.start();
    require(field.call(), "the organizer calls after the restart");
    require(field.root().timeline_events() == 4 && field.shown(Root) == "rounds=4", "the root goes on");
    require_calls(field.records(), 4);
    field.every_device_applied(4, "after the root's restart");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt && field.node(i).problem().empty(), "nobody failed");

    std::cout << "full-root claims: " << field.resident(Root).sent['R'] << " register frames from the root, "
              << field.resident(Ben).sent['R'] << " from Ben\n";
}

/// A full timeline refuses the root class's push and the game goes on, as in a game with a partial root: the call counts
/// its round, the organizer is warned, nobody fails, and a restarted root replays the refused push the same.
void full_timeline(const std::filesystem::path& directory) {
    Field field(directory);
    field.create();
    field.start();
    std::size_t toggles = 0;

    // The game is not pausable, so run control fills it as many root restarts would: a pause and a start each.
    for (; field.node(Root).device().fits(1, std::array<std::uint8_t, 1>{0}); ++toggles) {
        field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
            n.device().state().timeline.running() ? n.device().pause(local) : n.device().start(local);
        });
    }

    if (!field.node(Root).device().state().timeline.running())
        field.start();

    field.pass(3000ms);

    require(field.claim(Ann) && field.claim(Ben) && field.claim(Cat), "three claims");
    require(field.settle([&] { return field.call(); }, 30'000ms), "a call opens a round");
    field.pass(3000ms);
    require(field.root().timeline_events() == 0 && field.root().refused() == 1 && field.shown(Root) == "rounds=1",
            "the round counts; its timeline event is refused");
    require(field.node(Root).device().state().timeline.game_events() == 0, "nothing pushed");
    require(field.node(Root).warning() == "the timeline is full: 1 timeline event refused; the game goes on",
            "the organizer is warned");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt && field.node(i).problem().empty(), "nobody failed");

    require(field.claim(Ann), "residents play on");

    field.restart(Root);
    field.pass(5000ms);
    require(field.node(Root).status() == Status::Loaded && field.root().refused() == 1 &&
                field.root().timeline_events() == 0 && field.shown(Root) == "rounds=1",
            "a restarted root replays the refused push the same");
    field.start();
    require(field.call() && field.root().refused() == 2 && field.shown(Root) == "rounds=2", "and goes on");
    std::cout << "full-root full timeline after " << toggles << " organizer starts and pauses\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_root_schwi_tests <bayou-js-dir>");
    package = read_package(argv[1], "claims");
    char pattern[] = "/tmp/tet-full-root-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive_root = directory;
    claims(archive_root / "claims");
    full_timeline(archive_root / "full-timeline");
    std::filesystem::remove_all(archive_root);
    std::cout << "Games with a full root with a root class passed\n";
}
