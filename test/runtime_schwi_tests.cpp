#include "bricks/tet/gossip.hpp"
#include "bricks/tet/runner.hpp"
#include "support/schwi_common.hpp"
#include "bricks/tet/package.hpp"
#include "beacon/package.hpp"
#include "button-door/package.hpp"
#include "expedition/package.hpp"
#include "radio-line/package.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <random>

namespace {
using namespace bricks::tet::test;
using bricks::chronicler::Chronicler;
using bricks::tet::Journal;
using bricks::tet::Runner;

struct Input {
    std::string name;
};
struct Poll {};
struct Inject {
    std::vector<std::uint8_t> bytes;
};

/// What a setup entry will hold: the class and choices for one device.
struct Assignment {
    std::string class_name;
    std::string hardware;
    std::string choices;
    std::uint64_t writer; ///< The device MAC.
};

constexpr std::uint64_t mac(std::uint8_t index) {
    return 0x02'00'00'00'00'00ULL | index;
}

/// A game version and its assignments, as a setup will hold them.
struct Setup {
    std::uint64_t game;
    bricks::tet::Package package;
    std::vector<Assignment> entries;
};

Setup beacon() {
    return {
        .game = beacon_package::id,
        .package = bricks::tet::decode_package(beacon_package::package),
        .entries = {{.class_name = "beacon", .hardware = "example-button-lamp", .choices = "{}", .writer = mac(1)},
                    {.class_name = "beacon", .hardware = "example-button-lamp", .choices = "{}", .writer = mac(2)},
                    {.class_name = "beacon", .hardware = "example-button-lamp", .choices = "{}", .writer = mac(3)}}};
}

Setup button_door() {
    return {.game = button_door_package::id,
            .package = bricks::tet::decode_package(button_door_package::package),
            .entries = {{.class_name = "station",
                         .hardware = "example-button",
                         .choices = R"({"button":"north"})",
                         .writer = mac(1)},
                        {.class_name = "station",
                         .hardware = "example-button",
                         .choices = R"({"button":"south"})",
                         .writer = mac(2)},
                        {.class_name = "station",
                         .hardware = "example-button",
                         .choices = R"({"button":"west"})",
                         .writer = mac(3)},
                        {.class_name = "door", .hardware = "example-lock", .choices = "{}", .writer = mac(4)}}};
}

Setup expedition() {
    return {.game = expedition_package::id,
            .package = bricks::tet::decode_package(expedition_package::package),
            .entries = {
                {.class_name = "alarm-station", .hardware = "example-button", .choices = "{}", .writer = mac(1)},
                {.class_name = "checkpoint-station", .hardware = "example-button", .choices = "{}", .writer = mac(2)},
                {.class_name = "collector", .hardware = "example-button", .choices = "{}", .writer = mac(3)},
                {.class_name = "collector", .hardware = "example-button", .choices = "{}", .writer = mac(4)},
                {.class_name = "board", .hardware = "example-board", .choices = "{}", .writer = mac(5)}}};
}

Setup radio_line() {
    return {
        .game = radio_line_package::id,
        .package = bricks::tet::decode_package(radio_line_package::package),
        .entries = {
            {.class_name = "control", .hardware = "example-button", .choices = "{}", .writer = mac(1)},
            {.class_name = "mast",
             .hardware = "example-button-lamp",
             .choices = R"({"team":"red","site":"creek"})",
             .writer = mac(2)},
            {.class_name = "mast",
             .hardware = "example-button",
             .choices = R"({"team":"red","site":"meadow"})",
             .writer = mac(3)},
            {.class_name = "mast",
             .hardware = "example-button-lamp",
             .choices = R"({"team":"red","site":"ridge"})",
             .writer = mac(4)},
            {.class_name = "generator", .hardware = "example-crank", .choices = R"({"team":"red"})", .writer = mac(5)},
            {.class_name = "generator", .hardware = "example-crank", .choices = R"({"team":"red"})", .writer = mac(6)},
            {.class_name = "antenna", .hardware = "example-sign", .choices = R"({"team":"red"})", .writer = mac(7)},
            {.class_name = "antenna", .hardware = "example-lamp", .choices = R"({"team":"red"})", .writer = mac(8)},
            {.class_name = "cache", .hardware = "example-lock", .choices = "{}", .writer = mac(9)},
            {.class_name = "antenna", .hardware = "example-sign", .choices = R"({"team":"blue"})", .writer = mac(10)},
            {.class_name = "mast",
             .hardware = "example-button-lamp",
             .choices = R"({"team":"blue","site":"creek"})",
             .writer = mac(11)},
            {.class_name = "mast",
             .hardware = "example-button-lamp",
             .choices = R"({"team":"blue","site":"meadow"})",
             .writer = mac(12)},
            {.class_name = "mast",
             .hardware = "example-button-lamp",
             .choices = R"({"team":"blue","site":"ridge"})",
             .writer = mac(13)},
            {.class_name = "generator",
             .hardware = "example-crank",
             .choices = R"({"team":"blue"})",
             .writer = mac(14)}}};
}

std::unique_ptr<Runner> make_runner(Journal& journal, const Setup& setup, const Assignment& device) {
    const auto& bundle = setup.package.bundle(device.class_name, device.hardware);

    return std::make_unique<Runner>(journal, 71, setup.game, device.writer, bundle.code, device.choices,
                                    device.class_name, Router::max_payload_size, setup.package.paused_events);
}

// Simulator adapters supply only hardware input/output, radio and flash. The
// actual Engine, Runner, log format, commit/replay and gossip all run unchanged.
struct Device {
    const Setup& setup;
    Assignment assignment;
    esp_partition_t flash;
    SchwiTransport transport;
    Router router;
    std::unique_ptr<Chronicler> log;
    std::unique_ptr<Journal> journal;
    std::unique_ptr<Runner> runner;
    std::mt19937_64 random;
    bricks::tet::Gossip gossip{Router::max_payload_size, [this] { return random(); }};
    std::string output;
    std::uint64_t now = 0;
    bool disconnected = false;
    std::size_t sent = 0;
    std::size_t rejected = 0;

    Device(std::size_t index, const Setup& s, Assignment a)
        : setup(s), assignment(std::move(a)), transport(SchwiAddress{.value = static_cast<std::uint8_t>(index + 1)}),
          router(transport) {
        random.seed(index);
        boot();
        transport.register_callback([this](Packet packet) { router.handle_packet(packet); });
        gossip.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            router.send(
                {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes}, 0);
        };
        router.register_callback([this](Packet packet) {
            if (!packet.payload.empty() && bricks::tet::Gossip::handles(packet.payload[0])) {
                gossip.receive(packet.payload, now, view());
                return;
            }

            const auto result = runner->receive(packet.payload);

            if (result == bricks::tet::Runner::Receive::Rejected)
                ++rejected;
            else if (result == bricks::tet::Runner::Receive::Accepted)
                gossip.changed();

            output = runner->render();
        });
    }

    bricks::tet::Gossip::View view() const {
        return {.seq = 1,
                .run = 71,
                .has_clock = true,
                .seen = &runner->_seen,
                .find = [this](const bricks::tet::Envelope::Id& id) { return runner->find(id); }};
    }

    void boot() {
        runner.reset();
        journal.reset();
        log.reset();
        log = std::make_unique<Chronicler>(Chronicler::load_or_create(&flash, 1, false));
        journal = std::make_unique<Journal>(*log, &flash);
        runner = make_runner(*journal, setup, assignment);
        runner->send = [this](const std::vector<std::uint8_t>& bytes) {
            const auto records = journal->records();
            require(std::find(records.begin(), records.end(), bytes) != records.end(),
                    "a push must already be committed in Chronicler");
            ++sent;
            router.send(
                {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes});
        };
        output = runner->render();
    }
};

struct Node {
    std::unique_ptr<Device> device;
};
struct Game {
    Setup setup;
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<Node>> nodes;
    explicit Game(Setup s = button_door()) : setup(std::move(s)) {
        const auto role = sim.add_device_class(
            [this, index = std::size_t{0}]() mutable {
                const auto selected = index++;
                return Node{.device = std::make_unique<Device>(selected, setup, setup.entries[selected])};
            },
            schwi::on<Input>([](schwi::Context& ctx, Node& node, const Input& event) {
                auto& d = *node.device;
                d.transport.bind(ctx);
                d.runner->input(event.name);
                d.gossip.changed();
                d.output = d.runner->render();
            }),
            schwi::on<Poll>([](schwi::Context& ctx, Node& node, const Poll&) {
                auto& d = *node.device;
                d.transport.bind(ctx);
                d.now = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch()).count());
                d.gossip.poll(d.now, d.view());
                d.output = d.runner->render();
            }),
            schwi::on<Inject>([](schwi::Context& ctx, Node& node, const Inject& event) {
                node.device->transport.bind(ctx);
                node.device->router.send({.source = {},
                                          .target = SchwiTransport::broadcast_address(),
                                          .source_seq = 0,
                                          .payload = event.bytes});
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, Node& node, const schwi::PacketReceived& event) {
                if (node.device->disconnected)
                    return;

                node.device->transport.bind(ctx);
                node.device->transport.handle_radio_receive(event.payload);
            }));
        for (std::size_t i = 0; i < setup.entries.size(); ++i) {
            nodes.push_back(sim.add_device(role));
            sim.set_position(nodes.back(), {.x = 5.0 * i, .y = 0.0});
        }
    }

    Device& device(std::size_t i) {
        return *sim.state(nodes[i]).device;
    }

    void run(std::chrono::milliseconds until) {
        sim.run_until(schwi::Simulation::TimePoint{until});
    }

    void polls(std::chrono::milliseconds first, std::chrono::milliseconds last) {
        for (auto time = first; time <= last; time += 20ms)
            for (auto node : nodes)
                sim.at(time, node, Poll{});
    }

    void locked() {
        require(device(3).output == "{\"unlocked\":false}", "actual JS hardware renderer must keep door locked");
    }

    void unlocked() {
        require(device(3).output == "{\"unlocked\":true}", "actual JS hardware renderer must unlock door");
    }
};

void beacon_lights_every_device() {
    Game game(beacon());

    for (std::size_t i = 0; i < 3; ++i)
        require(game.device(i).output == R"({"lampOn":false})", "beacons must start dark");

    game.sim.at(1ms, game.nodes[0], Input{.name = "buttonPressed"});
    game.polls(20ms, 200ms);
    game.run(220ms);

    for (std::size_t i = 0; i < 3; ++i) {
        auto& device = game.device(i);
        require(device.output == R"({"lampOn":true})", "one press must light every beacon");

        device.boot();
        require(device.output == R"({"lampOn":true})", "a lit beacon must stay lit after reboot");
    }
}

void button_orders() {
    std::array<std::size_t, 3> order{0, 1, 2};
    do {
        Game game;
        game.locked();
        game.sim.at(1ms, game.nodes[order[0]], Input{.name = "buttonPressed"});
        game.sim.at(20ms, game.nodes[order[1]], Input{.name = "buttonPressed"});
        game.run(40ms);
        game.locked();
        game.sim.at(41ms, game.nodes[order[2]], Input{.name = "buttonPressed"});
        game.run(41ms);
        game.locked();
        game.run(60ms);
        game.unlocked();
        game.polls(61ms, 181ms);
        game.run(200ms);
        game.unlocked();
        for (std::size_t i = 0; i < 4; ++i)
            require(game.device(i).log->size() == 3, "gossip retries must not append duplicate records");
    } while (std::next_permutation(order.begin(), order.end()));
}

void partition_checkpoint_and_replay() {
    Game game;
    game.sim.set_position(game.nodes[2], {.x = 100.0, .y = 0.0});
    game.sim.set_position(game.nodes[3], {.x = 105.0, .y = 0.0});
    for (std::size_t i = 0; i < 3; ++i)
        game.sim.at(1ms, game.nodes[i], Input{.name = "buttonPressed"});

    game.polls(20ms, 80ms);
    game.run(100ms);
    game.locked();
    auto& door = game.device(3);
    require(door.log->size() == 1, "partitioned door must know only west's press");
    door.runner->checkpoint();
    door.boot();
    game.locked();
    require(door.runner->_recovered_checkpoint && door.runner->_recovery_batches == 0,
            "boot must restore committed checkpoint");
    game.sim.set_position(game.nodes[2], {.x = 10.0, .y = 0.0});
    game.sim.set_position(game.nodes[3], {.x = 15.0, .y = 0.0});
    game.polls(101ms, 4301ms);
    game.run(4320ms);
    game.unlocked();
    require(door.log->size() == 4, "checkpoint and three distinct modifications must be retained");
    door.boot();
    game.unlocked();
    require(door.runner->_recovered_checkpoint && door.runner->_recovery_batches == 2,
            "boot must replay only the suffix after checkpoint");
    game.polls(4321ms, 4421ms);
    game.run(4440ms);
    require(door.log->size() == 4, "recovery must retain duplicate suppression metadata");
    // A station's completed handler is not re-executed during boot.
    auto& station = game.device(0);
    const auto count = station.log->size();
    station.boot();
    require(station.log->size() == count, "replay cannot rerun input handlers");
}

void failed_commit_is_not_visible_or_pushed() {
    Game game;
    auto& north = game.device(0);
    north.flash.writes_until_failure = 2; // Header and payload written; CRC commit marker fails.
    game.sim.at(2ms, game.nodes[0], Input{.name = "buttonPressed"});
    bool failed = false;
    try {
        game.run(10ms);
    } catch (const std::runtime_error&) {
        failed = true;
    }

    require(failed && north.runner->_faulted, "storage failure must stop gameplay commits");
    require(north.sent == 0 && north.runner->_seen.empty(), "uncommitted action must not be published or applied");
    north.flash.writes_until_failure = -1;
    north.boot();
    require(north.log->size() == 0 && north.runner->_sequence == 0, "torn modification must not replay");
    game.sim.at(11ms, game.nodes[1], Input{.name = "buttonPressed"});
    game.sim.at(12ms, game.nodes[2], Input{.name = "buttonPressed"});
    game.run(30ms);
    game.locked();
    game.sim.at(31ms, game.nodes[0], Input{.name = "buttonPressed"});
    game.run(50ms);
    game.unlocked();
    north.boot();
    require(north.runner->_sequence == 1, "recovery restores the last committed local identity");
}

void invalid_packets_do_not_change_flash_or_output() {
    Game game;
    game.sim.at(1ms, game.nodes[0], Input{.name = "buttonPressed"});
    game.run(20ms);
    auto valid = game.device(0).journal->records().front();
    auto wrong = bricks::tet::decode(valid);
    wrong.run++;
    game.sim.at(21ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    wrong = bricks::tet::decode(valid);
    wrong.definition++;
    game.sim.at(22ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    wrong = bricks::tet::decode(valid);
    wrong.modifications[0].value = 2; // Same ID, conflicting operation.
    game.sim.at(23ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    wrong.sequence++;
    wrong.modifications[0].value = 999;
    game.sim.at(24ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    game.sim.at(25ms, game.nodes[0], Inject{.bytes = {'T', 1}});
    wrong = bricks::tet::decode(valid);
    wrong.schema++;
    game.sim.at(26ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    wrong = bricks::tet::decode(valid);
    wrong.kind = bricks::tet::Envelope::Kind::Checkpoint;
    wrong.times.assign(wrong.modifications.size(), 0);
    game.sim.at(27ms, game.nodes[0], Inject{.bytes = bricks::tet::encode(wrong)});
    game.run(50ms);
    game.locked();
    require(game.device(3).rejected == 7, "all invalid packets must traverse radio and be rejected");
    require(game.device(3).log->size() == 1, "rejected packets must not enter Chronicler");
}

void expedition_runs_real_definitions_and_counter_recovery() {
    Game game(expedition());
    auto& board = game.device(4);
    const std::string pending =
        R"({"alarm":"off","checkpointGate":"closed","supplyDepot":"closed","extraction":"waiting"})";
    const std::string five = R"({"alarm":"on","checkpointGate":"open","supplyDepot":"closed","extraction":"waiting"})";
    const std::string complete = R"({"alarm":"on","checkpointGate":"open","supplyDepot":"open","extraction":"ready"})";
    require(board.output == pending, "actual board adapter must render initial thresholds");
    game.sim.set_position(game.nodes[3], {.x = 100.0, .y = 0.0});
    game.sim.set_position(game.nodes[4], {.x = 105.0, .y = 0.0});
    game.sim.at(1ms, game.nodes[0], Input{.name = "buttonPressed"});
    game.sim.at(1ms, game.nodes[1], Input{.name = "buttonPressed"});
    for (int i = 1; i <= 3; ++i)
        game.sim.at(std::chrono::milliseconds{i}, game.nodes[2], Input{.name = "buttonPressed"});

    for (int i = 1; i <= 2; ++i)
        game.sim.at(std::chrono::milliseconds{i}, game.nodes[3], Input{.name = "buttonPressed"});

    game.polls(20ms, 80ms);
    game.run(100ms);
    require(board.output == pending, "partitioned board sees two supplies and no remote alarm/checkpoint");
    board.runner->checkpoint();
    board.boot();
    require(board.output == pending, "counter checkpoint must restore pending thresholds");
    game.sim.set_position(game.nodes[3], {.x = 15.0, .y = 0.0});
    game.sim.set_position(game.nodes[4], {.x = 20.0, .y = 0.0});
    game.polls(101ms, 6401ms);
    game.run(6420ms);
    require(board.output == five, "five deposits must not become six through repeated gossip");
    game.sim.at(6421ms, game.nodes[3], Input{.name = "buttonPressed"});
    game.run(6440ms);
    require(board.output == complete, "sixth deposit must open depot and combined extraction output");
    auto& south = game.device(3);
    south.runner->checkpoint();
    south.boot();
    require(south.runner->_recovered_checkpoint, "collector must load its writer total from checkpoint");
    game.sim.at(6441ms, game.nodes[3], Input{.name = "buttonPressed"});
    game.run(6460ms);
    const auto records = south.journal->records();
    const auto last = bricks::tet::decode(records.back());
    require(last.modifications.size() == 1 && last.modifications[0].kind == bricks::tet::Modification::Kind::Counter &&
                last.modifications[0].value == 4 && last.modifications[0].writer == south.assignment.writer,
            "real JS add after reboot must continue cumulative writer total, not restart or double replay");
    const auto board_records = board.log->size();
    game.sim.at(6461ms, game.nodes[3], Inject{.bytes = records.back()});
    game.polls(6481ms, 6681ms);
    game.run(6700ms);
    require(board.output == complete && board.log->size() == board_records,
            "duplicate counter records must not re-execute add");
    board.boot();
    require(board.output == complete, "checkpoint plus replay must recover all three mechanics");
}

void radio_line_is_won_by_both_teams_across_a_partition() {
    Game game(radio_line());
    enum {
        Control,
        RedCreek,
        RedMeadow,
        RedRidge,
        RedGenerator,
        RedSpare,
        RedSign,
        RedLamp,
        Cache,
        BlueSign,
        BlueCreek,
        BlueMeadow,
        BlueRidge,
        BlueGenerator
    };
    const auto shows = [&](std::size_t device, const std::string& output, const char* message) {
        require(game.device(device).output == output, message);
    };
    const auto press = [&](std::chrono::milliseconds at, std::size_t device, const char* event = "buttonPressed") {
        game.sim.at(at, game.nodes[device], Input{.name = event});
    };
    const std::string raise = R"({"text":"RAISE MASTS"})", fuel = R"({"text":"ADD FUEL"})";
    const std::string wait = R"({"text":"WAIT FOR STORM"})", on_air = R"json({"text":"ON AIR (long)"})json";
    const std::string locked = R"({"unlocked":false})", unlocked = R"({"unlocked":true})";

    press(2ms, RedCreek);
    press(3ms, RedMeadow);
    press(4ms, RedCreek);
    game.polls(20ms, 400ms);
    game.run(420ms);
    shows(RedCreek, R"({"lampOn":true})", "a raised mast lights its own lamp");
    shows(RedRidge, R"({"lampOn":false})", "masts are independent");
    shows(RedSign, raise, "repeated presses must not stand in for a missing mast");

    press(421ms, RedRidge);
    for (int i = 0; i < 6; ++i)
        press(425ms + i * 2ms, RedGenerator, "crankTurned");

    for (int i = 0; i < 3; ++i)
        press(425ms + i * 2ms, RedSpare, "crankTurned");

    game.polls(440ms, 1400ms);
    game.run(1420ms);
    shows(RedSign, fuel, "nine turns must not fill the tank");
    shows(RedGenerator, R"({"bars":2})", "the gauge counts both generators of the team");

    require(game.device(BlueSign).log->size() == game.device(RedSign).log->size(), "blue replicates red's play");
    shows(BlueSign, raise, "red's masts must not count for blue");
    shows(BlueGenerator, R"({"bars":0})", "red's fuel must not count for blue");

    // The blue half of the field moves out of radio range.
    for (std::size_t i = BlueSign; i <= BlueGenerator; ++i)
        game.sim.set_position(game.nodes[i], {.x = 500.0 + 5.0 * i, .y = 0.0});

    press(1421ms, RedSpare, "crankTurned");
    game.polls(1440ms, 2400ms);
    game.run(2420ms);
    shows(RedSign, wait, "a ready line stays silent until the storm");
    shows(RedSpare, R"({"bars":3})", "ten turns fill the tank");
    shows(RedLamp, R"({"lampOn":false})", "both antenna adapters render the same state");

    press(2421ms, Control);
    press(2425ms, Control);
    game.polls(2440ms, 3400ms);
    game.run(3420ms);
    shows(RedSign, on_air, "a ready line goes on air with the storm");
    shows(RedLamp, R"({"lampOn":true})", "the lamp follows the same state as the sign");
    shows(Cache, locked, "one team alone must not open the cache");

    // Blue finishes while cut off; it cannot know about the storm yet.
    for (std::size_t i = BlueCreek; i <= BlueRidge; ++i)
        press(3421ms, i);

    for (int i = 0; i < 10; ++i)
        press(3425ms + i * 2ms, BlueGenerator, "crankTurned");

    game.polls(3460ms, 4600ms);
    game.run(4620ms);
    shows(BlueSign, wait, "blue plays on without the rest of the network");
    shows(Cache, locked, "the cache cannot see blue's work yet");

    // A device rebooted from its checkpoint keeps its state and its counter total.
    auto& generator = game.device(BlueGenerator);
    generator.runner->checkpoint();
    generator.boot();
    require(generator.runner->_recovered_checkpoint, "the generator must boot from its checkpoint");
    shows(BlueGenerator, R"({"bars":3})", "a rebooted generator keeps its fuel");

    // The halves meet again.
    for (std::size_t i = BlueSign; i <= BlueGenerator; ++i)
        game.sim.set_position(game.nodes[i], {.x = 5.0 * i, .y = 0.0});

    game.polls(4640ms, 7600ms);
    game.run(7620ms);
    shows(BlueSign, on_air, "blue learns of the storm");
    shows(RedSign, on_air, "red stays on air");
    shows(Cache, unlocked, "both teams on air open the cache");

    const auto records = game.device(Cache).log->size();
    game.polls(7640ms, 8600ms);
    game.run(8620ms);
    require(game.device(Cache).log->size() == records, "continued gossip must not append duplicates");
    game.device(Cache).boot();
    shows(Cache, unlocked, "the cache stays open after reboot");
}

void restarting_every_device_mid_session_loses_nothing() {
    Game game(radio_line());
    constexpr std::size_t red_creek = 1, red_generator = 4, red_spare = 5, red_sign = 6;
    const std::size_t count = game.nodes.size();

    const auto restart_all = [&] {
        for (std::size_t i = 0; i < count; ++i) {
            auto& device = game.device(i);
            const auto output = device.output;
            const auto sequence = device.runner->_sequence;
            const auto seen = device.runner->_seen;
            const auto records = device.journal->records();

            device.boot();

            require(device.output == output, "a restart must keep the rendered state");
            require(device.runner->_sequence == sequence, "a restart must keep the local sequence");
            require(device.runner->_seen == seen, "a restart must keep every known event");
            require(device.journal->records() == records, "a restart must not change the journal");
        }
    };

    // Out of range of everyone, so a device's own flash is its only memory.
    for (std::size_t i = 0; i < count; ++i)
        game.sim.set_position(game.nodes[i], {.x = 500.0 * i, .y = 0.0});

    for (std::size_t i = red_creek; i < red_generator; ++i)
        game.sim.at(1ms, game.nodes[i], Input{.name = "buttonPressed"});

    // Restart after every turn: a lost total would be reported as a smaller one.
    for (int turn = 0; turn < 5; ++turn) {
        const auto at = 10ms + turn * 10ms;
        game.sim.at(at, game.nodes[red_generator], Input{.name = "crankTurned"});
        game.sim.at(at, game.nodes[red_spare], Input{.name = "crankTurned"});
        game.run(at + 5ms);
        restart_all();
    }

    require(game.device(red_generator).runner->_sequence == 5, "every turn must survive its restart");

    // Back in range, the events of all devices combine, across restarts again.
    for (std::size_t i = 0; i < count; ++i)
        game.sim.set_position(game.nodes[i], {.x = 5.0 * i, .y = 0.0});

    game.polls(80ms, 1500ms);
    game.run(1520ms);
    require(game.device(red_sign).output == R"({"text":"WAIT FOR STORM"})", "all turns and masts must be counted");
    require(game.device(red_sign).log->size() == 13, "no event may be lost or duplicated");
    restart_all();

    game.sim.at(1521ms, game.nodes[red_spare], Input{.name = "crankTurned"});
    game.run(1540ms);
    require(game.device(red_spare).runner->_sequence == 6, "play continues from the kept sequence");
}

void full_journal_preserves_history() {
    esp_partition_t flash{4 * 4096};
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, &flash);
    const auto setup = button_door();
    auto runner = make_runner(journal, setup, setup.entries[0]);
    bool full = false;
    std::size_t committed = 0;
    for (int i = 0; i < 200; ++i) {
        try {
            runner->input("buttonPressed");
            ++committed;
        } catch (const std::runtime_error&) {
            full = true;
            break;
        }
    }

    require(full && committed > 0 && log.size() == committed,
            "full log must fail without erasing earlier modifications");
    runner.reset();
    auto recovered_log = Chronicler::load(&flash, 1, false);
    require(recovered_log.has_value() && recovered_log->size() == committed, "full log history must survive remount");
    Journal recovered_journal(*recovered_log, &flash);
    const auto recovered = make_runner(recovered_journal, setup, setup.entries[0]);
    require(recovered->_sequence == committed, "recovery must retain all committed modification identities");
}

void invalid_choices_are_rejected() {
    const auto setup = button_door();

    for (const auto* choices : {R"({"button":"east"})", "{}", R"({"button":1})", "[]"}) {
        esp_partition_t flash{4 * 4096};
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, &flash);
        auto entry = setup.entries[0];
        entry.choices = choices;
        bool rejected = false;

        try {
            make_runner(journal, setup, entry);
        } catch (const std::exception&) {
            rejected = true;
        }

        require(rejected, "a device must not load with an invalid or missing choice");
    }
}

} // namespace

int main() {
    beacon_lights_every_device();
    button_orders();
    partition_checkpoint_and_replay();
    failed_commit_is_not_visible_or_pushed();
    invalid_packets_do_not_change_flash_or_output();
    expedition_runs_real_definitions_and_counter_recovery();
    radio_line_is_won_by_both_teams_across_a_partition();
    restarting_every_device_mid_session_loses_nothing();
    full_journal_preserves_history();
    invalid_choices_are_rejected();
    std::cout << "Jaculus + Chronicler + Disnet + Schwi end-to-end tests passed\n";
}
