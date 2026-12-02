#include "bricks/tet/node.hpp"
#include "support/schwi_common.hpp"
#include "beacon/package.hpp"
#include "radio-line/package.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Node;
using bricks::tet::ObjectKind;
using bricks::tet::Session;
using bricks::tet::Setup;

enum : std::size_t { Root, Mast, Generator, Sign, Spare, Far, Count };
const char* const hardware[Count] = {"example-root", "example-button-lamp", "example-crank",
                                     "example-sign", "example-button",      "example-sign"};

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
    esp_partition_t control{8 * 4096}, journal, first{16 * 4096}, second{16 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;
    double loss = 0;
    bool corrupt_chunks = false;
    bricks::tet::RootType root_capability = bricks::tet::RootType::Mini;
    std::size_t chunks_sent = 0;
    std::size_t wants_sent = 0;

    explicit Board(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = bricks::tet::Device::push_ttl});
        node = std::make_unique<Node>(
            Node::Storage{.control = &control, .journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), hardware[index], Router::max_payload_size, index == Root, [this] { return random(); },
            root_capability);
        node->send = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes)); };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            auto sent = bytes;

            if (bytes[0] == bricks::tet::Replicator::want_magic)
                ++wants_sent;

            if (bytes[0] == bricks::tet::Replicator::chunk_magic) {
                ++chunks_sent;

                if (corrupt_chunks && chunks_sent % 5 == 0)
                    sent.back() ^= 1;
            }

            router->send(packet(sent), 0);
        };
        router->register_callback([this](Packet received) { node->receive(received.payload, local()); });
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

    Field() {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.board = std::make_unique<Board>(index++)}; },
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

    /// Boards stand in a line and hear only their direct neighbours.
    void connect(std::size_t i) {
        sim.set_position(nodes[i], {.x = 5.0 * i, .y = 0.0});
    }

    void isolate(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0 * (i + 1), .y = 0.0});
    }

    /// Everyone hears everyone.
    void gather() {
        for (std::size_t i = 0; i < Count; ++i)
            sim.set_position(nodes[i], {.x = 0.5 * i, .y = 0.0});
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

    std::uint64_t put(std::size_t i, std::vector<std::uint8_t> bytes) {
        return node(i).library().put(bytes);
    }

    void create(std::uint64_t setup) {
        act(Root, [=](Node& n, std::uint64_t local) { n.create_session(setup, local); });
    }

    void start() {
        act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    std::string shows(std::size_t i) {
        return node(i).render().value_or("nothing");
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < Count; ++i)
            board(i).loss = loss;
    }
};

std::vector<std::uint8_t> radio_line() {
    return {std::begin(radio_line_package::package), std::end(radio_line_package::package)};
}

std::vector<std::uint8_t> beacon(std::uint8_t revision) {
    std::vector<std::uint8_t> out(std::begin(beacon_package::package), std::end(beacon_package::package));
    out[2 + 2 + std::string("beacon").size()] = revision;
    return out;
}

Setup lineup(std::uint32_t revision = 1, const std::string& team = "red") {
    return {.name = "friday",
            .revision = revision,
            .game = "radio-line",
            .entries = {{.mac = mac(Mast), .class_name = "mast", .choices = {{"team", team}, {"site", "creek"}}},
                        {.mac = mac(Generator), .class_name = "generator", .choices = {{"team", team}}},
                        {.mac = mac(Sign), .class_name = "antenna", .choices = {{"team", team}}},
                        {.mac = mac(Far), .class_name = "antenna", .choices = {{"team", team}}}}};
}

/// Chunks of the radio line game.
constexpr std::size_t game_chunks = std::size(radio_line_package::package) / (Router::max_payload_size - 16) + 1;

const std::string paused = R"({"text":"PAUSED"})", raise = R"({"text":"RAISE MASTS"})";

void blank_boards_fetch_everything(double loss) {
    Field field;
    field.set_loss(loss);
    field.put(Root, radio_line());
    const auto setup = field.put(Root, encode(lineup()));
    field.create(setup);
    field.pass(loss > 0 ? 60'000ms : 20'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).library().contains(radio_line_package::id) && field.node(i).library().contains(setup),
                "every board holds the game and the setup");

    require(field.board(Root).chunks_sent < 5 * game_chunks / 2, "only missing chunks are sent again");
    require(field.shows(Sign) == paused && field.shows(Far) == paused, "boards take their parts, paused");
    require(field.shows(Mast) == R"({"lampOn":false})" && field.shows(Generator) == R"({"bars":0})", "by MAC and type");
    require(field.shows(Spare) == "nothing" && field.node(Spare).problem() == "unassigned",
            "a board without an entry runs nothing but relays");

    field.start();

    if (loss > 0)
        field.pass(5000ms);

    require(field.shows(Far) == raise, "start reaches the far end");
    field.act(Generator, [](Node& n, std::uint64_t local) {
        for (int i = 0; i < 5; ++i)
            require(n.input("crankTurned", local), "the game is played");
    });
    require(field.shows(Generator) == R"({"bars":2})", "the choices reach the game");
}

void boards_keep_their_parts_without_the_root() {
    Field field;
    field.put(Root, radio_line());
    field.create(field.put(Root, encode(lineup())));
    field.pass(20'000ms);
    field.start();
    field.isolate(Root);

    for (std::size_t i = Mast; i < Count; ++i)
        field.restart(i);

    field.pass(1000ms);
    require(field.shows(Far) == raise && field.shows(Mast) == R"({"lampOn":false})", "a restart needs no download");

    // A board that was erased gets everything back from its neighbours.
    field.board(Far).first.bytes.assign(field.board(Far).first.size, 0xFF);
    field.board(Far).second.bytes.assign(field.board(Far).second.size, 0xFF);
    field.restart(Far);
    require(field.shows(Far) == "nothing", "the library is gone");
    field.pass(10'000ms);
    require(field.shows(Far) == raise, "neighbours serve the objects without the root");
}

void restart_during_a_transfer() {
    Field field;
    field.put(Root, radio_line());
    field.create(field.put(Root, encode(lineup())));

    for (int i = 0; i < 12; ++i) {
        field.pass(300ms);
        field.restart(Mast + static_cast<std::size_t>(i) % (Count - 1));
    }

    field.pass(30'000ms);
    require(field.shows(Far) == paused && field.shows(Sign) == paused, "restarts only delay the transfer");
}

void damaged_chunks_never_show() {
    Field field;
    field.board(Root).corrupt_chunks = true;
    field.put(Root, radio_line());
    field.create(field.put(Root, encode(lineup())));
    field.pass(8000ms);
    require(!field.node(Mast).library().contains(radio_line_package::id), "a damaged game is not stored");

    for (const auto& item : field.node(Mast).library().items())
        require(field.node(Root).library().contains(item.id), "nor under another id");

    field.board(Root).corrupt_chunks = false;
    field.pass(20'000ms);
    require(field.shows(Far) == paused, "it is fetched again");
}

void invalid_parts_do_not_run() {
    Field field;
    auto setup = lineup();
    setup.entries[0].choices[0].second = "green";
    setup.entries[1].class_name = "mast";
    field.put(Root, radio_line());
    field.create(field.put(Root, encode(setup)));
    field.pass(20'000ms);

    require(field.shows(Mast) == "nothing" && field.node(Mast).problem() == "invalid choice team", "invalid choice");
    require(field.node(Generator).problem() == "class mast has no adapter for example-crank", "wrong hardware");
    require(field.node(Mast).device().relay() != nullptr && field.node(Generator).device().relay() != nullptr,
            "boards without a valid part still pass on events");
    require(field.shows(Far) == paused, "other boards are not affected");
}

void new_revisions_apply_to_new_sessions() {
    Field field;
    field.put(Root, radio_line());
    field.put(Root, beacon(1));
    const auto newest = field.put(Root, beacon(2));
    field.create(field.put(Root, encode(lineup())));
    field.pass(20'000ms);
    field.start();

    // Another setup, of another game, on the same boards.
    const auto party =
        field.put(Root, encode(Setup{.name = "party",
                                     .revision = 1,
                                     .game = "beacon",
                                     .entries = {{.mac = mac(Spare), .class_name = "beacon", .choices = {}},
                                                 {.mac = mac(Far), .class_name = "beacon", .choices = {}}}}));
    field.pass(15'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).library().contains(party), "setups spread before they are used");

    require(!field.node(Far).library().contains(newest), "games are fetched only when needed");
    require(field.shows(Far) == raise, "a running session is not affected");

    field.create(party);
    field.pass(10'000ms);
    const auto session =
        bricks::tet::decode_session(field.node(Far).library().read(field.node(Far).device().state().session));
    require(session.game == newest && session.setup == party && session.root == mac(Root),
            "a session pins the newest version");
    require(field.shows(Sign) == "nothing" && field.node(Sign).problem() == "unassigned",
            "parts change with the setup");
    require(field.node(Far).problem() == "class beacon has no adapter for example-sign", "and are validated again");

    // The first setup again: its boards return to their roles without any download.
    field.act(Root, [](Node& n, std::uint64_t local) { n.create_session(*n.library().newest_setup("friday"), local); });
    field.pass(5000ms);
    require(field.shows(Far) == paused && field.shows(Generator) == R"({"bars":0})",
            "roles return, with a new session");
}

void a_crowd_is_served_once() {
    Field field;
    field.gather();
    field.put(Root, radio_line());
    field.create(field.put(Root, encode(lineup())));
    field.pass(15'000ms);

    std::size_t chunks = 0;

    for (std::size_t i = 0; i < Count; ++i) {
        require(field.node(i).library().contains(radio_line_package::id), "everyone has the game");
        chunks += field.board(i).chunks_sent;
    }

    require(chunks < 2 * game_chunks, "a broadcast serves all neighbours at once");

    std::size_t wants = 0;

    for (std::size_t i = 0; i < Count; ++i) {
        wants += field.board(i).wants_sent;
        field.board(i).wants_sent = 0;
    }

    field.pass(10'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.board(i).wants_sent == 0, "a complete network asks for nothing");

    // One board lost its library, and all others could send it the game.
    const auto sent = chunks;
    field.board(Far).first.bytes.assign(field.board(Far).first.size, 0xFF);
    field.board(Far).second.bytes.assign(field.board(Far).second.size, 0xFF);
    field.restart(Far);
    field.pass(10'000ms);
    require(field.shows(Far) == paused, "the board is restored");
    chunks = 0;

    for (std::size_t i = 0; i < Count; ++i)
        chunks += field.board(i).chunks_sent;

    require(chunks - sent < 2 * game_chunks, "several holders share the work");
    std::cout << "crowd: " << sent << " chunks for a game of " << game_chunks << ", " << wants << " wants, "
              << chunks - sent << " chunks from five holders\n";
}

void only_stored_sessions_can_be_loaded() {
    Field field;
    const auto refused = [&](std::size_t i, std::function<void(Node&, std::uint64_t)> action) {
        bool out = false;

        field.act(i, [&](Node& n, std::uint64_t local) {
            try {
                action(n, local);
            } catch (const std::runtime_error&) {
                out = true;
            }
        });
        return out;
    };

    const auto setup = field.put(Root, encode(lineup()));
    require(refused(Root, [=](Node& n, std::uint64_t t) { n.create_session(setup, t); }), "the game is missing");
    require(refused(Root, [](Node& n, std::uint64_t t) { n.load_session(5, t); }), "the session is missing");
    field.put(Root, radio_line());
    const auto foreign =
        field.put(Root, encode(Session{.nonce = 1, .game = radio_line_package::id, .setup = setup, .root = mac(Far)}));
    require(refused(Root, [=](Node& n, std::uint64_t t) { n.load_session(foreign, t); }), "another root's session");
    require(field.node(Root).device().state().seq == 0, "nothing was loaded");

    field.put(Far, radio_line());
    field.put(Far, encode(lineup()));
    require(refused(Far, [=](Node& n, std::uint64_t t) { n.create_session(setup, t); }), "only the root commands");
}

void root_capability_gates_commands_but_not_peers() {
    using bricks::tet::RootType;
    Field field;
    auto bytes = radio_line();
    const auto root_offset = 2 + 2 + std::string_view("radio-line").size() + 4 + 1;
    bytes[root_offset] = 1;
    const auto game = field.put(Root, bytes);
    const auto setup = field.put(Root, encode(lineup()));
    const auto session =
        field.put(Root, encode(Session{.nonce = 123, .game = game, .setup = setup, .root = mac(Root)}));
    const auto rejects = [](auto&& action) {
        try {
            action();
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };
    field.act(Root, [&](Node& node, std::uint64_t time) {
        require(!node.can_host(game), "mini root does not offer a full game");
        require(rejects([&] { node.create_session(setup, time); }), "mini cannot create full session");
        require(rejects([&] { node.load_session(session, time); }), "mini cannot load full session");
        require(rejects([&] { node.device().load_session(session, 321, time); }),
                "device access cannot bypass package gate");
        require(node.device().state().seq == 0, "refusal leaves register unchanged");
    });
    field.board(Root).root_capability = RootType::Full;
    field.restart(Root);
    field.act(Root, [&](Node& node, std::uint64_t time) {
        require(node.can_host(game), "full root offers full game");
        node.load_session(session, time);
    });
    field.gather();
    field.pass(10s);
    field.start();
    require(field.node(Mast).device().runner() != nullptr, "ordinary peer plays full package");
    require(field.node(Mast).problem().empty(), "peer is not mistaken for a mini root");
    field.board(Root).root_capability = RootType::Mini;
    field.restart(Root);
    field.act(Root, [&](Node& node, std::uint64_t time) {
        require(rejects([&] { node.start(time); }), "downgraded root cannot restart full game");
        require(rejects([&] { node.device().start(time); }), "direct device start remains gated after recovery");
    });
}

void malformed_packets_are_ignored() {
    Field field;
    std::mt19937 random(7);

    field.act(Mast, [&](Node& n, std::uint64_t local) {
        for (int i = 0; i < 20'000; ++i) {
            std::vector<std::uint8_t> bytes(random() % 60);

            for (auto& byte : bytes)
                byte = static_cast<std::uint8_t>(random());

            if (bytes.size() > 1) {
                bytes[0] = "AWKRTC"[random() % 6];
                bytes[1] = 1;
            }

            n.receive(bytes, local);
        }
    });
    require(field.node(Mast).library().items().empty(), "noise must not be stored");
}

} // namespace

int main() {
    only_stored_sessions_can_be_loaded();
    root_capability_gates_commands_but_not_peers();
    malformed_packets_are_ignored();
    blank_boards_fetch_everything(0);
    blank_boards_fetch_everything(0.3);
    boards_keep_their_parts_without_the_root();
    restart_during_a_transfer();
    damaged_chunks_never_show();
    invalid_parts_do_not_run();
    new_revisions_apply_to_new_sessions();
    a_crowd_is_served_once();
    std::cout << "Node tests passed\n";
}
