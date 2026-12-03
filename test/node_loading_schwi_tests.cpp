// Cold loading of runtime packages through Node and Replicator over the Schwi radio: blank boards, neighbours
// without the root, late assignment, interrupted downloads, cache pressure and a game uploaded during play.
#include "bricks/tet/node.hpp"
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
using tet::Node;
using tet::Setup;
using Status = tet::Node::Status;

/// In a line, each hearing only its neighbours: Far reaches the root only through Spare, which has no part.
enum : std::size_t { Root, Near, Spare, Far, Count };

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Board {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t control{8 * 4096}, journal{8 * 4096}, first, second;
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;
    double loss = 0;
    std::size_t chunks_sent = 0;
    std::size_t frames_sent = 0;

    Board(std::size_t i, std::size_t library_sectors)
        : index(i), skew(1000 + 333'333 * i), first(library_sectors * 4096), second(library_sectors * 4096), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::Device::push_ttl});
        node = std::make_unique<Node>(
            Node::Storage{.control = &control, .journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", Router::max_payload_size, index == Root, [this] { return random(); });
        node->send = [this](const std::vector<std::uint8_t>& bytes) {
            ++frames_sent;
            router->send(packet(bytes));
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            ++frames_sent;

            if (bytes[0] == tet::Replicator::chunk_magic)
                ++chunks_sent;

            router->send(packet(bytes), 0);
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
    std::unique_ptr<Board> board;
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
                return State{.board = std::make_unique<Board>(i, i == Far ? far_library_sectors : 32)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.board);
                act.run(state.board->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.board);

                    if (std::uniform_real_distribution<>(0, 1)(random) >= state.board->loss)
                        state.board->transport.handle_radio_receive(event.payload);
                }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            connect(i);
        }
    }

    static void bind(schwi::Context& ctx, Board& board) {
        board.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        board.transport.bind(ctx);
    }

    Board& board(std::size_t i) {
        return *sim.state(nodes[i]).board;
    }

    Node& node(std::size_t i) {
        return *board(i).node;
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
            board(i).booted = board(i).now;
            board(i).skew = 0;
            board(i).boot();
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

    bool plays(std::size_t i, std::uint32_t owner) {
        bool applied = false;
        act(i, [&](Node& n, std::uint64_t local) {
            applied = n.submit(owner, {1}, local) == tet::bayou::Result::Applied;
        });
        return applied;
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < Count; ++i)
            board(i).loss = loss;
    }
};

struct Games {
    std::vector<std::uint8_t> mini;
    std::string name;

    /// The mini game under another name, with bundles padded to span many chunks.
    std::vector<std::uint8_t> named(const std::string& game, std::size_t padding = 4000) const {
        return package_variant(mini, {.name = game, .revision = 1, .padding = padding});
    }
};

Setup lineup(const std::string& game, std::uint32_t revision, std::vector<std::size_t> players) {
    Setup out{.name = game + "-lineup", .revision = revision, .game = game, .entries = {}};
    for (const auto player : players)
        out.entries.push_back({.mac = mac(player), .class_name = "player"});

    return out;
}

void blank_boards_fetch_everything(const Games& games, double loss) {
    Field field;
    field.set_loss(loss);
    const auto game = field.put(Root, games.named("alpha"));
    const auto setup = field.put(Root, tet::encode(lineup("alpha", 1, {Near, Far})));
    field.create(setup);
    field.pass(loss > 0 ? 180'000ms : 60'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).library().contains(game) && field.node(i).library().contains(setup),
                "every board holds the game and the setup");

    require(field.node(Near).status() == Status::Loaded && field.node(Far).status() == Status::Loaded,
            "assigned boards take their parts");
    require(field.node(Spare).status() == Status::Unassigned && field.node(Spare).problem() == "unassigned",
            "a board without an entry is unassigned");
    require(field.board(Spare).chunks_sent > 0, "and served the game to the board beyond it");

    require(!field.plays(Far, 3), "the session loads paused");
    field.start();
    if (loss > 0)
        field.pass(5000ms);

    require(field.plays(Far, 3) && field.plays(Near, 2), "the parts are played once started");
}

void neighbours_serve_without_the_root(const Games& games) {
    Field field;
    const auto game = field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1, {Near, Far}))));
    field.pass(60'000ms);
    field.start();
    field.isolate(Root);

    for (std::size_t i = Near; i < Count; ++i)
        field.restart(i);

    field.pass(1000ms);
    require(field.node(Far).status() == Status::Loaded && field.plays(Far, 3), "a restart needs no download");

    field.board(Far).erase_library();
    field.restart(Far);
    require(!field.node(Far).library().contains(game) && field.node(Far).status() == Status::Waiting,
            "an erased board waits for its objects");

    field.pass(30'000ms);
    require(field.node(Far).status() == Status::Loaded && field.plays(Far, 3),
            "neighbours serve the session, setup and game without the root");
}

void restarts_during_a_transfer(const Games& games) {
    Field field;
    const auto game = field.put(Root, games.named("alpha", 12'000));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1, {Near, Far}))));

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

void late_assignment(const Games& games) {
    Field field;
    field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1, {Near}))));
    field.pass(60'000ms);
    require(field.node(Far).status() == Status::Unassigned, "Far has no part at first");

    // The organizer assigns Far in a new revision of the setup; a session of it puts Far into its role.
    field.create(field.put(Root, tet::encode(lineup("alpha", 2, {Near, Far}))));
    field.pass(10'000ms);
    require(field.node(Far).status() == Status::Loaded && field.node(Near).status() == Status::Loaded,
            "the new session assigns Far");
    field.start();
    require(field.plays(Far, 3), "and Far plays");
}

void cache_pressure_drops_unused_games(const Games& games) {
    Field field(8);
    std::vector<std::uint64_t> ids, setups, sessions;
    // About 6.7 KiB per game: Far's small library holds two of them, not three.
    const auto padding = 6700 - games.mini.size();

    for (const auto* name : {"alpha", "beta", "gamma"}) {
        ids.push_back(field.put(Root, games.named(name, padding)));
        setups.push_back(field.put(Root, tet::encode(lineup(name, 1, {Near, Far}))));
    }

    for (std::size_t i = 0; i < ids.size(); ++i) {
        sessions.push_back(field.create(setups[i]));
        field.pass(60'000ms);
        require(field.node(Far).status() == Status::Loaded, "each session loads on the small library");
        field.start();
        require(field.plays(Far, 3), "and is played");
    }

    auto& library = field.node(Far).library();
    require(library.contains(ids[2]), "the current game stays");
    require(!library.contains(ids[0]) && library.contains(ids[1]),
            "only the least recently used game was dropped to make room");

    for (std::size_t i = 0; i < ids.size(); ++i)
        require(library.contains(setups[i]) && library.contains(sessions[i]), "setups and sessions stay");

    for (const auto id : ids)
        require(field.node(Near).library().contains(id), "a large library keeps every game");

    field.restart(Far);
    field.pass(1000ms);
    require(field.node(Far).status() == Status::Loaded, "the pinned game survives a restart");
}

void a_game_uploaded_during_play(const Games& games) {
    Field field;
    field.put(Root, games.named("alpha"));
    field.create(field.put(Root, tet::encode(lineup("alpha", 1, {Near, Far}))));
    field.pass(60'000ms);
    field.start();
    require(field.plays(Far, 3), "the first game runs");

    const auto attempts = field.node(Far)._load_attempts;
    const auto next = field.put(Root, games.named("delta", 12'000));
    const auto setup = field.put(Root, tet::encode(lineup("delta", 1, {Far})));
    // Five events: mini-root sessions keep at most eight per device.
    for (int i = 0; i < 5; ++i) {
        field.pass(3000ms);
        require(field.plays(Far, 3), "play goes on while the next game is uploaded");
    }

    require(field.node(Far).library().contains(setup), "setups spread before they are used");
    require(!field.node(Far).library().contains(next), "games are fetched only when a session needs them");
    require(field.node(Far)._load_attempts == attempts, "the running part is not evaluated again");

    field.create(setup);
    field.pass(120'000ms);
    require(field.node(Far).status() == Status::Loaded && field.node(Near).status() == Status::Unassigned,
            "the next session loads with its own assignments");
}

/// A game of nearly the largest object size, from the root along the line: when each board first holds it.
void download_time(const Games& games) {
    Field field;
    const auto padding = tet::Library::max_object_size - games.mini.size() - 1024;
    const auto game = field.put(Root, games.named("alpha", padding));
    const auto size = field.node(Root).library().find(game)->size;
    field.create(field.put(Root, tet::encode(lineup("alpha", 1, {Near, Far}))));

    std::vector<std::chrono::milliseconds> held(Count, 0ms);
    const auto from = field.now;
    std::size_t busiest = 0; ///< Most frames one board sent in one second.

    while (field.now < from + 600'000ms && held[Far] == 0ms) {
        std::vector<std::size_t> before;

        for (std::size_t i = 0; i < Count; ++i)
            before.push_back(field.board(i).frames_sent);

        field.pass(1000ms);

        for (std::size_t i = 0; i < Count; ++i)
            busiest = std::max(busiest, field.board(i).frames_sent - before[i]);

        for (std::size_t i = Near; i < Count; ++i) {
            if (held[i] == 0ms && field.node(i).library().contains(game))
                held[i] = field.now - from;
        }
    }

    require(held[Far] != 0ms, "the game reaches the far end of the line");
    require(busiest <= 8, "no board sends more than its burst and its rate in one second");
    std::cout << "download of " << size << " B: one hop " << held[Near].count() / 1000.0 << " s, two hops "
              << held[Spare].count() / 1000.0 << " s, three hops " << held[Far].count() / 1000.0 << " s; at most "
              << busiest << " frames in one second from one board\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_loading_schwi_tests <bayou_js directory>");
    const auto mini = read_package(argv[1], "mini");
    const Games games{.mini = mini, .name = tet::decode_package_index(mini).name};

    blank_boards_fetch_everything(games, 0);
    blank_boards_fetch_everything(games, 0.3);
    neighbours_serve_without_the_root(games);
    restarts_during_a_transfer(games);
    late_assignment(games);
    cache_pressure_drops_unused_games(games);
    a_game_uploaded_during_play(games);
    download_time(games);
    std::cout << "Node cold-loading Schwi tests passed\n";
}
