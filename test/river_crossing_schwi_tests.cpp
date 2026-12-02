#include "bricks/tet/device.hpp"
#include "support/schwi_common.hpp"
#include "bricks/tet/package.hpp"
#include "river-crossing/package.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <random>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Device;
using bricks::tet::Envelope;
using bricks::tet::Journal;
using bricks::tet::Modification;
using bricks::tet::Runner;
using Policy = bricks::tet::Package::PausedEvents;
using Receive = Runner::Receive;

constexpr std::uint64_t session = 100;
enum : std::size_t { Root, MillFord, FordVillage, MillIsland, IslandVillage, NorthCamp, SouthCamp, Gate, Count };

/// Field indices, in path order.
constexpr std::uint16_t paths = 0, patrols = 1;

const std::string closed = R"({"route":"closed","patrols":"training","gate":"closed"})";
const std::string route_only = R"({"route":"open","patrols":"training","gate":"closed"})";
const std::string patrols_only = R"({"route":"closed","patrols":"ready","gate":"closed"})";
const std::string open = R"({"route":"open","patrols":"ready","gate":"open"})";

const bricks::tet::Package& package() {
    static const auto out = bricks::tet::decode_package(river_crossing_package::package);
    return out;
}

std::optional<Device::Loadout> loadout(std::size_t index, Policy policy) {
    static const std::array<std::array<const char*, 3>, Count> parts{{
        {"", "", ""},
        {"bridge", "example-button", R"({"bridge":"mill-ford"})"},
        {"bridge", "example-button", R"({"bridge":"ford-village"})"},
        {"bridge", "example-button", R"({"bridge":"mill-island"})"},
        {"bridge", "example-button", R"({"bridge":"island-village"})"},
        {"camp", "example-keypad", "{}"},
        {"camp", "example-keypad", "{}"},
        {"gate", "example-board", "{}"},
    }};

    if (index == Root)
        return std::nullopt;

    const auto& [class_name, hardware, choices] = parts[index];
    return Device::Loadout{.definition = river_crossing_package::id,
                           .class_name = class_name,
                           .choices = choices,
                           .code = package().bundle(class_name, hardware).code,
                           .paused_events = policy};
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Board {
    std::size_t index;
    Policy policy;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    std::mt19937_64 random{index};
    esp_partition_t control_flash{8 * 4096};
    esp_partition_t journal_flash;
    SchwiTransport transport;
    Router router;
    std::unique_ptr<Device> device;

    Board(std::size_t i, Policy p)
        : index(i), policy(p), transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}), router(transport) {
        boot();
        transport.register_callback([this](Packet packet) { router.handle_packet(packet); });
        router.register_callback([this](Packet packet) { device->receive(packet.payload, local()); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count());
    }

    void boot() {
        device.reset();
        device = std::make_unique<Device>(
            &control_flash, &journal_flash, index + 1, Router::max_payload_size, index == Root,
            [this] { return random(); }, [this](std::uint64_t) { return loadout(index, policy); });
        device->send = [this](const std::vector<std::uint8_t>& bytes) { router.send(packet(bytes)); };
        device->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router.send(packet(bytes), 0); };
    }

    void restart() {
        booted = now;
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

    explicit Field(Policy policy) {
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

    /// Devices stand in a line, 3 apart with a range of 6, so one missing device does not split it.
    void connect(std::size_t i) {
        sim.set_position(nodes[i], {.x = 3.0 * i, .y = 0.0});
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

    void begin() {
        act(Root, [](Device& d, std::uint64_t local) { d.load_session(session, 1, local); });
        pass(1000ms);
        start();
    }

    void start() {
        act(Root, [](Device& d, std::uint64_t local) { d.start(local); });
        pass(600ms);
    }

    void pause() {
        act(Root, [](Device& d, std::uint64_t local) { d.pause(local); });
        pass(600ms);
    }

    void press(std::size_t i, const char* event = "buttonPressed") {
        act(i,
            [event](Device& d, std::uint64_t local) { require(d.input(event, local), "the device must be running"); });
    }

    void checkpoint(std::size_t i) {
        act(i, [](Device& d, std::uint64_t) { d.runner()->checkpoint(); });
    }

    void restart_players() {
        for (std::size_t i = Root + 1; i < Count; ++i)
            act(i, [this, i](Device&, std::uint64_t) { board(i).restart(); });
    }

    void gate_shows(const std::string& output, const char* message) {
        // The sign shows the game's state; a pause does not change it.
        require(device(Gate).render() == output, message);
    }
};

void any_route_and_different_patrols_open_the_gate(Policy policy) {
    Field field(policy);
    field.begin();
    field.gate_shows(closed, "nothing is connected at first");

    field.press(NorthCamp, "key2Pressed");
    field.press(NorthCamp, "key2Pressed");
    field.press(NorthCamp, "key1Pressed");
    field.press(SouthCamp, "key1Pressed");
    field.press(MillIsland);
    field.press(FordVillage);
    field.pass(800ms);
    field.gate_shows(closed, "repeats of one patrol and halves of two routes do not count");

    field.press(IslandVillage);
    field.pass(600ms);
    field.gate_shows(route_only, "any route connects the mill and the village");

    field.press(SouthCamp, "key2Pressed");
    field.pass(600ms);
    field.gate_shows(open, "two different patrols are ready");

    const auto records = field.device(Gate).journal().size();
    field.press(MillFord);
    field.pass(1000ms);
    require(field.device(Gate).journal().size() == records + 1, "gossip must not append duplicates");
    field.gate_shows(open, "another route changes nothing");
}

void partition_pause_and_restart(Policy policy) {
    Field field(policy);
    const bool keeps = policy == Policy::Keep;
    field.begin();

    field.isolate(FordVillage);
    field.isolate(SouthCamp);
    field.press(MillFord);
    field.press(NorthCamp, "key2Pressed");
    field.press(SouthCamp, "key1Pressed");
    field.pass(600ms);
    field.gate_shows(closed, "the partition hides half of the game");

    // Both isolated devices play on through a pause they have not heard of.
    field.pause();
    field.press(FordVillage);
    field.press(SouthCamp, "key2Pressed");
    field.checkpoint(SouthCamp);
    field.connect(FordVillage);
    field.connect(SouthCamp);
    field.pass(1500ms);
    field.gate_shows(keeps ? open : closed, "events during the pause count only in a game that keeps them");

    field.restart_players();
    field.pass(1000ms);
    field.gate_shows(keeps ? open : closed, "a restart must not change what counts");

    // A discarded operation can be done again: it depends on nothing that was discarded.
    field.start();
    field.press(SouthCamp, "key2Pressed");
    field.pass(600ms);
    field.gate_shows(keeps ? open : patrols_only, "a level skipped by the discarded event is reached again");
    field.press(FordVillage);
    field.pass(600ms);
    field.gate_shows(open, "the discarded link is made again");

    // Checkpoint plus suffix: both fields must be rebuilt from the snapshot.
    field.checkpoint(Gate);
    field.act(Gate, [&](Device&, std::uint64_t) { field.board(Gate).restart(); });
    require(field.device(Gate).runner()->_recovered_checkpoint && field.device(Gate).runner()->_recovery_batches == 0,
            "the gate must boot from its checkpoint");
    field.gate_shows(open, "the checkpoint carries groups and levels");

    const auto records = field.device(Gate).journal().size();
    field.pass(1500ms);
    require(field.device(Gate).journal().size() == records, "known events must not be appended again");
    field.gate_shows(open, "and stays open");
}

Envelope event_of(Field& field, std::size_t i) {
    return bricks::tet::decode(field.device(i).journal().at(0));
}

void records_converge_in_every_order(Policy policy) {
    Field field(policy);
    field.begin();
    field.press(MillFord);
    field.press(FordVillage);
    field.press(NorthCamp, "key2Pressed");
    field.press(SouthCamp, "key1Pressed");
    field.press(SouthCamp, "key2Pressed");
    field.pass(800ms);

    auto records = field.device(Gate).journal().records();
    require(records.size() == 5, "every event must reach the gate");
    std::sort(records.begin(), records.end());

    const auto part = *loadout(Gate, policy);
    const auto& timeline = field.device(Gate).state().timeline;

    do {
        esp_partition_t flash{8 * 4096};
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, &flash);
        Runner runner(journal, 1, part.definition, 99, part.code, part.choices, part.class_name,
                      Router::max_payload_size, policy, timeline);
        bool opened = false;

        for (const auto& record : records) {
            require(runner.receive(record) == Receive::Accepted, "an event is accepted in any order");
            require(runner.receive(record) == Receive::Duplicate, "a repeated event is a duplicate");

            const bool is_open = runner.render() == open;
            require(is_open || !opened, "an established threshold stays established");
            opened = is_open;
        }

        require(opened, "every order ends in the same state");
        runner.checkpoint();
        runner.recover();
        require(runner._recovered_checkpoint && runner.render() == open, "a snapshot rebuilds the same state");
    } while (std::next_permutation(records.begin(), records.end()));
}

void malformed_modifications_are_rejected(Policy policy) {
    Field field(policy);
    field.begin();
    field.press(MillFord);
    field.press(NorthCamp, "key1Pressed");
    field.pass(600ms);

    const auto valid = event_of(field, Gate);
    const auto before = field.device(Gate).journal().size();
    const auto pair = [](std::uint64_t a, std::uint64_t b) { return (a << 16) | b; };
    constexpr std::uint64_t stranger = 500;
    using Kind = Modification::Kind;

    const auto deliver = [&](std::uint64_t sequence, std::vector<Modification> modifications) {
        auto record = valid;
        record.origin = stranger;
        record.sequence = sequence;
        record.modifications = std::move(modifications);
        auto result = Receive::Rejected;
        field.act(Gate, [&](Device& d, std::uint64_t local) { result = d.receive(encode(record), local); });
        return result;
    };

    const Modification malformed[] = {
        {.field = paths, .kind = Kind::Connect, .value = pair(1, 1), .writer = 0}, // A node with itself.
        {.field = paths, .kind = Kind::Connect, .value = pair(3, 1), .writer = 0}, // Not the canonical order.
        {.field = paths, .kind = Kind::Connect, .value = pair(0, 4), .writer = 0}, // No such node.
        {.field = paths, .kind = Kind::Connect, .value = pair(0, 3) | (1ULL << 40), .writer = 0}, // Stray bits.
        {.field = paths, .kind = Kind::Connect, .value = pair(0, 3), .writer = stranger}, // Links have no writer.
        {.field = patrols, .kind = Kind::Connect, .value = pair(0, 3), .writer = 0},      // Wrong field.
        {.field = patrols, .kind = Kind::Reach, .value = 0, .writer = stranger},          // No level.
        {.field = patrols, .kind = Kind::Reach, .value = 3, .writer = stranger},          // Above the maximum.
        {.field = patrols, .kind = Kind::Reach, .value = 2, .writer = NorthCamp + 1},     // Another device's level.
        {.field = patrols, .kind = Kind::Reach, .value = 2, .writer = 0},                 // Nobody's level.
        {.field = paths, .kind = Kind::Reach, .value = 1, .writer = stranger},            // Wrong field.
        {.field = 2, .kind = Kind::Reach, .value = 1, .writer = stranger},                // No such field.
        {.field = patrols, .kind = static_cast<Kind>(8), .value = 1, .writer = 0},        // Unknown kind.
    };

    for (const auto& modification : malformed) {
        require(deliver(1, {modification}) == Receive::Rejected, "a malformed modification is rejected");
        // A valid modification in the same batch must not be applied either.
        require(deliver(1, {{.field = paths, .kind = Kind::Connect, .value = pair(1, 3), .writer = 0}, modification}) ==
                    Receive::Rejected,
                "a batch is applied as a whole or not at all");
    }

    field.gate_shows(closed, "rejected modifications must not change the output");
    require(field.device(Gate).journal().size() == before, "rejected modifications must not be stored");

    // The same batch with well-formed modifications is accepted.
    require(deliver(1, {{.field = paths, .kind = Kind::Connect, .value = pair(1, 3), .writer = 0},
                        {.field = patrols, .kind = Kind::Reach, .value = 2, .writer = stranger}}) == Receive::Accepted,
            "the envelope itself must be acceptable");
    field.gate_shows(route_only, "and its modifications are applied");
}

} // namespace

int main() {
    for (const auto policy : {Policy::Keep, Policy::Discard}) {
        any_route_and_different_patrols_open_the_gate(policy);
        partition_pause_and_restart(policy);
        records_converge_in_every_order(policy);
        malformed_modifications_are_rejected(policy);
    }

    std::cout << "River crossing tests passed\n";
}
