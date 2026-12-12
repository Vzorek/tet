// Session control and the game clock through Node over the Schwi radio, on the lights-score game (a full root, the
// default mode): the root and two player devices in a line, each playing `bust` in its `LocalPlay` and sending its
// records to the root's views. A restarted root takes back its clock from its neighbours, or alone goes on from its
// last save, and pauses the session; a device that missed commands rejoins the same session and phase, also after its
// own restart; restarts of anything keep the session and lose no record; an exhausted u32 session clock is a hard error.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {
namespace tet = bricks::tet;
using namespace tet::test;

enum : std::size_t { Root, North, South, Count };
/// The player class's state words, its fields in name order.
enum : std::size_t { Ecto, Score };
constexpr std::uint64_t save_period_ms = 10'000;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

std::vector<std::uint8_t> package_bytes;

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew; ///< Local clock at the first boot; a restart loses it.
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    std::string failure; ///< Last error a poll raised.

    explicit Resident(std::size_t i)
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
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        // The player devices play the class `player`; the root plays the game's own object.
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", "player", Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            router->send(packet(bytes), 1);
        };
        // Receiving a record reads session time, so it fails like a poll once the clock is exhausted.
        router->register_callback([this](Packet received) {
            try {
                node->receive(mac(received.source.value - 1), received.payload, local());
            } catch (const std::exception& error) {
                failure = error.what();
            }
        });
    }

    /// A restart loses the local clock and everything not in flash.
    void restart() {
        booted = now;
        skew = 0;
        boot();
    }

    void poll() {
        try {
            node->poll(local());
        } catch (const std::exception& error) {
            failure = error.what();
        }
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

class Field {
  public:
    std::chrono::milliseconds now{0};

    Field() {
        const auto type = m_sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            m_nodes.push_back(m_sim.add_device(type));
            connect(i);
        }

        const tet::Setup setup{.number = 1, .name = "clock", .game = tet::decode_package_index(package_bytes).name};
        for (std::size_t i = 0; i < Count; ++i) {
            node(i).library().put(package_bytes);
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

    /// Whether device `i` holds the root's register: the root alone keeps every admission.
    bool agrees(std::size_t i) {
        return state(i).seq == state(Root).seq && state(i).session == state(Root).session &&
               state(i).timeline == state(Root).timeline;
    }

    const tet::Register& state(std::size_t i) {
        return node(i).device().state();
    }

    /// Residents stand in a line and hear only their direct neighbours.
    void connect(std::size_t i) {
        m_sim.set_position(m_nodes[i], {.x = 5.0 * static_cast<double>(i), .y = 0.0});
    }

    void isolate(std::size_t i) {
        m_sim.set_position(m_nodes[i], {.x = 1000.0 * static_cast<double>(i + 1), .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        now += 5ms;
        m_sim.at(now, m_nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        m_sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                m_sim.at(now + 20ms, m_nodes[i], Act{.run = [this, i](std::uint64_t) { resident(i).poll(); }});

            m_sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    void load() {
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(m_setup, local); });
        pass(5000ms);
        for (std::size_t i = 0; i < Count; ++i)
            require(node(i).problem().empty() && agrees(i), "every resident loads the session");
    }

    void start() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(600ms);
    }

    /// Starts the session the first time, until every player device shows the lights on, which a bust needs.
    void open() {
        start();

        for (auto waited = 0ms; !lit(Root) || !lit(North) || !lit(South); waited += 500ms) {
            require(waited < 120'000ms, "every player device hears the lights");
            pass(500ms);
        }
    }

    /// Whether `i` shows the lights on: a player device as it holds them, the root as it orders them.
    bool lit(std::size_t i) {
        const auto* session = node(i).partial();

        if (const auto* root = session ? session->root() : nullptr)
            return root->order() && root->order()->values()[0].value == 1;

        const auto* local = session ? session->local() : nullptr;
        return local && local->shared() && local->shared()->shown(0) == 1;
    }

    void pause() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
        pass(600ms);
    }

    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) { resident(i).restart(); });
    }

    /// A player device busts; the root, which plays the game's own object, switches the lights off and on again.
    bool input(std::size_t i) {
        bool accepted = false;

        act(i, [&](tet::test::Node& n, std::uint64_t local) {
            accepted = i == Root ? n.input("off", local) && n.input("on", local) : n.input("bust", local);
        });

        return accepted;
    }

    std::uint64_t clock(std::size_t i) {
        auto& b = resident(i);
        b.now = now;
        return b.node->device().clock().now(b.local());
    }

    bool synchronized(std::size_t i) {
        return node(i).device().clock()._synchronized;
    }

    std::uint64_t distance(std::size_t a, std::size_t b) {
        const auto x = clock(a), y = clock(b);
        return x > y ? x - y : y - x;
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* session = node(i).partial();
        require(session != nullptr, "a session is loaded");
        return *session;
    }

    /// The root's views of player device `i`.
    const tet::partial::RootViews::Device& views(std::size_t i) {
        const auto* device = run(Root).views()->device(mac(i));
        require(device != nullptr, "the root keeps views of every player device");
        return *device;
    }

    /// The root holds every record player device `i` made and acknowledged it, and its view is the device's state.
    bool agreed(std::size_t i) {
        const auto& records = run(i).records();
        return records.acked() == records.made() && views(i).admitted == records.made() &&
               views(i).view->actual() == run(i).local()->state();
    }

    /// The root holds every bust the player device made, `busts` of them, and the two agree.
    void converge(std::size_t player, std::uint64_t busts) {
        for (auto waited = 0ms; !agreed(player); waited += 1000ms) {
            require(waited < 120'000ms, "the root holds every record of the player device");
            pass(1000ms);
        }

        const auto& game = *run(player).game();
        require(game.value(run(player).local()->state(), Score) == busts &&
                    game.value(views(player).view->actual(), Score) == busts,
                "every bust the player device made counts at the root");
    }

    void healthy() {
        for (std::size_t i = 0; i < Count; ++i)
            require(resident(i).failure.empty() && node(i).problem().empty(), "no resident reports a failure");
    }

  private:
    schwi::Simulation m_sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                       .reachability_threshold = -36.0,
                                       .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> m_nodes;
    std::uint16_t m_setup = 0;

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }
};

/// A restarted root takes the clock it defined back from its neighbours and pauses at its boot.
void restarted_root_resumes_its_clock() {
    Field field;
    field.load();
    require(!field.input(North), "a session loads paused");
    field.open();
    field.pass(5000ms);
    require(field.input(North) && field.input(Root), "play is accepted while running");

    const auto session = field.state(North).session;
    const auto before = field.clock(Root);
    field.restart(Root);
    require(!field.synchronized(Root), "a restart loses the clock");
    require(!field.node(Root).device().active(), "the restarted root is paused");

    field.pass(2500ms);
    require(field.synchronized(Root) && field.distance(Root, North) <= 250, "the root resumes the clock it defined");
    require(field.clock(Root) < before + 10'000, "a neighbour answered, so the clock did not skip ahead");
    const auto& timeline = field.state(North).timeline;
    require(!timeline.running() && field.state(North).session == session, "the root restart pauses the same session");
    require(timeline.last_boundary() + 250 >= before && timeline.last_boundary() <= before + 250,
            "the pause is dated to the root's boot");
    // The root's own events are the organizer's; a pause gates the players' input only.
    require(!field.input(North), "the pause gates local input");
    require(field.node(North).render(0)->starts_with("paused "), "the device adapter shows the pause");

    field.start();
    require(field.input(North) && field.input(Root), "play goes on after an explicit start");
    field.converge(North, 2);
    field.healthy();
}

/// Without neighbours, a restarted root goes on from about where it stopped, until it meets them.
void lonely_root_resumes_its_clock() {
    Field field;
    field.load();
    field.open();
    field.pass(35'000ms);
    require(field.input(North), "play is accepted while running");

    const auto before = field.clock(Root);
    field.isolate(Root);
    field.restart(Root);
    field.pass(1500ms);
    require(!field.synchronized(Root), "the root keeps asking before it defines a clock");
    field.pass(1000ms);
    require(field.synchronized(Root), "nobody answered within two seconds, so the root defined a clock");
    field.pass(12'500ms);
    // The saved time lags the true time by at most one save period.
    require(field.distance(Root, North) <= save_period_ms, "it goes on from its last save");
    require(field.state(North).timeline.running() && field.input(North) && field.input(North),
            "residents that have not heard of the restart play on");

    field.connect(Root);
    field.pass(5000ms);
    const auto& timeline = field.state(North).timeline;
    require(!timeline.running(), "the restart pauses the game everywhere");
    require(timeline.last_boundary() + save_period_ms >= before &&
                timeline.last_boundary() <= before + save_period_ms,
            "the pause is dated to the last saved time");
    require(field.distance(Root, North) <= 250, "all have one clock");
    require(!field.input(North), "the pause gates local input");

    field.start();
    require(field.input(North), "play goes on after an explicit start");
    field.converge(North, 4);
    field.healthy();
}

/// A device that misses commands rejoins the same session in the same phase, also after its own restart.
void disconnected_device_rejoins() {
    Field field;
    field.load();
    field.open();
    field.pass(2000ms);
    field.isolate(South);
    require(field.input(South), "an isolated device plays");
    field.pause();
    require(field.input(South), "a device that has not heard of the pause plays on");
    require(field.node(South).render(0)->find("paused") == std::string::npos, "and does not show a pause");

    const auto missed = field.state(South);
    const auto root_clock = field.clock(Root);
    field.restart(South);
    field.pass(200ms);
    require(field.state(South) == missed, "a restarted device keeps its session and phase");
    require(!field.synchronized(South) && field.clock(South) <= root_clock + 200,
            "a device without a clock is never ahead");
    require(field.input(South), "it plays before it knows the time");

    field.connect(South);
    field.pass(3000ms);
    require(field.agrees(South), "it learns the pause from its neighbours");
    require(field.synchronized(South) && field.distance(South, Root) <= 250, "and the time");
    require(!field.input(South) && field.node(South).render(0)->starts_with("paused "), "the pause now applies");
    field.converge(South, 3);
    field.healthy();
}

/// Restarts of player devices, of the root and of everything never change the session or lose events.
void repeated_restarts() {
    Field field;
    field.load();
    field.open();
    require(field.input(North) && field.input(South), "play is accepted while running");
    field.converge(North, 1);

    const auto session = field.state(Root).session;
    std::uint32_t events = 1;
    for (unsigned round = 0; round < 3; ++round) {
        field.restart(North);
        field.restart(South);
        field.pass(3000ms);
        require(field.agrees(North) && field.state(North).timeline.running(),
                "player device restarts change nothing");
        require(field.input(North), "player devices play on");
        ++events;

        const auto before = field.clock(Root);
        field.restart(Root);
        field.pass(3000ms);
        require(field.clock(Root) < before + 10'000 && !field.state(North).timeline.running(),
                "a root restart pauses on the resumed clock");
        field.start();
    }

    field.converge(North, events);
    const auto view = field.views(North).view->actual();
    const auto boundaries = field.state(Root).timeline.boundaries();
    const auto before = field.clock(Root);
    for (std::size_t i = 0; i < Count; ++i)
        field.restart(i);

    field.pass(4000ms);
    for (std::size_t i = 0; i < Count; ++i)
        require(field.state(i).session == session && field.agrees(i), "everything restarted, same session");

    require(!field.state(Root).timeline.running() && field.state(Root).timeline.boundaries() == boundaries + 1,
            "restarting everything pauses the game once");
    require(field.clock(Root) >= before && field.clock(Root) < before + 20'000, "nobody knew the time");
    require(field.run(North).local()->state() == view && field.views(North).view->actual() == view,
            "restarting everything loses no record");
    field.start();
    require(field.input(North), "play goes on");
    field.converge(North, events + 1);
    field.healthy();
}

/// Once the session's u32 milliseconds are spent, events fail explicitly.
void session_clock_exhaustion() {
    Field field;
    field.load();

    // The root hears of ever later clocks, each as late as one can be.
    constexpr std::uint64_t ahead = tet::GameClock::max_ahead_ms - 1000;

    while (field.clock(Root) <= UINT32_MAX) {
        field.healthy();
        const auto before = field.clock(Root);
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.receive(mac(North), tet::encode(tet::RegisterPacket{
                                      .state = n.device().state(), .time = before, .latest = before + ahead}), local);
        });
        field.pass(100ms);
        require(field.clock(Root) > UINT32_MAX || field.clock(Root) + 1000 > std::min<std::uint64_t>(before + ahead, UINT32_MAX), "it moves there");
    }

    field.pass(3000ms);
    field.start();
    require(field.clock(Root) > UINT32_MAX, "the session clock has passed u32");
    // A hard error (docs/porting.md): the input is refused, the session stops, and each render tick indicates
    // the error instead of rendering.
    require(!field.input(North), "an input is refused");
    require(field.node(North).error() == tet::Error::Clock &&
                field.node(North).problem() == "session clock exhausted u32",
            "the device stops on the exhausted clock");
    field.act(North, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
    require(field.node(North).hardware()._error == tet::Error::Clock, "and indicates it each render tick");
    field.pass(5000ms);
    require(field.node(Root).error() == tet::Error::Clock, "the root stops on the exhausted clock too");
    require(!field.input(North) && field.node(North).partial() == nullptr,
            "no event is stamped with a wrapped time: the session is unloaded until a new one");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_clock_schwi_tests <runtime package directory>");
    package_bytes = tet::test::read_package(argv[1], "lights-score");
    require(!package_bytes.empty(), "the lights-score package is built");

    restarted_root_resumes_its_clock();
    lonely_root_resumes_its_clock();
    disconnected_device_rejoins();
    repeated_restarts();
    session_clock_exhaustion();
    std::cout << "Node clock recovery tests passed\n";
}
