#include "bricks/tet/device.hpp"
#include "support/schwi_common.hpp"
#include "bricks/tet/package.hpp"
#include "radio-line/package.hpp"
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <random>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Device;
using bricks::tet::GameClock;
using bricks::tet::Register;
using bricks::tet::RegisterPacket;
using bricks::tet::Timeline;
using Policy = bricks::tet::Package::PausedEvents;

constexpr std::uint64_t first_session = 100, second_session = 200;
enum : std::size_t { Root, North, South, Sign, Count };

// The red team's gauge shows 1 bar from 1 turn, 2 bars from 5 turns and 3 bars from 10 turns.
const std::string no_bars = R"({"bars":0})", one_bar = R"({"bars":1})", two_bars = R"({"bars":2})";

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Board {
    std::size_t index;
    Policy policy;
    bool is_root;
    std::chrono::milliseconds booted{0}; ///< Simulation time of the last boot.
    std::uint64_t skew;                  ///< Local clock at the first boot.
    std::mt19937_64 random{index};
    esp_partition_t control_flash{8 * 4096};
    esp_partition_t journal_flash;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Device> device;
    std::chrono::milliseconds now{0};

    Board(std::size_t i, Policy p)
        : index(i), policy(p), is_root(i == Root), skew(1000 + 777'777 * i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    std::optional<Device::Loadout> loadout(std::uint64_t session) const {
        if (index == Root || (session != first_session && session != second_session))
            return std::nullopt;

        static const auto package = bricks::tet::decode_package(radio_line_package::package);
        const auto& bundle =
            index == Sign ? package.bundle("antenna", "example-sign") : package.bundle("generator", "example-crank");
        return Device::Loadout{.definition = radio_line_package::id,
                               .class_name = bundle.class_name,
                               .choices = R"({"team":"red"})",
                               .code = bundle.code,
                               .paused_events = policy};
    }

    void boot() {
        device.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = Device::push_ttl});
        router->register_callback([this](Packet packet) { device->receive(packet.payload, local()); });
        device = std::make_unique<Device>(
            &control_flash, &journal_flash, index + 1, Router::max_payload_size, is_root, [this] { return random(); },
            [this](std::uint64_t session) { return loadout(session); });
        device->send = [this](const std::vector<std::uint8_t>& bytes) {
            require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
            router->send(packet(bytes));
        };
        device->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
    }

    /// A restart loses the local clock.
    void restart() {
        booted = now;
        skew = 0;
        boot();
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct Node {
    std::unique_ptr<Board> board;
};

struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<Node>> nodes;
    std::chrono::milliseconds now{0};

    explicit Field(Policy policy = Policy::Discard) {
        const auto type = sim.add_device_class(
            [policy, index = std::size_t{0}]() mutable {
                return Node{.board = std::make_unique<Board>(index++, policy)};
            },
            schwi::on<Act>([](schwi::Context& ctx, Node& node, const Act& act) {
                bind(ctx, *node.board);
                act.run(node.board->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, Node& node, const schwi::PacketReceived& event) {
                bind(ctx, *node.board);
                node.board->transport.handle_radio_receive(event.payload);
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

    Device& device(std::size_t i) {
        return *board(i).device;
    }

    /// Devices stand in a line and hear only their direct neighbours.
    void connect(std::size_t i) {
        sim.set_position(nodes[i], {.x = 5.0 * i, .y = 0.0});
    }

    void isolate(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0 * (i + 1), .y = 0.0});
    }

    void act(std::size_t i, std::function<void(Device&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(device(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) { device(i).poll(local); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    void load(std::uint64_t session = first_session, std::uint64_t run = 1) {
        act(Root, [=](Device& d, std::uint64_t local) { d.load_session(session, run, local); });
        pass(1000ms);
    }

    void start() {
        act(Root, [](Device& d, std::uint64_t local) { d.start(local); });
        pass(600ms);
    }

    void pause() {
        act(Root, [](Device& d, std::uint64_t local) { d.pause(local); });
        pass(600ms);
    }

    void crank(std::size_t i, int turns, bool accepted = true) {
        for (int turn = 0; turn < turns; ++turn)
            act(i, [accepted](Device& d, std::uint64_t local) {
                require(d.input("crankTurned", local) == accepted, "input must be accepted exactly while running");
            });
    }

    void restart(std::size_t i) {
        act(i, [this, i](Device&, std::uint64_t) { board(i).restart(); });
    }

    std::string shows(std::size_t i) {
        return device(i).render().value_or("nothing");
    }

    void both_show(const std::string& bars, const char* message) {
        require(shows(North) == bars && shows(South) == bars, message);
    }

    double clock(std::size_t i) {
        auto& b = board(i);
        b.now = now;
        return static_cast<double>(b.device->clock().now(b.local()));
    }
};

void session_loads_paused_and_starts_on_command() {
    Field field;
    require(field.shows(North) == "nothing", "nothing runs before a session is loaded");

    field.load();
    require(field.shows(North) == no_bars && field.shows(Sign) == R"({"text":"PAUSED"})", "a session loads paused");
    field.crank(North, 1, false);
    require(field.device(North).journal().size() == 0, "inputs before the start leave no trace");

    field.start();
    require(field.shows(Sign) == R"({"text":"RAISE MASTS"})", "start reaches every device");
    field.crank(North, 5);
    field.pass(400ms);
    field.both_show(two_bars, "play is replicated");

    field.pause();
    field.crank(North, 1, false);
    require(field.shows(Sign) == R"({"text":"PAUSED"})", "the adapter sees the pause");
    require(field.device(Root).runner() == nullptr, "an unassigned device runs nothing but relays");
}

void unheard_pause(Policy policy) {
    Field field(policy);
    const bool keeps = policy == Policy::Keep;
    field.load();
    field.start();

    field.isolate(South);
    field.crank(South, 4);
    field.pause();
    field.crank(South, 3);
    require(field.shows(South) == two_bars, "a device that has not heard of the pause plays on");

    field.connect(South);
    field.pass(1500ms);
    field.both_show(keeps ? two_bars : one_bar, "events during the pause count only in a game that keeps them");
    require(field.device(North).journal().size() == 7, "discarded events are still stored and replicated");

    // Exactly 4 turns count if discarding, so the fifth one fills the second bar.
    field.start();
    field.crank(South, 1);
    field.pass(600ms);
    field.both_show(two_bars, "play goes on from the remaining total");

    if (!keeps) {
        field.crank(South, 4);
        field.pass(600ms);
        field.both_show(two_bars, "nine counted turns do not fill the tank");
        field.crank(South, 1);
        field.pass(600ms);
        field.both_show(R"({"bars":3})", "the tenth counted turn does");
    }
}

void unheard_pause_and_start(Policy policy) {
    Field field(policy);
    field.load();
    field.start();

    field.isolate(South);
    field.crank(South, 2);
    field.pause();
    field.crank(South, 3);
    field.start();
    field.crank(South, 2);

    field.connect(South);
    field.pass(1500ms);
    field.both_show(policy == Policy::Keep ? two_bars : one_bar, "only the missed window may be discarded");

    field.crank(North, 1);
    field.pass(600ms);
    field.both_show(two_bars, "both sides of the missed window count");
}

void restarts_keep_the_run_and_what_counts() {
    Field field;
    field.load();
    field.start();
    field.isolate(South);
    field.crank(South, 4);
    field.pause();
    field.crank(South, 3);
    field.connect(South);
    field.pass(1500ms);

    const auto state = field.device(South).state();
    const auto records = field.device(South).journal().records();

    for (std::size_t i = 0; i < Count; ++i)
        field.restart(i);

    require(field.device(South).state() == state, "a restarted device rejoins the same run in the same phase");
    require(field.device(South).journal().records() == records, "a restart loses no event");
    field.both_show(one_bar, "a restart must not bring discarded events back");
    field.crank(South, 1, false);

    field.act(Root, [](Device& d, std::uint64_t local) { d.load_session(first_session, 999, local); });
    field.pass(600ms);
    require(field.device(South).state().run == 1, "loading the loaded session keeps its run");
    require(field.device(South).journal().records() == records, "loading the loaded session loses nothing");

    field.start();
    field.crank(South, 1);
    field.pass(600ms);
    field.both_show(two_bars, "play continues after everything restarted");
}

void checkpoints_do_not_bring_discarded_events_back() {
    Field field;
    field.load();
    field.start();
    field.isolate(South);
    field.crank(South, 4);
    field.pause();
    field.crank(South, 3);

    // This checkpoint covers events of a pause the device has not heard of.
    field.act(South, [](Device& d, std::uint64_t) { d.runner()->checkpoint(); });
    field.connect(South);
    field.pass(1500ms);
    require(field.shows(South) == one_bar, "a checkpoint does not protect discarded events");
    field.restart(South);
    require(field.shows(South) == one_bar && !field.device(South).runner()->_recovered_checkpoint,
            "recovery must skip a checkpoint that a pause made invalid");

    field.start();
    field.act(South, [](Device& d, std::uint64_t) { d.runner()->checkpoint(); });
    field.restart(South);
    require(field.shows(South) == one_bar && field.device(South).runner()->_recovered_checkpoint,
            "recovery must use a checkpoint that is still valid");
}

void loading_another_session_discards_the_old_one() {
    Field field;
    field.load();
    field.start();
    field.crank(North, 5);
    field.pass(400ms);
    const auto old = field.device(North).journal().at(0);

    // South's flash fails during the switch, after the new session was stored.
    field.board(South).journal_flash.readonly = true;
    bool failed = false;

    try {
        field.load(second_session, 2);
    } catch (const std::runtime_error&) {
        failed = true;
    }

    require(failed && field.device(South).state().session == second_session, "the switch must be interrupted");
    field.board(South).journal_flash.readonly = false;
    field.now += 1000ms;
    field.restart(South);
    field.pass(1000ms);

    field.both_show(no_bars, "a new session starts from nothing");
    require(field.device(South).journal().size() == 0, "an interrupted switch is finished at boot");

    field.start();
    field.act(North, [&](Device& d, std::uint64_t local) {
        require(d.receive(old, local) == bricks::tet::Runner::Receive::Rejected, "events of another run are ignored");
    });
    field.crank(North, 1);
    field.pass(400ms);
    field.both_show(one_bar, "the new session is playable");

    // Back to the first session, as a new run: nothing is left of the old one.
    field.load(first_session, 3);
    field.both_show(no_bars, "devices no longer hold the first session's events");
}

void a_command_tells_the_time() {
    Field field;
    field.load();

    for (std::size_t i = 0; i < Count; ++i)
        require(field.device(i).clock()._synchronized && std::abs(field.clock(i) - field.clock(Root)) <= 100,
                "the time comes with the register");

    // With the push itself, without any gossip.
    field.act(Root, [](Device& d, std::uint64_t local) { d.load_session(second_session, 2, local); });
    field.restart(North);
    field.act(Root, [](Device& d, std::uint64_t local) { d.load_session(first_session, 3, local); });
    field.now += 10ms;
    field.sim.run_until(schwi::Simulation::TimePoint{field.now});
    require(field.device(North).clock()._synchronized, "one push is enough");
    field.pass(1000ms);

    // A command also corrects a clock that drifted.
    field.board(North).skew += 600;
    require(std::abs(field.clock(North) - field.clock(Root)) >= 500, "the clock drifted");
    field.start();
    require(std::abs(field.clock(North) - field.clock(Root)) <= 100, "a command corrects the clock");

    // A register without a time can still prove the clock wrong.
    field.isolate(Sign);
    auto ahead = field.device(Sign).state();
    ++ahead.seq;
    ahead.timeline.toggle(static_cast<std::uint64_t>(field.clock(Sign)) + 60'000);
    field.act(Sign, [&](Device& d, std::uint64_t local) { d.receive(encode(RegisterPacket{.state = ahead}), local); });
    require(!field.device(Sign).clock()._synchronized, "a clock behind a known pause is given up");

    field.restart(North);
    require(!field.device(North).clock()._synchronized, "a restart loses the clock");
    field.pass(1000ms);
    require(std::abs(field.clock(North) - field.clock(Root)) <= 200, "and a neighbour answers its hello with the time");
}

void a_missed_push_is_asked_for() {
    Field field;
    field.load();
    field.isolate(Sign);
    field.start();
    field.pass(5000ms);
    field.connect(Sign);
    field.pass(6000ms);
    require(field.device(Sign).state().timeline.running() && std::abs(field.clock(Sign) - field.clock(Root)) <= 200,
            "a device that missed the start gets the register and the time from its neighbours");
}

void restarting_the_root_pauses_the_game(Policy policy) {
    Field field(policy);
    const bool keeps = policy == Policy::Keep;
    field.load();
    field.start();
    field.pass(5000ms);
    field.isolate(South);
    field.crank(South, 4);

    const auto before = field.clock(Root);
    field.restart(Root);
    field.pass(600ms);
    require(!field.device(North).state().timeline.running(), "the game is paused once the root is back");
    require(field.device(North).state().run == 1, "a root restart keeps the run");
    require(std::abs(static_cast<double>(field.device(North).state().timeline._boundaries.back()) - before) <= 250,
            "the pause takes effect when the root booted");
    field.crank(North, 1, false);

    field.crank(South, 3);
    field.connect(South);
    field.pass(1500ms);
    field.both_show(keeps ? two_bars : one_bar, "a pause by restart is a pause like any other");
    require(std::abs(field.clock(Root) - field.clock(North)) <= 250, "the root takes its clock back");

    field.start();
    field.crank(South, 1);
    field.pass(600ms);
    field.both_show(two_bars, "the game goes on after an explicit start");
}

void restarting_everything(bool paused_before) {
    Field field;
    field.load();
    field.start();
    field.pass(5000ms);
    field.isolate(South);
    field.crank(South, 4);

    if (paused_before) {
        field.pause();
        field.crank(South, 3);
    }

    field.connect(South);
    field.pass(1500ms);
    field.both_show(one_bar, "four turns count before the restart");

    for (std::size_t i = 0; i < Count; ++i)
        field.restart(i);

    field.pass(4000ms);
    require(!field.device(South).state().timeline.running(), "the game is paused after everything restarted");
    field.both_show(one_bar, "restarting everything changes nothing");
    field.start();
    field.both_show(one_bar, "a start on a lost clock must not bring discarded events back");
    field.crank(South, 1);
    field.pass(600ms);
    field.both_show(two_bars, "play goes on from what counted before");
}

void command_right_after_a_root_restart() {
    Field field;
    field.load();
    field.start();
    field.pass(5000ms);
    field.restart(Root);
    field.start();
    require(field.device(North).state().timeline._boundaries.size() == 3 &&
                field.device(North).state().timeline.running(),
            "a start right after the restart follows the pause it caused");
}

void restarted_root_keeps_asking_before_it_defines_the_clock() {
    Field field;
    field.load();
    field.pass(5000ms);
    field.isolate(Root);
    field.restart(Root);
    field.pass(1000ms);
    field.connect(Root);
    field.pass(600ms);
    require(std::abs(field.clock(Root) - field.clock(North)) <= 250, "a lost first request must not leave it behind");
}

void event_after_a_start_is_not_before_it() {
    Field field;
    field.load();
    field.pass(5000ms);
    field.isolate(South);

    // The start is stamped by a clock running slightly ahead of this device's.
    auto state = field.device(South).state();
    ++state.seq;
    state.timeline._boundaries = {static_cast<std::uint64_t>(field.clock(South)) + 50};
    field.act(South, [&](Device& d, std::uint64_t local) { d.receive(encode(RegisterPacket{.state = state}), local); });
    field.crank(South, 1);
    require(field.shows(South) == one_bar, "an event made after hearing the start must count");
}

void lonely_restarted_root_replaces_the_clock(Policy policy) {
    Field field(policy);
    field.load();
    field.start();
    field.pass(35000ms);

    // The root was alive at this time, so this turn counts under either policy.
    field.crank(North, 1);
    field.isolate(Root);
    field.restart(Root);
    field.pass(15000ms);
    field.crank(North, 4);
    require(field.clock(Root) > field.clock(North), "a lost clock skips ahead");

    field.connect(Root);
    field.pass(5000ms);
    field.both_show(policy == Policy::Keep ? two_bars : one_bar, "the pause is dated to when the root was last alive");
    field.crank(North, 1, false);

    field.start();
    require(std::abs(field.clock(Root) - field.clock(North)) <= 200, "the field follows the root's new clock");
    field.crank(North, 4);
    field.pass(600ms);
    field.both_show(two_bars, "play goes on after an explicit start");
}

void saving_the_clock_keeps_the_register() {
    Field field;
    field.load();
    field.start();

    // Far more saves than the log holds.
    for (int i = 0; i < 2000; ++i) {
        field.now += 10'000ms;
        field.act(Root, [](Device& d, std::uint64_t local) { d.poll(local); });
    }

    const auto state = field.device(Root).state();
    field.restart(Root);
    require(field.device(Root).state() == state, "the register must survive thousands of clock saves");
}

void events_without_a_known_time_are_kept() {
    Field field;
    field.load();
    field.start();
    field.isolate(South);
    field.restart(South);
    field.crank(South, 5);
    field.connect(South);
    field.pass(1500ms);
    field.both_show(two_bars, "a restarted device can play before it knows the time");
}

void register_survives_a_wrapping_log() {
    Field field;

    for (std::uint64_t run = 1; run <= 1500; ++run)
        field.act(Root, [run](Device& d, std::uint64_t local) { d.load_session(run, run, local); });

    const auto state = field.device(Root).state();
    require(state.run == 1500, "every command must be stored");
    field.restart(Root);
    require(field.device(Root).state() == state, "the newest register must survive");
}

void a_clock_from_before_a_lost_one_is_given_up() {
    Field field;
    field.load();
    field.start();
    field.pass(3000ms);

    // The root loses its clock, and Sign misses the pause, the next start and its push.
    field.isolate(Sign);
    field.isolate(Root);
    field.restart(Root);
    field.pass(5000ms);
    field.connect(Root);
    field.pass(5000ms);
    field.start();
    require(field.clock(North) > field.clock(Sign) + 1'000'000, "the field follows the new clock");
    field.connect(Sign);
    field.pass(8000ms);
    require(std::abs(field.clock(Sign) - field.clock(Root)) <= 200,
            "a device that missed it all asks for the new clock");
}

void only_the_root_commands() {
    Field field;
    bool refused = false;

    field.act(North, [&](Device& d, std::uint64_t local) {
        try {
            d.load_session(first_session, 1, local);
        } catch (const std::runtime_error&) {
            refused = true;
        }
    });
    require(refused && field.device(North).state().seq == 0, "only the root may issue commands");

    field.load();
    field.start();
    const auto state = field.device(North).state();
    auto stale = state;
    --stale.seq;
    stale.session = 7;

    field.act(North, [&](Device& d, std::uint64_t local) { d.receive(encode(RegisterPacket{.state = stale}), local); });

    auto unordered = state;
    ++unordered.seq;
    unordered.timeline._boundaries = {5, 5};

    for (auto bytes : {encode(RegisterPacket{.state = unordered}), encode(state), std::vector<std::uint8_t>{'R', 2}})
        field.act(North, [&](Device& d, std::uint64_t local) {
            require(d.receive(bytes, local) == bricks::tet::Runner::Receive::Rejected,
                    "malformed packets are rejected");
        });

    require(field.device(North).state() == state, "bad registers must not change the run");
}

bool refuses(Field& field, std::size_t i, std::function<void(Device&, std::uint64_t)> action) {
    bool refused = false;

    field.act(i, [&](Device& d, std::uint64_t local) {
        try {
            action(d, local);
        } catch (const std::runtime_error&) {
            refused = true;
        }
    });

    return refused;
}

void sessions_are_bound_to_their_root() {
    Field field;
    field.load();
    field.start();
    field.pass(3000ms);
    const auto state = field.device(North).state();
    require(state.root == Root + 1, "a session belongs to the root that loaded it");

    // South becomes a second root, which knows of the session but does not own it.
    field.board(South).is_root = true;
    field.restart(South);
    field.pass(5000ms);
    require(field.device(North).state() == state, "restarting another root must not pause the session");
    require(std::abs(field.clock(South) - field.clock(Root)) <= 200, "another root follows the session's clock");
    field.crank(South, 1);
    require(refuses(field, South, [](Device& d, std::uint64_t local) { d.pause(local); }) &&
                refuses(field, South, [](Device& d, std::uint64_t local) { d.start(local); }) &&
                refuses(field, South, [](Device& d, std::uint64_t local) { d.load_session(first_session, 9, local); }),
            "another root must not command the session");

    // Same session and run, same session only, same run only.
    for (const int variant : {0, 1, 2}) {
        auto forged = state;
        forged.seq += 5;
        forged.root = 99;
        forged.run = variant == 1 ? 77 : state.run;
        forged.session = variant == 2 ? 78 : state.session;
        field.act(North, [&](Device& d, std::uint64_t local) {
            require(d.receive(encode(RegisterPacket{.state = forged}), local) == bricks::tet::Runner::Receive::Rejected,
                    "devices must not let another root take the session over");
        });
    }

    require(field.device(North).state() == state, "the session is unaffected");

    // It may load a session of its own, and then the first root has no say in that one.
    field.act(South, [](Device& d, std::uint64_t local) { d.load_session(second_session, 2, local); });
    field.pass(1000ms);
    require(field.device(North).state().session == second_session && field.device(North).state().root == South + 1,
            "another root can load its own session");
    require(refuses(field, Root, [](Device& d, std::uint64_t local) { d.start(local); }),
            "the first root must not command it");

    field.act(South, [](Device& d, std::uint64_t local) { d.start(local); });
    field.pass(3000ms);
    require(std::abs(field.clock(Root) - field.clock(South)) <= 200, "the first root follows the new clock");
    field.crank(North, 5);
    field.pass(600ms);
    field.both_show(two_bars, "the second root's session is playable");
}

void clocks() {
    GameClock clock;
    require(clock.stamp(50) == 0, "unknown at first");
    clock.set(0, 50);
    require(clock.stamp(50) == 0, "an unknown time changes nothing");
    clock.set(5000, 1000);
    require(clock.stamp(1500) == 5500, "follows the local clock");
    clock.define(90'000, 1500);
    require(clock.stamp(1500) == 5500, "a known clock is not redefined");
    clock.set(5200, 1500);
    require(clock.stamp(1500) == 5200, "and can be corrected");
    clock.passed(6000, 1500);
    require(clock.stamp(1500) == 5200, "less than a second is drift");
    clock.passed(60'000, 1500);
    require(clock.stamp(1500) == 0, "a clock proven wrong is given up");
    clock.set(50'000, 1500);
    require(clock.stamp(1500) == 0, "and not replaced by one known to be behind");
    clock.set(59'500, 1500);
    require(clock.stamp(1500) == 59'500, "but by a plausible one");

    GameClock root;
    root.define(700'000, 10);
    require(root.stamp(20) == 700'010, "the root defines it, after a known time");
}

void timelines() {
    Timeline timeline;
    require(!timeline.running() && !timeline.running_at(5) && timeline.running_at(0), "a run loads paused");
    timeline.toggle(10);
    timeline.toggle(20);
    timeline.toggle(15);
    require(timeline._boundaries == std::vector<std::uint64_t>{10, 20, 21}, "boundaries ascend");
    require(!timeline.running_at(9) && timeline.running_at(10) && timeline.running_at(19) && !timeline.running_at(20) &&
                timeline.running_at(21),
            "boundaries belong to the phase they begin");

    Register state{.seq = 3, .session = 4, .run = 5, .root = 6, .timeline = {}};

    for (std::size_t i = 0; i < Timeline::max_boundaries; ++i)
        state.timeline.toggle(1000 * (i + 1));

    const auto bytes = encode(state);
    require(bricks::tet::decode_register(bytes) == state && bytes.size() <= Router::max_payload_size,
            "the longest register round-trips in one packet");

    for (std::size_t size = 0; size < bytes.size(); ++size) {
        bool rejected = false;

        try {
            bricks::tet::decode_register(std::span(bytes).first(size));
        } catch (const std::runtime_error&) {
            rejected = true;
        }

        require(rejected, "every truncation is rejected");
    }
}

} // namespace

int main() {
    timelines();
    clocks();
    only_the_root_commands();
    sessions_are_bound_to_their_root();
    session_loads_paused_and_starts_on_command();
    unheard_pause(Policy::Keep);
    unheard_pause(Policy::Discard);
    unheard_pause_and_start(Policy::Keep);
    unheard_pause_and_start(Policy::Discard);
    restarts_keep_the_run_and_what_counts();
    checkpoints_do_not_bring_discarded_events_back();
    loading_another_session_discards_the_old_one();
    a_command_tells_the_time();
    a_missed_push_is_asked_for();
    a_clock_from_before_a_lost_one_is_given_up();
    restarting_the_root_pauses_the_game(Policy::Keep);
    restarting_the_root_pauses_the_game(Policy::Discard);
    restarting_everything(true);
    restarting_everything(false);
    command_right_after_a_root_restart();
    restarted_root_keeps_asking_before_it_defines_the_clock();
    event_after_a_start_is_not_before_it();
    lonely_restarted_root_replaces_the_clock(Policy::Keep);
    lonely_restarted_root_replaces_the_clock(Policy::Discard);
    saving_the_clock_keeps_the_register();
    events_without_a_known_time_are_kept();
    register_survives_a_wrapping_log();
    std::cout << "Run control tests passed\n";
}
