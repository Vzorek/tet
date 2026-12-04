// Run control and the game clock through the runtime Node entry point, over Schwi radio.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

enum : std::size_t { Root, North, South, Count };
constexpr std::uint64_t lost_clock_ms = 7ULL * 24 * 3600 * 1000;
constexpr std::uint64_t save_period_ms = 10'000;

// Owner IDs follow the setup sorted by MAC: root 2, north 3, south 4.
constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

constexpr std::uint32_t owner(std::size_t index) {
    return static_cast<std::uint32_t>(index + 2);
}

std::vector<std::uint8_t> package_bytes;
std::filesystem::path archive_root;

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::filesystem::path archive;
    std::uint64_t skew; ///< Local clock at the first boot; a restart loses it.
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    std::string failure; ///< Last error a poll raised.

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
        if (index == Root)
            // The root replays the class for the player devices and also plays it itself: two engines.
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", Router::max_payload_size, index == Root, [this] { return random(); }, tet::RootType::Full,
            std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            router->send(packet(bytes), 0);
        };
        // Receiving a history datagram reads session time, so it fails like a poll once the clock is exhausted (it
        // still relays datagrams then).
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

    Field() : m_directory(archive_root / std::to_string(m_next_field++)) {
        const auto type = m_sim.add_device_class(
            [this, index = std::size_t{0}]() mutable {
                return State{.resident = std::make_unique<Resident>(index++, m_directory)};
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
            m_nodes.push_back(m_sim.add_device(type));
            connect(i);
        }

        const tet::Setup setup{.name = "clock",
                               .revision = 1,
                               .game = tet::decode_package_index(package_bytes).name,
                               .entries = {{.mac = mac(Root), .class_name = "game"},
                                           {.mac = mac(North), .class_name = "game"},
                                           {.mac = mac(South), .class_name = "game"}}};
        for (std::size_t i = 0; i < Count; ++i) {
            node(i).library().put(package_bytes);
            m_setup = node(i).library().put(tet::encode(setup));
        }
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
            require(node(i).problem().empty() && state(i) == state(Root), "every resident loads the session");
    }

    void start() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(600ms);
    }

    /// The combat game does not allow pausing; Device::pause stands in for the pause a root restart makes.
    void pause() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.device().pause(local); });
        pass(600ms);
    }

    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) { resident(i).restart(); });
    }

    bool input(std::size_t i) {
        bool accepted = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { accepted = n.input("environment", local); });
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

    std::uint32_t received(std::size_t at, std::size_t player) {
        const auto* replica = node(at).owner(owner(player));
        require(replica != nullptr, "the owner history is loaded");
        return replica->progress().received[1];
    }

    /// Root has archived and committed every event, and the player device agrees with it.
    void converge(std::size_t player, std::uint32_t events) {
        pass(40'000ms);
        const auto* root = node(Root).owner(owner(player));
        const auto* local = node(player).owner(owner(player));
        require(root && local && root->view() == local->view(), "the player device and root agree");
        require(root->progress().received[1] == events && root->progress().committed == events,
                "the root commits every event the player device made");
    }

    void healthy() {
        for (std::size_t i = 0; i < Count; ++i)
            require(resident(i).failure.empty() && node(i).problem().empty(), "no resident reports a failure");
    }

  private:
    static inline unsigned m_next_field = 0;
    std::filesystem::path m_directory;
    schwi::Simulation m_sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                       .reachability_threshold = -36.0,
                                       .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> m_nodes;
    std::uint64_t m_setup = 0;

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
    field.start();
    field.pass(5000ms);
    require(field.input(North) && field.input(Root), "play is accepted while running");

    const auto run = field.state(North).run;
    const auto before = field.clock(Root);
    field.restart(Root);
    require(!field.synchronized(Root), "a restart loses the clock");
    require(!field.node(Root).device().active() && !field.input(Root), "no root input before the pause");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        require(n.submit(owner(Root), {1}, local) == bayou::Result::Waiting, "nor a root submission");
    });
    require(field.node(Root).render(0)->starts_with("paused "), "the device adapter shows the root as paused");

    field.pass(2500ms);
    require(field.synchronized(Root) && field.distance(Root, North) <= 250, "the root resumes the clock it defined");
    require(field.clock(Root) < before + 10'000, "a neighbour answered, so the clock did not skip ahead");
    const auto& timeline = field.state(North).timeline;
    require(!timeline.running() && field.state(North).run == run, "the root restart pauses the same run");
    require(timeline._boundaries.back() + 250 >= before && timeline._boundaries.back() <= before + 250,
            "the pause is dated to the root's boot");
    require(!field.input(North) && !field.input(Root), "the pause gates local input");
    require(field.node(North).render(0)->starts_with("paused "), "the device adapter shows the pause");

    field.start();
    require(field.input(North) && field.input(Root), "play goes on after an explicit start");
    field.converge(North, 2);
    field.healthy();
}

/// Without neighbours, a restarted root skips a week past the latest known time.
void lonely_root_defines_a_new_clock() {
    Field field;
    field.load();
    field.start();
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
    require(field.clock(Root) >= field.clock(North) + lost_clock_ms - save_period_ms - 15'000 &&
                field.clock(Root) <= field.clock(North) + lost_clock_ms,
            "the lost clock skips a week past the latest known time");
    require(field.state(North).timeline.running() && field.input(North) && field.input(North),
            "residents that have not heard of the restart play on");

    field.connect(Root);
    field.pass(5000ms);
    const auto& timeline = field.state(North).timeline;
    require(!timeline.running(), "the restart pauses the game everywhere");
    require(timeline._boundaries.back() + save_period_ms >= before &&
                timeline._boundaries.back() <= before + save_period_ms,
            "the pause is dated ten seconds after the last saved time");
    require(field.distance(Root, North) <= 250, "the field follows the root's new clock");
    require(!field.input(North), "the pause gates local input");

    field.start();
    require(field.input(North), "play goes on after an explicit start");
    field.converge(North, 4);
    field.healthy();
}

/// A device that misses commands rejoins the same run in the same phase, also after its own restart.
void disconnected_device_rejoins() {
    Field field;
    field.load();
    field.start();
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
    require(field.state(South) == missed, "a restarted device keeps its run and phase");
    require(!field.synchronized(South) && field.clock(South) <= root_clock + 200,
            "a device without a clock is never ahead");
    require(field.input(South), "it plays before it knows the time");

    field.connect(South);
    field.pass(3000ms);
    require(field.state(South) == field.state(Root), "it learns the pause from its neighbours");
    require(field.synchronized(South) && field.distance(South, Root) <= 250, "and the time");
    require(!field.input(South) && field.node(South).render(0)->starts_with("paused "), "the pause now applies");
    field.converge(South, 3);
    field.healthy();
}

/// Restarts of player devices, of the root and of everything never change the run or lose events.
void repeated_restarts() {
    Field field;
    field.load();
    field.start();
    require(field.input(North) && field.input(South), "play is accepted while running");
    field.converge(North, 1);

    const auto run = field.state(Root).run;
    std::uint32_t events = 1;
    for (unsigned round = 0; round < 3; ++round) {
        field.restart(North);
        field.restart(South);
        field.pass(3000ms);
        require(field.state(North) == field.state(Root) && field.state(North).timeline.running(),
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
    const auto view = field.node(Root).owner(owner(North))->view();
    const auto boundaries = field.state(Root).timeline._boundaries.size();
    const auto before = field.clock(Root);
    for (std::size_t i = 0; i < Count; ++i)
        field.restart(i);

    field.pass(4000ms);
    for (std::size_t i = 0; i < Count; ++i)
        require(field.state(i).run == run && field.state(i) == field.state(Root), "everything restarted, same run");

    require(!field.state(Root).timeline.running() && field.state(Root).timeline._boundaries.size() == boundaries + 1,
            "restarting everything pauses the game once");
    require(field.clock(Root) >= before + lost_clock_ms - save_period_ms, "nobody knew the time");
    require(field.node(North).owner(owner(North))->view() == view &&
                field.node(Root).owner(owner(North))->view() == view,
            "restarting everything loses no event");
    field.start();
    require(field.input(North), "play goes on");
    field.converge(North, events + 1);
    field.healthy();
}

/// Every lost clock skips a week. Once the run's u32 milliseconds are spent, events fail explicitly.
void session_clock_exhaustion() {
    Field field;
    field.load();
    field.start();
    require(field.input(North), "play is accepted while running");
    field.converge(North, 1);

    std::uint32_t events = 1;
    unsigned restarts = 0;
    while (field.clock(Root) + lost_clock_ms <= UINT32_MAX) {
        for (std::size_t i = 0; i < Count; ++i)
            field.restart(i);

        field.pass(3000ms);
        field.start();
        require(field.input(North), "play goes on after every restart");
        ++events;
        ++restarts;
        field.converge(North, events);
        field.healthy();
    }

    require(restarts >= 6 && restarts <= 7, "about seven lost clocks fit into one run");
    for (std::size_t i = 0; i < Count; ++i)
        field.restart(i);

    field.pass(3000ms);
    field.start();
    require(field.clock(Root) > UINT32_MAX, "the session clock has passed u32");
    // A hard error (tet/docs/runtime.md#hardware): the input is refused, the run stops, and each render tick indicates
    // the error instead of rendering.
    require(!field.input(North), "an input is refused");
    require(field.node(North).error() == tet::Error::Clock &&
                field.node(North).problem() == "session clock exhausted u32",
            "the device stops on the exhausted clock");
    field.act(North, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
    require(field.node(North).hardware()._error == tet::Error::Clock, "and indicates it each render tick");
    field.pass(5000ms);
    require(field.node(Root).error() == tet::Error::Clock, "the root stops on the exhausted clock too");
    require(!field.input(North) && field.node(North).owner(owner(North)) == nullptr,
            "no event is stamped with a wrapped time: the run is unloaded until a new one");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: node_clock_schwi_tests <runtime package directory>");
    package_bytes = tet::test::read_package(argv[1], "combat");
    require(!package_bytes.empty(), "the combat package is built");
    archive_root = std::filesystem::temp_directory_path() / ("tet-node-clock-" + std::to_string(::getpid()));

    restarted_root_resumes_its_clock();
    lonely_root_defines_a_new_clock();
    disconnected_device_rejoins();
    repeated_restarts();
    session_clock_exhaustion();
    std::filesystem::remove_all(archive_root);
    std::cout << "Node clock recovery tests passed\n";
}
