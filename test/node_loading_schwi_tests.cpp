// Cold loading of runtime packages through Node and Replicator over the Schwi radio: blank residents, neighbours
// without the root, late assignment, interrupted downloads, cache pressure and a game uploaded during play.
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace bricks::tet::test;
namespace tet = bricks::tet;
using tet::test::Node;
using tet::Setup;
using Status = tet::test::Node::Status;

/// In a line, each hearing only its neighbours: Far reaches the root only through Spare, which has no part.
enum : std::size_t { Root, Near, Spare, Far, Count };

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::string class_name; ///< What it declares: Near and Far play, Root and Spare have no part.
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first, second;
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;
    double loss = 0;
    std::size_t chunks_sent = 0;
    std::size_t frames_sent = 0;

    Resident(std::size_t i, std::size_t library_sectors)
        : index(i), class_name(i == Near || i == Far ? "player" : ""), skew(1000 + 333'333 * i), first(library_sectors * 4096), second(library_sectors * 4096), random(i),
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
        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", class_name, Router::max_payload_size, index == Root, [this] { return random(); });
        node->send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
            [[maybe_unused]] const std::uint8_t ttl =
                options.kind == bricks::disnet::mesh::Kind::Neighborhood ? 1 : options.ttl;
            if (options.kind == bricks::disnet::mesh::Kind::Neighborhood) {
                require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
                ++frames_sent;

                if (bytes[0] == tet::Replicator::chunk_magic)
                    ++chunks_sent;

                router->send(packet(bytes), 1);
            } else {
                ++frames_sent;
                router->send(packet(bytes), ttl);
            }
            return bricks::disnet::mesh::SendResult::Queued;
        };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
    }

    void erase_library() {
        first.bytes.assign(first.size, 0xFF);
        second.bytes.assign(second.size, 0xFF);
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
    std::mt19937_64 random{42};

    /// Far may get a small library, to put its cache under pressure.
    explicit Field(std::size_t far_library_sectors = 32) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}, far_library_sectors]() mutable {
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, i == Far ? far_library_sectors : 32)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.resident);

                    if (std::uniform_real_distribution<>(0, 1)(random) >= state.resident->loss)
                        state.resident->transport.handle_radio_receive(event.payload);
                }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            connect(i);
        }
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

    void connect(std::size_t i) {
        sim.set_position(nodes[i], {.x = 5.0 * static_cast<double>(i), .y = 0.0});
    }

    void isolate(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0 * static_cast<double>(i + 1), .y = 0.0});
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

    void restart(std::size_t i) {
        act(i, [this, i](Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    std::uint64_t put(std::size_t i, std::span<const std::uint8_t> bytes) {
        return node(i).library().put(bytes);
    }

    std::uint64_t create(std::uint64_t setup) {
        std::uint64_t session = 0;
        act(Root, [&](Node& n, std::uint64_t local) { session = n.create_session(setup, local); });
        return session;
    }

    void start() {
        act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    bool plays(std::size_t i) {
        bool applied = false;
        act(i, [&](Node& n, std::uint64_t local) {
            applied = n.input("discover", local);
        });
        return applied;
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < Count; ++i)
            resident(i).loss = loss;
    }
};

struct Games {
    std::vector<std::uint8_t> partial;
    std::string name;

    /// The game with a partial root under another name, with bundles padded to span many chunks.
    std::vector<std::uint8_t> named(const std::string& game, std::size_t padding = 4000) const {
        return package_variant(partial, {.name = game, .revision = 1, .padding = padding});
    }
};

Setup lineup(const std::string& game, std::uint32_t revision) {
    return {.name = game + "-lineup", .revision = revision, .game = game};
}

void blank_residents_fetch_everything(const Games& games, double loss) {
    Field field;
    field.set_loss(loss);
    const auto game = field.put(Root, games.named("alpha"));
    const auto setup = field.put(Root, tet::encode(lineup("alpha", 1)));
    field.create(setup);
    field.pass(loss > 0 ? 180'000ms : 60'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).library().contains(game) && field.node(i).library().contains(setup),
                "every resident holds the game and the setup");

    require(field.node(Near).status() == Status::Loaded && field.node(Far).status() == Status::Loaded,
            "assigned residents take their parts");
    require(field.node(Spare).status() == Status::Unassigned && field.node(Spare).problem() == "unassigned",
            "a resident that declares no class is unassigned");
    require(field.resident(Spare).chunks_sent > 0, "and served the game to the resident beyond it");

    require(!field.plays(Far), "the session loads paused");
    field.start();
    if (loss > 0)
        field.pass(5000ms);

    require(field.plays(Far) && field.plays(Near), "the parts are played once started");
}

void neighbours_serve_without_the_root(const Games& games) {
    Field field;
    const auto game = field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1))));
    field.pass(60'000ms);
    field.start();
    field.isolate(Root);

    for (std::size_t i = Near; i < Count; ++i)
        field.restart(i);

    field.pass(1000ms);
    require(field.node(Far).status() == Status::Loaded && field.plays(Far), "a restart needs no download");

    field.resident(Far).erase_library();
    field.restart(Far);
    require(!field.node(Far).library().contains(game) && field.node(Far).status() == Status::Waiting,
            "an erased resident waits for its objects");

    field.pass(30'000ms);
    require(field.node(Far).status() == Status::Loaded && field.plays(Far),
            "neighbours serve the session, setup and game without the root");
}

void restarts_during_a_transfer(const Games& games) {
    Field field;
    const auto game = field.put(Root, games.named("alpha", 12'000));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1))));

    field.pass(600ms);
    require(!field.node(Near).library().contains(game), "the transfer is under way");

    for (int i = 0; i < 12; ++i) {
        field.pass(300ms);
        field.restart(Near + static_cast<std::size_t>(i) % (Count - 1));
    }

    field.pass(120'000ms);
    require(field.node(Far).library().contains(game), "the interrupted object is complete");
    require(field.node(Near).status() == Status::Loaded && field.node(Far).status() == Status::Loaded,
            "a restart only starts the unfinished object over");
}

/// Far declares no class at first; once it declares one and restarts, it joins the run under way and plays.
void late_join(const Games& games) {
    Field field;
    field.resident(Far).class_name = "";
    field.restart(Far);
    field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1))));
    field.pass(60'000ms);
    field.start();
    require(field.node(Far).status() == Status::Unassigned && field.plays(Near), "Far has no part at first");

    field.resident(Far).class_name = "player";
    field.restart(Far);
    field.pass(10'000ms);
    require(field.node(Far).status() == Status::Loaded && field.node(Root).device().state().members.size() == 2,
            "Far joins the running run");
    require(field.plays(Far), "and Far plays");
}

void cache_pressure_drops_unused_games(const Games& games) {
    Field field(8);
    std::vector<std::uint64_t> ids, setups, sessions;
    // About 6.7 KiB per game: Far's small library holds two of them, not three.
    const auto padding = 6700 - games.partial.size();

    for (const auto* name : {"alpha", "beta", "gamma"}) {
        ids.push_back(field.put(Root, games.named(name, padding)));
        setups.push_back(field.put(Root, tet::encode(lineup(name, 1))));
    }

    for (std::size_t i = 0; i < ids.size(); ++i) {
        sessions.push_back(field.create(setups[i]));
        field.pass(60'000ms);
        require(field.node(Far).status() == Status::Loaded, "each session loads on the small library");
        field.start();
        require(field.plays(Far), "and is played");
    }

    auto& library = field.node(Far).library();
    require(library.contains(ids[2]), "the current game stays");
    require(!library.contains(ids[0]) && library.contains(ids[1]),
            "only the least recently used game was dropped to make room");

    for (std::size_t i = 0; i < ids.size(); ++i)
        require(library.contains(setups[i]) && library.contains(sessions[i]), "sessions and their setups stay");

    for (const auto id : ids)
        require(field.node(Near).library().contains(id), "a large library keeps every game");

    field.restart(Far);
    field.pass(1000ms);
    require(field.node(Far).status() == Status::Loaded, "the pinned game survives a restart");
}

void a_game_uploaded_during_play(const Games& games) {
    Field field;
    field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1))));
    field.pass(60'000ms);
    field.start();
    require(field.plays(Far), "the first game runs");

    const auto attempts = field.node(Far)._load_attempts;
    const auto next = field.put(Root, games.named("delta", 12'000));
    const auto setup = field.put(Root, tet::encode(lineup("delta", 1)));
    // Five events: partial-root sessions keep at most eight per device.
    for (int i = 0; i < 5; ++i) {
        field.pass(3000ms);
        require(field.plays(Far), "play goes on while the next game is uploaded");
    }

    require(!field.node(Far).library().contains(setup) && !field.node(Far).library().contains(next),
            "setups and games are fetched only when a session needs them");
    require(field.node(Far)._load_attempts == attempts, "the running part is not evaluated again");

    field.create(setup);
    field.pass(120'000ms);
    require(field.node(Far).status() == Status::Loaded, "the next session loads");
}

/// A game of nearly the largest object size, from the root along the line: when each resident first holds it.
void download_time(const Games& games) {
    Field field;
    const auto padding = tet::Library::max_object_size - games.partial.size() - 1024;
    const auto game = field.put(Root, games.named("alpha", padding));
    const auto size = field.node(Root).library().find(game)->size;
    field.create(field.put(Root, tet::encode(lineup("alpha", 1))));

    std::vector<std::chrono::milliseconds> held(Count, 0ms);
    const auto from = field.now;
    std::size_t busiest = 0; ///< Most frames one resident sent in one second.

    while (field.now < from + 600'000ms && held[Far] == 0ms) {
        std::vector<std::size_t> before;

        for (std::size_t i = 0; i < Count; ++i)
            before.push_back(field.resident(i).frames_sent);

        field.pass(1000ms);

        for (std::size_t i = 0; i < Count; ++i)
            busiest = std::max(busiest, field.resident(i).frames_sent - before[i]);

        for (std::size_t i = Near; i < Count; ++i) {
            if (held[i] == 0ms && field.node(i).library().contains(game))
                held[i] = field.now - from;
        }
    }

    require(held[Far] != 0ms, "the game reaches the far end of the line");
    require(busiest <= 8, "no resident sends more than its burst and its rate in one second");
    std::cout << "download of " << size << " B: one hop " << held[Near].count() / 1000.0 << " s, two hops "
              << held[Spare].count() / 1000.0 << " s, three hops " << held[Far].count() / 1000.0 << " s; at most "
              << busiest << " frames in one second from one resident\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_loading_schwi_tests <bayou_js directory>");
    const auto partial = read_package(argv[1], "partial");
    const Games games{.partial = partial, .name = tet::decode_package_index(partial).name};

    blank_residents_fetch_everything(games, 0);
    blank_residents_fetch_everything(games, 0.3);
    neighbours_serve_without_the_root(games);
    restarts_during_a_transfer(games);
    late_join(games);
    cache_pressure_drops_unused_games(games);
    a_game_uploaded_during_play(games);
    download_time(games);
    std::cout << "Node cold-loading Schwi tests passed\n";
}
