// Publications through Node over the Schwi radio, with the cached `publications` package (native/publications), a
// game with a full root: a neighborhood value seen in reach and forgotten out of reach, a global value crossing hops
// under loss and reordering, environment values identical on every device, and publications sharing a resident's budget
// with its own history and relaying. The same cases are played by its partial-root port (native/partial-publications),
// whose state carrier carries what publications carry in a game with a full root: its global fields became neighborhood
// fields and an LVar.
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
using Traffic = bayou::PublicationTraffic;
using Carried = bayou::HistoryRouter::Carried;

std::vector<std::uint8_t> package;
std::vector<std::uint8_t> partial_package; ///< The partial-root port.
std::filesystem::path archive_root;

// Field codes of the package: class code × 65536 + field code. The build numbers the exported player 1, root 2.
constexpr std::uint32_t beacon = 65537, score = 65538, trophies = 65539;
constexpr std::uint32_t alarms = 131073, siren = 131074;
// Event codes, in name order.
enum : std::uint32_t { Alarm = 1, Ping, Score, Siren, Trophy };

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
    std::filesystem::path archive;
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

    Resident(std::size_t i, bool full_root, std::filesystem::path directory)
        : index(i), full(full_root), archive(std::move(directory)), random(i + 17),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        if (index == 0 && full)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", Router::max_payload_size, index == 0, [this] { return random(); },
            full ? tet::RootType::Full : tet::RootType::Partial, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) { transmit(bytes, ttl); };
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

/// Resident 0 is the root and is given the singleton class. Residents hear each other within 6 m.
class Field {
  public:
    std::chrono::milliseconds now{0};

    /// A game with a full root is played under a full root, a game with a partial root (`game`, the partial-root port)
    /// under a partial root.
    Field(std::size_t count, bool full, const std::vector<std::size_t>& players,
          const std::vector<std::uint8_t>& game = package)
        : m_directory(archive_root / std::to_string(m_next_field++)) {
        const auto type = m_sim.add_device_class(
            [this, full, index = std::size_t{0}]() mutable {
                return State{.resident = std::make_unique<Resident>(index++, full, m_directory)};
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

        tet::Setup setup{.name = "publications",
                         .revision = 1,
                         .game = tet::decode_package_index(game).name,
                         .entries = {{.mac = mac(0), .class_name = "root"}}};

        for (const auto player : players)
            setup.entries.push_back({.mac = mac(player), .class_name = "player"});

        for (std::size_t i = 0; i < count; ++i) {
            node(i).library().put(game);
            m_setup = node(i).library().put(tet::encode(setup));
        }

        // Owner ids follow the setup sorted by MAC, from 2: the root is 2.
        m_owner_ids.push_back({0, 2});

        for (std::size_t i = 0; i < players.size(); ++i)
            m_owner_ids.push_back({players[i], static_cast<std::uint32_t>(i + 3)});
    }

    ~Field() {
        m_nodes.clear();
        std::filesystem::remove_all(m_directory);
    }

    Field(const Field&) = delete;
    Field& operator=(const Field&) = delete;

    Resident& resident(std::size_t i) {
        return *m_sim.state(m_nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    std::size_t size() const {
        return m_nodes.size();
    }

    std::uint32_t owner(std::size_t i) const {
        for (const auto& [index, id] : m_owner_ids) {
            if (index == i)
                return id;
        }

        require(false, "the resident has a part");
        return 0;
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

    /// An input of a game with a partial root, by the name its `generic` device adapter knows.
    void press(std::size_t i, const std::string& name, unsigned times = 1) {
        for (unsigned e = 0; e < times; ++e) {
            act(i, [&](tet::test::Node& n, std::uint64_t local) {
                require(n.input(name, local), "an input is an event");
            });
            pass(300ms);
        }
    }

    void play(std::size_t i, std::uint32_t event, unsigned times = 1) {
        for (unsigned e = 0; e < times; ++e) {
            act(i, [&](tet::test::Node& n, std::uint64_t local) {
                require(n.submit(owner(i), {event}, local) == bayou::Result::Applied, "an event is accepted");
            });
            pass(300ms);
        }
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
    static inline unsigned m_next_field = 0;
    std::filesystem::path m_directory;
    schwi::Simulation m_sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                       .reachability_threshold = -36.0,
                                       .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> m_nodes;
    std::vector<std::pair<std::size_t, std::uint32_t>> m_owner_ids;
    std::uint64_t m_setup = 0;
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

/// A player device's own view of one of its fields.
std::uint32_t own_value(Field& field, std::size_t player, std::uint32_t code) {
    const auto value = field.node(player).global(field.owner(player), code);
    require(value.has_value(), "a resident reads its own global value");
    return value->value;
}

/**
 * A pings while B stands next to it and C two hops away. B reads A's beacon; C, out of A's reach,
 * never does, as nobody passes a neighborhood on. Once B walks away, it forgets the beacon within the expiry.
 */
void neighborhood_seen_in_reach_and_expiring() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, true, {A, B, C});
    field.load();
    field.place(Root, 0);
    field.place(A, 20);
    field.place(B, 25);
    field.place(C, 30);
    // C heard A's beacon while every resident stood close to load; wait until it has forgotten it.
    field.pass(std::chrono::milliseconds(Traffic::expiry_ms + 2000));
    require(!field.node(C).neighborhood(field.owner(A), beacon, field.local(C)), "C forgets the beacon of loading");
    field.play(A, Ping, 3);
    field.pass(6000ms);

    const auto seen = field.node(B).neighborhood(field.owner(A), beacon, field.local(B));
    require(seen && seen->value == 3, "B, in A's reach, reads A's beacon");
    require(!field.node(C).neighborhood(field.owner(A), beacon, field.local(C)), "C, two hops away, does not");
    require(field.node(A).neighborhood(field.owner(A), beacon, field.local(A))->value == 3, "A reads its own");

    // An advertisement repeats while nothing changes, so B keeps it in reach.
    field.pass(30'000ms);
    require(field.node(B).neighborhood(field.owner(A), beacon, field.local(B)).has_value(), "B keeps it in reach");

    field.place(B, 300);
    const auto left = field.local(B);
    // The last advertisement B heard may be up to one advertising period older than its leaving.
    field.pass(std::chrono::milliseconds(Traffic::expiry_ms - Traffic::advertise_ms - 2000));
    require(field.node(B).neighborhood(field.owner(A), beacon, field.local(B)).has_value(),
            "B still remembers it within the expiry");
    field.pass(std::chrono::milliseconds(Traffic::advertise_ms + 4000));
    require(!field.node(B).neighborhood(field.owner(A), beacon, field.local(B)),
            "B forgets the beacon once out of reach for longer than the expiry");
    std::cout << "neighborhood: seen at 5 m, not two hops away, forgotten " << (field.local(B) - left) / 1000
              << " s after leaving; " << field.resident(A).count(bayou::PublicationFrame::tag)
              << " publication frames from A in about 70 s\n";
}

/**
 * Line root–A–B–C, each hearing only its neighbours, every frame lost with 20 % probability and frames delivered in
 * shuffled order: A's global score and trophies reach C through B and end at A's own values.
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
        field.play(A, Score, 2);
        field.play(A, Trophy);
        field.pass(2000ms);
    }

    field.pass(60'000ms);
    const auto at_c = field.node(C).global(field.owner(A), score);
    const auto trophies_at_c = field.node(C).global(field.owner(A), trophies);
    require(at_c && at_c->value == 8 && own_value(field, A, score) == 8, "C reads A's score through B");
    require(trophies_at_c && trophies_at_c->value == 4, "and A's trophies");
    require(field.node(Root).global(field.owner(A), score)->value == 8, "the root reads them too");

    std::size_t frames = 0, forwarded = 0;

    for (std::size_t i = 0; i < Count; ++i) {
        frames += field.resident(i).count(bayou::PublicationFrame::tag);
        forwarded += field.node(i).publications()._forwarded;
    }

    std::cout << "global, 3 hops, 20 % loss, reordered: " << frames << " publication frames (" << forwarded
              << " passed on) from 4 residents in about 80 s\n";
}

/// Every device that runs a class reads the same environment values: the root's start value and all contributions.
void environment_identical_on_every_device() {
    enum : std::size_t { Root, A, B, C, Count };
    Field field(Count, true, {A, B, C});
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.play(A, Alarm, 2);
    field.play(C, Alarm);
    field.play(B, Siren);
    field.pass(60'000ms);

    const auto start = field.node(A).owner(field.owner(A))->stable_value(0);
    require(start && *start >= 3, "A's own ledger holds the start value and its own alarms");
    const auto expected = field.node(B).environment(alarms);
    require(expected.has_value(), "B reads the alarm count");

    for (const auto i : {A, B, C}) {
        require(field.node(i).environment(alarms) == expected, "every player device reads the same alarm count");
        require(field.node(i).environment(siren) == 1u, "and the raised siren");
    }

    // Each player device's own ledger has the session's start value plus its own alarms; the others' come by
    // publication.
    require(*expected == *start - 2 + 3, "the alarm count is the start value plus three alarms");

    require(field.node(Root).environment(alarms) == expected && field.node(Root).environment(siren) == 1u,
            "the root reads the same values");
    std::cout << "environment: " << *expected << " alarms on every device\n";
}

/**
 * Full-root session: A's global score and neighborhood beacon reach B and the root, which also learns A's
 * environment contributions from its own copy of A's history.
 */
void full_root_sessions_publish() {
    enum : std::size_t { Root, A, B, Count };
    Field field(Count, true, {A, B});
    field.load();
    field.play(A, Score, 3);
    field.play(A, Ping);
    field.pass(20'000ms);

    require(field.node(B).global(field.owner(A), score)->value == 3, "B reads A's score");
    require(field.node(Root).global(field.owner(A), score)->value == 3, "the root reads it too");
    require(field.node(B).neighborhood(field.owner(A), beacon, field.local(B))->value == 1, "B reads A's beacon");
    std::cout << "full-root publications: " << field.resident(A).count(bayou::PublicationFrame::tag)
              << " publication frames from A\n";
}

/**
 * A resident plays its own part while relaying another owner's backlog near the root, and its score changes with
 * every event: its own history keeps every other packet, relaying and publications take turns in the rest, and its own
 * events commit. Nothing sends more than one packet a second.
 */
void publications_share_the_budget() {
    enum : std::size_t { Root, Owner, Relaying, Count };
    Field field(Count, true, {Owner, Relaying});
    field.load();

    field.place(Owner, 300);
    field.place(Relaying, 303);
    field.pass(6000ms);
    field.play(Owner, Score, 20);
    field.pass(30'000ms);
    // The owner's 20 events fit two uplink frames; its history's seals and progress come with them.
    require(field.node(Relaying).relay().stored() >= 2, "the relaying resident carries a backlog");

    field.place(Relaying, 3);
    auto& relaying = field.resident(Relaying);
    const auto before = relaying.sent.size();
    field.play(Relaying, Score, 10);
    field.pass(20'000ms);

    std::size_t own = 0, carried = 0, published = 0, other = 0;
    std::optional<std::uint64_t> previous; ///< When the router last sent.

    for (std::size_t i = before; i < relaying.sent.size(); ++i) {
        const auto [time, tag] = relaying.sent[i];
        const bool routed = tag == 0xb4 || tag == static_cast<std::uint8_t>(Carried::Up) ||
                            tag == bayou::PublicationFrame::tag;
        own += tag == 0xb4;
        carried += tag == static_cast<std::uint8_t>(Carried::Up);
        published += tag == bayou::PublicationFrame::tag;
        other += !routed;

        // Run control and cache traffic keep their own schedules.
        if (!routed)
            continue;

        require(!previous || time - *previous >= 1000, "the router sends at most one packet a second");
        previous = time;
    }

    std::cout << "shared budget: " << own << " own, " << carried << " carried, " << published << " publication frames\n";
    require(carried > 0 && published > 0, "relaying and publications both get turns");
    // The owner's ten events and their seals take fewer frames than they did in 184-byte datagrams, so its history
    // runs out of packets before the others do (12 own, 6 carried and 5 publication frames then; 10, 6 and 6 now).
    require(own + 2 >= carried + published, "histories keep about every other packet");
    field.pass(40'000ms);
    require(field.node(Root).owner(field.owner(Relaying))->progress().committed == 10,
            "the relaying resident's own events commit");
    require(field.node(Root).global(field.owner(Relaying), score)->value == 10, "and the root reads its score");
    std::cout << "shared budget near the root in 23 s: " << own << " own history, " << carried << " carried, "
              << published << " publication frames (" << other << " run control and cache)\n";
}

// The partial-root port's codes: player fields as above; the root's LVar slots in declaration order.
enum : std::uint8_t { AlarmSlot, SirenSlot, TrophySlot };

/// What resident `i` hears of neighborhood field `code` from the others in reach, the largest.
std::uint32_t heard(Field& field, std::size_t i, std::uint32_t code) {
    const auto* run = field.node(i).partial();
    require(run != nullptr && run->carrier() != nullptr, "a partial-root run");
    return run->carrier()->aggregate(bayou::Observation::NeighborhoodMax, code, field.local(i));
}

/// LVar slot `slot` as device `i` reads it.
std::uint32_t lvar(Field& field, std::size_t i, std::uint8_t slot) {
    const auto* run = field.node(i).partial();
    require(run != nullptr, "a partial-root run");
    return run->root() ? run->root()->lvar(slot) : run->carrier()->lvars().value(slot);
}

/// The partial-root port of `neighborhood_seen_in_reach_and_expiring`: the state carrier's beacon instead of
/// publications.
void partial_neighborhood_seen_in_reach_and_expiring() {
    enum : std::size_t { Root, A, B, C, Count };
    constexpr std::uint64_t advertise_ms = 5000, leave_ms = 20'000; // the build's defaults: players read each other

    Field field(Count, false, {A, B, C}, partial_package);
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
    std::cout << "partial-root neighborhood: seen at 5 m, not two hops away, forgotten " << after / 1000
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

    const auto session =
        tet::decode_session(field.node(Root).library().read(field.node(Root).device().state().session));
    const auto start = std::find_if(session.environment.begin(), session.environment.end(),
                                    [](const auto& value) { return value.code == alarms; });
    require(start != session.environment.end() && start->value >= 1, "the session drew the alarm count's start");
    require(expected == start->value + 3, "the alarm count is the session's start value plus three alarms");
    std::cout << "partial-root environment: " << expected << " alarms on every device\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_publication_schwi_tests <runtime package directory>");
    package = tet::test::read_package(argv[1], "publications");
    partial_package = tet::test::read_package(argv[1], "partial-publications");
    require(!package.empty() && !partial_package.empty(), "the packages are built");
    archive_root = std::filesystem::temp_directory_path() / ("tet-node-publication-" + std::to_string(::getpid()));

    neighborhood_seen_in_reach_and_expiring();
    global_crosses_hops_under_loss_and_reordering();
    environment_identical_on_every_device();
    full_root_sessions_publish();
    publications_share_the_budget();
    partial_neighborhood_seen_in_reach_and_expiring();
    partial_lvars_cross_hops_under_loss_and_reordering();
    partial_environment_identical_on_every_device();
    std::filesystem::remove_all(archive_root);
    std::cout << "Node publication tests passed\n";
}
