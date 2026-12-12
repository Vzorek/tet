// Publications through Node over the Schwi radio, with the `publications` package (games/publications), a game with a
// full root in the default mode: a neighborhood value seen in reach and forgotten out of reach (on the advertisement,
// not a publication, under either kind of root), a player's global value published and crossing hops under loss and
// reordering, the game's shared values identical on every device, and publications sharing a relaying resident's
// airtime with its own records and the records it carries. The same cases are played by its partial-root port
// (games/partial-publications), whose state carrier carries what publications carry in a game with a full root: its
// global fields became neighborhood fields and an LVar.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"
#include "support/neighborhood.hpp"

#include <algorithm>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

std::vector<std::uint8_t> package;
std::vector<std::uint8_t> partial_package; ///< The partial-root port.

// Field codes of the package: class code × 65536 + field code. The build numbers the exported player 1, root 2.
constexpr std::uint32_t beacon = 65537, score = 65538, trophies = 65539;
constexpr std::uint32_t alarms = 131073;
/// The player class's state words, its fields in name order.
enum : std::size_t { BeaconWord, ScoreWord, TrophiesWord };
/// The game's shared values, in name order.
enum : std::uint8_t { AlarmsShared, SirenShared };

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

/// One resident: Node over real Flood and Schwi, with receiver-side loss and optional reordering.
struct Resident {
    std::size_t index;
    bool full;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    double loss = 0;
    bool reorder = false;
    std::vector<std::vector<std::byte>> held; ///< Radio frames held back to be delivered in shuffled order.
    std::vector<std::pair<std::uint64_t, std::uint8_t>> sent; ///< Local time and first byte of every frame sent.

    Resident(std::size_t i, bool full_root, std::string class_name)
        : index(i), full(full_root), random(i + 17),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", std::move(class_name), Router::max_payload_size, index == 0,
            [this] { return random(); },
            full ? tet::RootType::Full : tet::RootType::Partial);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) { transmit(bytes, ttl); };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { transmit(bytes, 1); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + 1000;
    }

    void transmit(const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
        require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
        sent.emplace_back(local(), bytes[0]);
        router->send({.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes},
                     ttl);
    }

    std::size_t count(std::uint8_t tag, std::size_t from = 0) const {
        return static_cast<std::size_t>(std::count_if(sent.begin() + static_cast<std::ptrdiff_t>(from), sent.end(),
                                                      [&](const auto& item) { return item.second == tag; }));
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// Resident 0 is the root and plays the game. Residents hear each other within 6 m.
class Field {
  public:
    std::chrono::milliseconds now{0};

    /// A game with a full root is played under a full root, a game with a partial root (`game`, the partial-root port)
    /// under a partial root.
    Field(std::size_t count, bool full, const std::vector<std::size_t>& players,
          const std::vector<std::uint8_t>& game = package) {
        const auto type = m_sim.add_device_class(
            [this, full, players, index = std::size_t{0}]() mutable {
                const auto plays = std::ranges::find(players, index) != players.end();
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, full, i == 0 ? "game" : plays ? "player" : "")};
            },
            schwi::on<Act>([this](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                deliver_held(*state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    auto& resident = *state.resident;
                    bind(ctx, resident);

                    if (std::uniform_real_distribution<>(0, 1)(m_random) < resident.loss)
                        return;

                    if (resident.reorder)
                        resident.held.push_back(event.payload);
                    else
                        resident.transport.handle_radio_receive(event.payload);
                }));

        for (std::size_t i = 0; i < count; ++i) {
            m_nodes.push_back(m_sim.add_device(type));
            place(i, 0.5 * static_cast<double>(i));
        }

        const tet::Setup setup{.number = 1, .name = "publications", .game = tet::decode_package_index(game).name};

        for (std::size_t i = 0; i < count; ++i) {
            node(i).library().put(game);
            node(i).library().put(tet::encode(setup));
            m_setup = setup.number;
        }
    }

    Resident& resident(std::size_t i) {
        return *m_sim.state(m_nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    std::size_t size() const {
        return m_nodes.size();
    }

    std::uint32_t owner(std::size_t i) {
        return tet::test::owner_of(node(0).device().state(), mac(i));
    }

    void place(std::size_t i, double x) {
        m_sim.set_position(m_nodes[i], {.x = x, .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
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

    /// The root creates and starts the session while every resident stands close.
    void load() {
        act(0, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(m_setup, local); });
        pass(8000ms);

        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            require(node(i).status() == tet::test::Node::Status::Loaded ||
                        node(i).status() == tet::test::Node::Status::Unassigned,
                    "every resident loads the session");

        act(0, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    /// An input, by the name the `generic` device adapter knows.
    void press(std::size_t i, const std::string& name, unsigned times = 1) {
        for (unsigned e = 0; e < times; ++e) {
            act(i, [&](tet::test::Node& n, std::uint64_t local) {
                require(n.input(name, local), "an input is an event");
            });
            pass(300ms);
        }
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* session = node(i).partial();
        require(session != nullptr, "a session is loaded");
        return *session;
    }

    /// The root's view of player device `i`.
    const tet::partial::RootViews::Device& views(std::size_t i) {
        const auto* device = run(0).views()->device(mac(i));
        require(device != nullptr, "the root keeps views of every player device");
        return *device;
    }

    /// Word `index` of player device `i`'s state as the root holds it.
    std::uint64_t at_root(std::size_t i, std::size_t index) {
        return run(i).game()->value(views(i).view->actual(), index);
    }

    /// Word `index` of player device `i`'s own state.
    std::uint64_t own(std::size_t i, std::size_t index) {
        return run(i).game()->value(run(i).local()->state(), index);
    }

    /// The global value `code` of player device `owner` as resident `i` heard it published.
    std::optional<std::uint64_t> published(std::size_t i, std::size_t owner, std::uint32_t code) {
        const auto value = run(i).publications().global(this->owner(owner), code);
        return value ? std::optional<std::uint64_t>(value->value) : std::nullopt;
    }

    /// Shared value `slot` as resident `i` shows it: a player device its held values, the root its ordered ones.
    std::int64_t shared(std::size_t i, std::uint8_t slot) {
        if (const auto* root = run(i).root())
            return root->order()->values()[slot].value;

        const auto* local = run(i).local();
        require(local && local->shared(), "a player device holds the shared values");
        return local->shared()->shown(slot);
    }

    std::uint64_t local(std::size_t i) {
        return resident(i).local();
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            resident(i).loss = loss;
    }

    void set_reorder(bool on) {
        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            resident(i).reorder = on;
    }

  private:
    schwi::Simulation m_sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                       .reachability_threshold = -36.0,
                                       .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> m_nodes;
    std::uint16_t m_setup = 0;
    std::mt19937_64 m_random{42};

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    /// Frames held back since the last poll arrive now, shuffled.
    void deliver_held(Resident& resident) {
        auto held = std::move(resident.held);
        resident.held.clear();
        std::shuffle(held.begin(), held.end(), m_random);

        for (const auto& payload : held)
            resident.transport.handle_radio_receive(payload);
    }
};

/// What resident `i` hears of neighborhood field `code` from the others in reach, the largest.
std::uint32_t heard(Field& field, std::size_t i, std::uint32_t code) {
    const auto* carrier = field.run(i).carrier();
    require(carrier != nullptr, "a session with a neighbor table");
    return heard_by(carrier->neighborhood(), bayou::Observation::NeighborhoodMax, code, field.local(i));
}

/**
 * Line root–A–B–C, each hearing only its neighbours, every frame lost with 20 % probability and frames delivered in
 * shuffled order: A's global score and trophies reach C through B as A's own values.
 */
void global_crosses_hops_under_loss_and_reordering() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, true, {A, B, C});
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.set_loss(0.2);
    field.set_reorder(true);

    for (unsigned round = 0; round < 4; ++round) {
        field.press(A, "score", 2);
        field.press(A, "trophy");
        field.pass(2000ms);
    }

    // A's records give way to values of the game, waiting up to a minute to fill a frame, and frames are lost.
    for (auto waited = 0ms; field.published(C, A, score) != 8u || field.published(C, A, trophies) != 4u;
         waited += 1000ms) {
        require(waited < 300'000ms, "C reads A's score through B");
        field.pass(1000ms);
    }

    require(field.own(A, ScoreWord) == 8 && field.published(C, A, score) == 8u, "C reads A's score through B");
    require(field.published(C, A, trophies) == 4u, "and A's trophies");
    require(field.at_root(A, ScoreWord) == 8, "the root holds them too");

    std::size_t frames = 0, forwarded = 0;

    for (std::size_t i = 0; i < Count; ++i) {
        frames += field.resident(i).count(bayou::PublicationFrame::tag);
        forwarded += field.run(i).publications()._forwarded;
    }

    std::cout << "global, 3 hops, 20 % loss, reordered: " << frames << " publication frames (" << forwarded
              << " passed on) from 4 residents\n";
}

/// Every resident shows the same shared values of the game: the session's start value of the alarm count and every
/// device's writes to it and to the siren.
void shared_values_identical_on_every_device() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, true, {A, B, C});
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    const auto start = field.shared(Root, AlarmsShared);
    require(start == 0 && field.shared(A, AlarmsShared) == start, "every device starts from the alarm count's start");
    field.press(A, "alarm", 2);
    field.press(C, "alarm");
    field.press(B, "siren");
    field.pass(60'000ms);

    for (std::size_t i = 0; i < Count; ++i) {
        require(field.shared(i, AlarmsShared) == start + 3, "every resident shows the start value plus three alarms");
        require(field.shared(i, SirenShared) == 1, "and the raised siren");
    }

    std::cout << "shared values: " << start + 3 << " alarms on every device\n";
}

/// A's global score reaches B and the root by publication, and its neighborhood beacon B by its advertisement.
void full_root_sessions_publish() {
    enum : std::size_t { Root, A, B, Count };
    Field field(Count, true, {A, B});
    field.load();
    field.press(A, "score", 3);
    field.press(A, "ping");

    // A's records give way to values of the game, waiting up to a minute to fill a frame.
    for (auto waited = 0ms; field.published(B, A, score) != 3u; waited += 1000ms) {
        require(waited < 120'000ms, "B reads A's score");
        field.pass(1000ms);
    }

    require(field.published(B, A, score) == 3u, "B reads A's score");
    require(field.published(Root, A, score) == 3u && field.at_root(A, ScoreWord) == 3, "the root reads it too");
    require(heard(field, B, beacon) == 1, "B hears A's beacon on its advertisement");
    require(field.resident(A).count(bayou::PublicationFrame::tag) > 0, "A publishes its score");
    std::cout << "full-root publications: " << field.resident(A).count(bayou::PublicationFrame::tag)
              << " publication frames from A\n";
}

/**
 * A resident plays its own part while relaying another player's backlog near the root, and its score changes with
 * every event: its own records go out on their own uplink, while the records it carries and its publications take
 * turns in the airtime of what it passes on, carried frames at most one a second. Its own records reach the root.
 * Records give way to values of the game, waiting up to a minute to fill a frame, so each phase lasts 70 s.
 */
void publications_share_the_budget() {
    enum : std::size_t { Root, Owner, Relaying, Count };
    Field field(Count, true, {Owner, Relaying});
    field.load();

    field.place(Owner, 300);
    field.place(Relaying, 303);
    field.pass(6000ms);
    field.press(Owner, "score", 20);
    field.pass(70'000ms);
    require(field.node(Relaying).relay().stored() > 0, "the relaying resident carries a backlog");

    field.place(Relaying, 3);
    auto& relaying = field.resident(Relaying);
    const auto before = relaying.sent.size();
    const auto carried_before = field.node(Relaying).relay()._sent_up;
    field.press(Relaying, "score", 10);
    field.pass(70'000ms);

    const auto carried = field.node(Relaying).relay()._sent_up - carried_before;
    const auto events = relaying.count(tet::UplinkFrame::tag, before);
    const auto published = relaying.count(bayou::PublicationFrame::tag, before);
    const auto own = events - carried;
    std::cout << "shared budget near the root in 73 s: " << own << " own, " << carried << " carried event frames, "
              << published << " publication frames, of " << relaying.sent.size() - before << " frames\n";
    require(own > 0 && carried > 0 && published > 0, "its own records, relaying and publications all get turns");
    require(carried <= 73, "carried frames go at most one a second");

    field.pass(40'000ms);
    require(field.views(Relaying).admitted == field.run(Relaying).records().made(),
            "the relaying resident's own records reach the root");
    require(field.published(Root, Relaying, score) == 10u && field.at_root(Relaying, ScoreWord) == 10,
            "and the root reads its score");
}

// The partial-root port's codes: player fields as above; the root's LVar slots in declaration order.
enum : std::uint8_t { AlarmSlot, SirenSlot, TrophySlot };

/// LVar slot `slot` as device `i` reads it.
std::uint32_t lvar(Field& field, std::size_t i, std::uint8_t slot) {
    const auto& session = field.run(i);
    return session.root() ? session.root()->lvar(slot) : session.carrier()->lvars().value(slot);
}

/**
 * A pings while B stands next to it and C two hops away. B hears A's beacon; C, out of A's reach, never does, as nobody
 * passes an advertisement on. Once B walks away, it forgets the beacon after the leave time. The same under either kind
 * of root: neighborhood values travel on the advertisement (docs/full-root.md).
 */
void neighborhood_seen_in_reach_and_expiring(bool full) {
    enum : std::size_t { Root, A, B, C, Count };
    constexpr std::uint64_t advertise_ms = 5000, leave_ms = 20'000; // the build's defaults: players read each other

    Field field = full ? Field(Count, true, {A, B, C}) : Field(Count, false, {A, B, C}, partial_package);
    field.load();
    field.place(Root, 0);
    field.place(A, 20);
    field.place(B, 25);
    field.place(C, 30);
    field.pass(std::chrono::milliseconds(leave_ms + 2000));
    field.press(A, "ping", 3);
    field.pass(6000ms);

    require(heard(field, B, beacon) == 3, "B, in A's reach, hears A's beacon");
    require(heard(field, C, beacon) == 0, "C, two hops away, does not");
    field.pass(30'000ms);
    require(heard(field, B, beacon) == 3, "B keeps it while in reach");

    field.place(B, 300);
    const auto left = field.local(B);
    const auto forgot = [&] {
        for (auto waited = 0ms; waited < 40'000ms; waited += 1000ms) {
            if (heard(field, B, beacon) == 0)
                return true;

            field.pass(1000ms);
        }

        return false;
    }();
    require(forgot, "B forgets it out of reach");
    const auto after = field.local(B) - left;
    require(after + advertise_ms >= leave_ms, "not before the leave time after the last beacon B heard");
    std::cout << (full ? "full" : "partial") << "-root neighborhood: seen at 5 m, not two hops away, forgotten "
              << after / 1000
              << " s after leaving; " << field.resident(A).count(tet::partial::StateFrame::tag)
              << " state frames from A in about 70 s\n";
}

/// The partial-root port of `global_crosses_hops_under_loss_and_reordering`: the trophies are an LVar, the score a
/// neighborhood field, which does not cross hops.
void partial_lvars_cross_hops_under_loss_and_reordering() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, false, {A, B, C}, partial_package);
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.set_loss(0.2);
    field.set_reorder(true);

    for (unsigned round = 0; round < 4; ++round) {
        field.press(A, "score", 2);
        field.press(A, "trophy");
        field.pass(2000ms);
    }

    field.pass(60'000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(lvar(field, i, TrophySlot) == 4, "every device reads A's trophies, C through B");

    require(heard(field, B, score) == 8, "B, in A's reach, hears A's score");
    require(heard(field, C, score) == 0, "C, two hops from A, does not");

    std::size_t frames = 0;

    for (std::size_t i = 0; i < Count; ++i)
        frames += field.resident(i).count(tet::partial::StateFrame::tag);

    std::cout << "partial-root LVars, 3 hops, 20 % loss, reordered: " << frames
              << " state frames from 4 devices in about 80 s\n";
}

/// The partial-root port of `environment_identical_on_every_device`: the alarm count's start value and every
/// contribution.
void partial_environment_identical_on_every_device() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, false, {A, B, C}, partial_package);
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.press(A, "alarm", 2);
    field.press(C, "alarm");
    field.press(B, "siren");
    field.pass(60'000ms);

    const auto expected = lvar(field, B, AlarmSlot);

    for (std::size_t i = 0; i < Count; ++i) {
        require(lvar(field, i, AlarmSlot) == expected, "every device reads the same alarm count");
        require(lvar(field, i, SirenSlot) == 1, "and the raised siren");
    }

    const auto& library = field.node(Root).library();
    const auto& control = field.node(Root).device().state();
    const auto environment =
        tet::resolve_environment(tet::decode_package_index(library.package_source(control.game)),
                                 tet::decode_setup(library.read(tet::setup_id(control.setup))), control.seed());
    const auto start = std::find_if(environment.begin(), environment.end(),
                                    [](const auto& value) { return value.code == alarms; });
    require(start != environment.end() && start->value >= 1, "the session drew the alarm count's start");
    require(expected == start->value + 3, "the alarm count is the session's start value plus three alarms");
    std::cout << "partial-root environment: " << expected << " alarms on every device\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_publication_schwi_tests <runtime package directory>");
    package = tet::test::read_package(argv[1], "publications");
    partial_package = tet::test::read_package(argv[1], "partial-publications");
    require(!package.empty() && !partial_package.empty(), "the packages are built");

    neighborhood_seen_in_reach_and_expiring(true);
    global_crosses_hops_under_loss_and_reordering();
    shared_values_identical_on_every_device();
    full_root_sessions_publish();
    publications_share_the_budget();
    neighborhood_seen_in_reach_and_expiring(false);
    partial_lvars_cross_hops_under_loss_and_reordering();
    partial_environment_identical_on_every_device();
    std::cout << "Node publication tests passed\n";
}
