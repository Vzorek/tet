// Relays and device gossip through Node over the Schwi radio: an owner out of the root's reach commits through a
// walking relay, a relay keeps its own history's share of the budget, several relays under loss, and mini-root
// gossip reaching a board two hops away, and the root's clock announcements passed on to it.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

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
using Carried = bayou::HistoryRouter::Carried;

std::vector<std::uint8_t> full_package, mini_package, pausable_package;
std::filesystem::path archive_root;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

/// One board: Node over real Flood and Schwi, with receiver-side loss. Counts what it sends by frame tag.
struct Board {
    std::size_t index;
    bool full;
    std::filesystem::path archive;
    std::chrono::milliseconds now{0};
    esp_partition_t control{8 * 4096}, journal{8 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::Node> node;
    double loss = 0;
    std::vector<std::uint8_t> sent; ///< First byte of every frame sent, in order.

    Board(std::size_t i, bool full_root, std::filesystem::path directory)
        : index(i), full(full_root), archive(std::move(directory)), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::Device::push_ttl});
        tet::Node::RootServices services;

        if (index == 0 && full)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::Node>(
            tet::Node::Storage{
                .control = &control, .journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", Router::max_payload_size, index == 0, [this] { return random(); },
            full ? tet::RootType::Full : tet::RootType::Mini, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes) { transmit(bytes, tet::Device::push_ttl); };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { transmit(bytes, 0); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + 1000;
    }

    void transmit(const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
        require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
        sent.push_back(bytes[0]);
        router->send({.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes},
                     ttl);
    }

    std::size_t count(std::uint8_t tag) const {
        return static_cast<std::size_t>(std::count(sent.begin(), sent.end(), tag));
    }
};

struct State {
    std::unique_ptr<Board> board;
};

/// Board 0 is the root. Boards hear each other within 6 m.
class Field {
  public:
    std::chrono::milliseconds now{0};

    /// `players` lists the boards with a part (the root may be one of them); the others are unassigned. The package
    /// is combat with a full root, else mini-counter, unless given.
    Field(std::size_t count, bool full, const std::vector<std::size_t>& players,
          const std::vector<std::uint8_t>* game = nullptr)
        : m_directory(archive_root / std::to_string(m_next_field++)) {
        const auto type = m_sim.add_device_class(
            [this, full, index = std::size_t{0}]() mutable {
                return State{.board = std::make_unique<Board>(index++, full, m_directory)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.board);
                act.run(state.board->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.board);

                    if (std::uniform_real_distribution<>(0, 1)(m_random) >= state.board->loss)
                        state.board->transport.handle_radio_receive(event.payload);
                }));

        for (std::size_t i = 0; i < count; ++i) {
            m_nodes.push_back(m_sim.add_device(type));
            place(i, 0.5 * static_cast<double>(i));
        }

        const auto& package = game ? *game : full ? full_package : mini_package;
        tet::Setup setup{
            .name = "relay", .revision = 1, .game = tet::decode_package_index(package).name, .entries = {}};

        for (const auto player : players)
            setup.entries.push_back({.mac = mac(player), .class_name = full ? "game" : "player"});

        for (std::size_t i = 0; i < count; ++i) {
            node(i).library().put(package);
            m_setup = node(i).library().put(tet::encode(setup));
        }

        // Owner ids follow the setup sorted by MAC, from 2.
        for (std::size_t i = 0; i < players.size(); ++i)
            m_owner_ids.push_back({players[i], static_cast<std::uint32_t>(i + 2)});
    }

    ~Field() {
        m_nodes.clear();
        std::filesystem::remove_all(m_directory);
    }

    Field(const Field&) = delete;
    Field& operator=(const Field&) = delete;

    Board& board(std::size_t i) {
        return *m_sim.state(m_nodes[i]).board;
    }

    tet::Node& node(std::size_t i) {
        return *board(i).node;
    }

    std::uint32_t owner(std::size_t i) const {
        for (const auto& [index, id] : m_owner_ids) {
            if (index == i)
                return id;
        }

        require(false, "the board has a part");
        return 0;
    }

    void place(std::size_t i, double x) {
        m_sim.set_position(m_nodes[i], {.x = x, .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::Node&, std::uint64_t)> action) {
        now += 5ms;
        m_sim.at(now, m_nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        m_sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < m_nodes.size(); ++i)
                m_sim.at(now + 20ms, m_nodes[i], Act{.run = [this, i](std::uint64_t local) { node(i).poll(local); }});

            m_sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// The root creates and starts the session while every board stands close.
    void load() {
        act(0, [this](tet::Node& n, std::uint64_t local) { n.create_session(m_setup, local); });
        pass(8000ms);

        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            require(node(i).status() == tet::Node::Status::Loaded || node(i).status() == tet::Node::Status::Unassigned,
                    "every board loads the session");

        act(0, [](tet::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    void play(std::size_t i, unsigned events) {
        for (unsigned e = 0; e < events; ++e) {
            act(i, [&](tet::Node& n, std::uint64_t local) {
                require(n.submit(owner(i), {1}, local) == bayou::Result::Applied, "an event is accepted");
            });
            pass(300ms);
        }
    }

    /// Operations of `player` the root has, and how many of its history the root and the player know committed.
    std::uint32_t at_root(std::size_t player) {
        return node(0).owner(owner(player))->progress().received[1];
    }

    std::uint32_t committed_at_root(std::size_t player) {
        return node(0).owner(owner(player))->progress().committed;
    }

    std::uint32_t committed_at_owner(std::size_t player) {
        return node(player).owner(owner(player))->progress().committed;
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            board(i).loss = loss;
    }

  private:
    static inline unsigned m_next_field = 0;
    std::filesystem::path m_directory;
    schwi::Simulation m_sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                       .reachability_threshold = -36.0,
                                       .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> m_nodes;
    std::vector<std::pair<std::size_t, std::uint32_t>> m_owner_ids;
    std::uint64_t m_setup = 0;
    std::mt19937_64 m_random{42};

    static void bind(schwi::Context& ctx, Board& board) {
        board.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        board.transport.bind(ctx);
    }
};

constexpr double near_root = 3.0, far = 300.0;

/**
 * The owner plays far from the root; a board without a part walks between them. Its history reaches the root only
 * through the walker's ring, the root commits it, and the commitments travel back the same way.
 */
void owner_commits_through_a_walking_relay() {
    enum : std::size_t { Root, Owner, Walker, Count };
    Field field(Count, true, {Root, Owner});
    field.load();

    field.place(Owner, far);
    field.place(Walker, far + 3);
    field.pass(6000ms);
    field.play(Owner, 6);
    field.pass(20'000ms);
    require(field.at_root(Owner) == 0, "the root never hears the owner directly");
    require(field.node(Walker).relay().stored() > 0, "the walker stores the owner's history");
    std::cout << "walking relay: " << field.node(Walker).relay().stored() << " datagrams in "
              << field.node(Walker).relay().used_bytes() << " ring bytes after six events\n";

    unsigned trips = 0;

    while (trips < 8 && (field.committed_at_root(Owner) < 6 || field.committed_at_owner(Owner) < 6)) {
        ++trips;
        field.place(Walker, near_root);
        field.pass(40'000ms);
        field.place(Walker, far + 3);
        field.pass(20'000ms);
    }

    require(field.at_root(Owner) == 6 && field.committed_at_root(Owner) == 6, "the root commits every event");
    require(field.committed_at_owner(Owner) == 6, "the owner learns every commitment");
    require(field.node(Root).owner(field.owner(Owner))->view() == field.node(Owner).owner(field.owner(Owner))->view(),
            "root and owner agree");

    const auto& relay = field.node(Walker).relay();
    std::cout << "walking relay: " << trips << " trips; stored " << relay._stored_up << " up, " << relay._stored_down
              << " down; carried " << relay._sent_up << " up, " << relay._sent_down << " down\n";
}

/**
 * A relay that plays itself keeps at least every other packet for its own history while it carries another owner's,
 * and its own events commit.
 */
void relay_keeps_its_own_history_first() {
    enum : std::size_t { Root, Owner, Relay, Count };
    Field field(Count, true, {Root, Owner, Relay});
    field.load();

    field.place(Owner, far);
    field.place(Relay, far + 3);
    field.pass(6000ms);
    field.play(Owner, 20);
    field.pass(30'000ms);
    require(field.node(Relay).relay().stored() >= 10, "the relay carries a backlog");

    // Back at the root with a backlog of carried frames, the relay plays as well.
    field.place(Relay, near_root);
    auto& sent = field.board(Relay).sent;
    const auto before = sent.size();
    field.play(Relay, 10);
    field.pass(20'000ms);

    std::size_t own = 0, carried = 0, longest = 0;

    for (std::size_t i = before, run = 0; i < sent.size(); ++i) {
        const bool is_carried = sent[i] == static_cast<std::uint8_t>(Carried::Up);
        own += sent[i] == 0xb4;
        carried += is_carried;
        run = is_carried ? run + 1 : 0;
        longest = std::max(longest, run);
    }

    // Histories and traffic classes take turns: carried frames get at most every other packet.
    require(own + 1 >= carried && carried > 0, "relayed traffic takes at most every other packet");
    require(field.at_root(Owner) > 0, "the relay carries the owner's history meanwhile");
    field.pass(40'000ms);
    require(field.at_root(Relay) == 10 && field.committed_at_root(Relay) == 10, "the relay's own history commits");
    std::cout << "own history first: " << own << " own and " << carried << " carried frames in 23 s near the root,"
              << " longest carried run " << longest << '\n';
}

/**
 * Two owners far away, three relays walking together, 20 % loss: every event of both owners commits, and each ring
 * stays within its bytes.
 */
void several_relays_under_loss() {
    enum : std::size_t { Root, First, Second, Relay1, Relay2, Relay3, Count };
    Field field(Count, true, {Root, First, Second});
    field.load();
    field.set_loss(0.2);

    const auto walk = [&](double x) {
        field.place(Relay1, x);
        field.place(Relay2, x + 1);
        field.place(Relay3, x + 2);
    };

    field.place(First, far);
    field.place(Second, far + 2);
    walk(far + 1);
    field.pass(6000ms);

    for (unsigned i = 0; i < 5; ++i) {
        field.play(First, 1);
        field.play(Second, 1);
    }

    field.pass(20'000ms);
    unsigned trips = 0;

    const auto done = [&] {
        return field.committed_at_root(First) == 5 && field.committed_at_root(Second) == 5 &&
               field.committed_at_owner(First) == 5 && field.committed_at_owner(Second) == 5;
    };

    while (trips < 10 && !done()) {
        ++trips;
        walk(near_root);
        field.pass(40'000ms);
        walk(far + 1);
        field.pass(20'000ms);
    }

    require(done(), "every event of both owners commits, and both owners learn it");
    std::size_t carried = 0;

    for (const auto relay : {Relay1, Relay2, Relay3}) {
        require(field.node(relay).relay().used_bytes() <= bayou::Relay::ring_bytes, "each ring stays within its bytes");
        carried += field.board(relay).count(static_cast<std::uint8_t>(Carried::Up)) +
                   field.board(relay).count(static_cast<std::uint8_t>(Carried::Down));
    }

    std::cout << "three relays, 20 % loss: " << trips << " trips, " << carried << " carried frames\n";
}

/**
 * Mini-root session along a line where each board hears only its neighbours: what the first player commits reaches
 * the player two hops away through the middle one's gossip.
 */
void gossip_reaches_two_hops() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, false, {A, B, C});

    // Close together to load, then a line 5 m apart.
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.play(A, 5);
    const auto revision = field.node(A).owner(field.owner(A))->publication_revision();
    field.pass(30'000ms);

    const auto at_c = field.node(C).frontier(field.owner(A));
    require(at_c && at_c->committed == 5 && at_c->revision == revision, "C learns A's frontier through B");
    require(field.node(Root).frontier(field.owner(C)) && field.node(A).frontier(field.owner(C)),
            "and the frontiers spread both ways");
    require(field.board(C).count(bayou::Gossip::tag) > 0 && field.board(A).count(0xb4) == 0,
            "boards gossip and send no history datagrams");

    std::size_t frames = 0;

    for (std::size_t i = 0; i < Count; ++i)
        frames += field.board(i).count(bayou::Gossip::tag);

    std::cout << "mini-root gossip: " << frames << " gossip frames from 4 boards in about 40 s\n";
}

/// Clock announcements every board sent: the root's own and those passed on.
std::size_t announcements(Field& field, std::size_t count) {
    std::size_t out = 0;

    for (std::size_t i = 0; i < count; ++i)
        out += field.board(i).count('T');

    return out;
}

/**
 * A pausable game under a mini root, along a line where each board hears only its neighbours: B, two hops from the
 * root, commits its events through the root's clock announcements that A passes on, and skips what it made during a
 * pause it had not heard of. Every board passes an announcement on at most once, and boards that all hear the root
 * pass on few of them.
 */
void clock_announcements_reach_two_hops() {
    enum : std::size_t { Root, A, B, C, D, Count };
    Field field(Count, false, {A, B, C, D}, &pausable_package);

    // Close together, everyone hears the root: one board passing an announcement on silences the others.
    field.load();
    const auto before = announcements(field, Count);
    const auto root_before = field.board(Root).count('T');
    field.pass(20'000ms);
    const auto root_sent = field.board(Root).count('T') - root_before;
    const auto passed_on = announcements(field, Count) - before - root_sent;
    std::cout << "clock announcements, five boards in range: the root sent " << root_sent << " in 20 s, the others "
              << "passed on " << passed_on << '\n';
    require(root_sent >= 9 && root_sent <= 21, "the root announces its clock in every Trickle interval");
    require(passed_on <= root_sent + root_sent / 2, "boards that hear the root pass few announcements on");

    // A line 5 m apart: B hears only A and C, never the root.
    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.pass(3000ms);
    const auto owner = field.owner(B);
    const auto history = [&]() -> const bayou::SessionReplica& { return *field.node(B).owner(owner); };
    field.act(B, [](tet::Node& n, std::uint64_t local) { require(n.input("press", local), "B presses"); });
    require(history().progress().committed == 0, "the press waits for the root's clock");

    const auto line_before = announcements(field, Count);
    const auto line_root_before = field.board(Root).count('T');
    field.pass(6000ms);
    require(history().progress().committed == 1 && !history().discarded({.origin = 1, .sequence = 1}),
            "B commits through announcements A passed on");
    require(field.node(A).device().forwarded() > 0 && field.node(B).device().covered() > 0,
            "A passes the root's clock on, and B takes it");

    // Out of reach, B does not hear the root pause and presses. Back in the line, it learns of the pause from A and
    // skips the press once the root's clock, passed on, covers it.
    field.place(B, far);
    field.pass(1000ms);
    field.act(Root, [](tet::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    field.act(B, [](tet::Node& n, std::uint64_t local) { require(n.input("press", local), "B plays on, unaware"); });
    field.place(B, 10.0);
    field.pass(8000ms);
    require(history().progress().committed == 2 && history().discarded({.origin = 1, .sequence = 2}),
            "the press during the pause is skipped");

    // At most one copy per board per root announcement.
    const auto root_line = field.board(Root).count('T') - line_root_before;
    const auto line_total = announcements(field, Count) - line_before;
    std::cout << "clock announcements, five boards in a line: the root sent " << root_line << " in 16 s, the others "
              << "passed on " << line_total - root_line << '\n';
    require(line_total - root_line <= (Count - 1) * root_line, "every board passes an announcement on at most once");
    require(field.node(D).device().covered() > 0, "they reach the end of the line");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_relay_schwi_tests <runtime package directory>");
    full_package = tet::test::read_package(argv[1], "combat");
    mini_package = tet::test::read_package(argv[1], "mini");
    pausable_package = tet::test::read_package(argv[1], "schedule-pausable");
    require(!full_package.empty() && !mini_package.empty() && !pausable_package.empty(), "the packages are built");
    archive_root = std::filesystem::temp_directory_path() / ("tet-node-relay-" + std::to_string(::getpid()));

    owner_commits_through_a_walking_relay();
    relay_keeps_its_own_history_first();
    several_relays_under_loss();
    gossip_reaches_two_hops();
    clock_announcements_reach_two_hops();
    std::filesystem::remove_all(archive_root);
    std::cout << "Node relay and gossip tests passed\n";
}
