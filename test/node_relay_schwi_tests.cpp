// Relaying through Node over the Schwi radio, on the timers game (a full root, the default mode, no shared values): a
// player device out of the root's reach gets its records to the root, and the root's acks back, through a walking
// resident outside the game that keeps them in its `bayou::Relay` ring; a relaying player device sends its own records
// beside the ones it carries, which take at most about every other frame; several walking residents relay for two
// player devices under 20 % loss, each ring within its bytes.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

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

/// The player class's state words, its fields in name order.
enum : std::size_t { Opened, Score };

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

/// One resident: Node over real Flood and Schwi, with receiver-side loss. Counts what it sends by frame tag.
struct Resident {
    std::size_t index;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    double loss = 0;
    std::vector<std::uint8_t> sent; ///< First byte of every frame sent, in order.

    Resident(std::size_t i, std::string class_name)
        : index(i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", std::move(class_name), Router::max_payload_size, index == 0,
            [this] { return random(); },
            tet::RootType::Full);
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
        sent.push_back(bytes[0]);
        router->send({.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes},
                     ttl);
    }

    std::size_t count(std::uint8_t tag) const {
        return static_cast<std::size_t>(std::count(sent.begin(), sent.end(), tag));
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// Resident 0 is the root, outside the game. Residents hear each other within 6 m.
class Field {
  public:
    std::chrono::milliseconds now{0};

    /// `players` lists the residents that play the class `player`; the others are outside the game.
    Field(std::size_t count, const std::vector<std::size_t>& players) {
        const auto type = m_sim.add_device_class(
            [players, index = std::size_t{0}]() mutable {
                const auto plays = std::ranges::find(players, index) != players.end();
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, plays ? "player" : "")};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.resident);

                    if (std::uniform_real_distribution<>(0, 1)(m_random) >= state.resident->loss)
                        state.resident->transport.handle_radio_receive(event.payload);
                }));

        for (std::size_t i = 0; i < count; ++i) {
            m_nodes.push_back(m_sim.add_device(type));
            place(i, 0.5 * static_cast<double>(i));
        }

        tet::Setup setup{.number = 1, .name = "relay", .game = tet::decode_package_index(package).name};

        for (std::size_t i = 0; i < count; ++i) {
            node(i).library().put(package);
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

    /// The root creates and starts the session while every resident stands close; once a minute of the game has passed,
    /// which `score` needs, each of `players` opens.
    void load(const std::vector<std::size_t>& players) {
        act(0, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(m_setup, local); });
        pass(8000ms);

        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            require(node(i).status() == tet::test::Node::Status::Loaded ||
                        node(i).status() == tet::test::Node::Status::Unassigned,
                    "every resident loads the session");

        act(0, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(61'000ms);

        for (const auto i : players)
            press(i, "open");

        for (auto waited = 0ms; !std::ranges::all_of(players, [&](std::size_t i) { return agreed(i); });
             waited += 1000ms) {
            require(waited < 60'000ms, "the root holds every opening");
            pass(1000ms);
        }
    }

    void press(std::size_t i, const std::string& input) {
        act(i, [&](tet::test::Node& n, std::uint64_t local) { require(n.input(input, local), "an input is an event"); });
        pass(300ms);
    }

    /// Player device `i` scores `times` times, 3 points each.
    void play(std::size_t i, unsigned times) {
        for (unsigned e = 0; e < times; ++e)
            press(i, "score");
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

    /// Points of player device `i` at the root.
    std::uint64_t at_root(std::size_t i) {
        return run(i).game()->value(views(i).view->actual(), Score);
    }

    /// The root holds every record of player device `i`, it knows so, and the root's view is its state.
    bool agreed(std::size_t i) {
        const auto& records = run(i).records();
        return records.acked() == records.made() && views(i).admitted == records.made() &&
               views(i).view->actual() == run(i).local()->state();
    }

    /// The root holds every record of player device `i`, whether or not its ack got back.
    bool held(std::size_t i) {
        return views(i).admitted == run(i).records().made();
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            resident(i).loss = loss;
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
};

constexpr double near_root = 3.0, between = 150.0, far = 300.0;

/**
 * The player device plays far from the root; a resident outside the game walks between them. Its records reach the
 * root only through the walker's ring, and the root's acks travel back the same way.
 */
void records_travel_through_a_walking_resident() {
    enum : std::size_t { Root, Owner, Walker, Count };
    Field field(Count, {Owner});
    field.load({Owner});

    field.place(Owner, far);
    field.place(Walker, far + 3);
    field.pass(6000ms);
    field.play(Owner, 6);
    field.pass(20'000ms);
    require(field.at_root(Owner) == 0, "the root never hears the player device directly");
    require(field.node(Walker).relay().stored() > 0, "the walker stores its records");
    std::cout << "walking resident: " << field.node(Walker).relay().stored() << " frames in "
              << field.node(Walker).relay().used_bytes() << " ring bytes after six events\n";

    unsigned trips = 0;

    // Each way the walker passes a place out of everyone's reach, so the player device is out of its reach when the
    // root's ack comes.
    while (trips < 8 && !field.agreed(Owner)) {
        ++trips;
        field.place(Walker, between);
        field.pass(6000ms);
        field.place(Walker, near_root);
        field.pass(40'000ms);
        field.place(Walker, between);
        field.pass(6000ms);
        field.place(Walker, far + 3);
        field.pass(20'000ms);
    }

    require(field.agreed(Owner) && field.at_root(Owner) == 18, "the root holds every event and the player knows it");

    const auto& relay = field.node(Walker).relay();
    std::cout << "walking resident: " << trips << " trips; stored " << relay._stored_up << " up, " << relay._stored_down
              << " down; carried " << relay._sent_up << " up, " << relay._sent_down << " down\n";
}

/**
 * A relaying player device that plays itself sends its own records while it carries another's: its own uplink is an
 * airtime source of its own, and what it carries goes at most once a second. Its own records reach the root.
 */
void relaying_player_keeps_its_own_records_going() {
    enum : std::size_t { Root, Owner, Carrier, Count };
    Field field(Count, {Owner, Carrier});
    field.load({Owner, Carrier});

    field.place(Owner, far);
    field.place(Carrier, far + 3);
    field.pass(6000ms);
    field.play(Owner, 20);
    field.pass(30'000ms);
    require(field.node(Carrier).relay().stored() > 0, "the carrier holds a backlog");

    // Back at the root with a backlog of carried frames, the carrier plays as well.
    field.place(Carrier, near_root);
    auto& sent = field.resident(Carrier).sent;
    const auto before = sent.size();
    const auto carried_before = field.node(Carrier).relay()._sent_up;
    field.play(Carrier, 10);
    field.pass(20'000ms);

    // Carried frames are the relay's count; the rest of its event frames are its own.
    const auto carried = field.node(Carrier).relay()._sent_up - carried_before;
    const auto events = static_cast<std::size_t>(
        std::count(sent.begin() + static_cast<std::ptrdiff_t>(before), sent.end(), tet::UplinkFrame::tag));
    const auto own = events - carried;
    std::cout << "own records first: " << own << " own and " << carried << " carried event frames in 23 s near the root\n";
    require(carried > 0 && own > 0, "both its own and the carried records go out");
    require(own + 1 >= carried, "carried frames take at most about every other one");
    require(field.held(Owner) && field.at_root(Owner) == 60, "the carrier delivered the other's records meanwhile");
    field.pass(20'000ms);
    require(field.agreed(Carrier) && field.at_root(Carrier) == 30, "the carrier's own records reach the root");
}

/**
 * Two player devices far away, three residents walking together and relaying, 20 % loss: every record of both reaches
 * the root, both learn it, and each ring stays within its bytes.
 */
void several_walking_residents_under_loss() {
    enum : std::size_t { Root, First, Second, Walker1, Walker2, Walker3, Count };
    Field field(Count, {First, Second});
    field.load({First, Second});
    field.set_loss(0.2);

    const auto walk = [&](double x) {
        field.place(Walker1, x);
        field.place(Walker2, x + 1);
        field.place(Walker3, x + 2);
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
    const auto done = [&] { return field.agreed(First) && field.agreed(Second); };

    while (trips < 10 && !done()) {
        ++trips;
        walk(between);
        field.pass(6000ms);
        walk(near_root);
        field.pass(40'000ms);
        walk(between);
        field.pass(6000ms);
        walk(far + 1);
        field.pass(20'000ms);
    }

    require(done() && field.at_root(First) == 15 && field.at_root(Second) == 15,
            "every record of both reaches the root, and both learn it");
    std::size_t carried = 0;

    for (const auto walker : {Walker1, Walker2, Walker3}) {
        require(field.node(walker).relay().used_bytes() <= bayou::Relay::ring_bytes,
                "each ring stays within its bytes");
        carried += field.node(walker).relay()._sent_up + field.node(walker).relay()._sent_down;
    }

    std::cout << "three walking residents, 20 % loss: " << trips << " trips, " << carried << " carried frames\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_relay_schwi_tests <runtime package directory>");
    package = tet::test::read_package(argv[1], "timers");
    require(!package.empty(), "the package is built");

    records_travel_through_a_walking_resident();
    relaying_player_keeps_its_own_records_going();
    several_walking_residents_under_loss();
    std::cout << "Node relay tests passed\n";
}
