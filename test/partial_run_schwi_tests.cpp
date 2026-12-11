// Games with a partial root through Node over the Schwi radio (docs/architecture.md, step 7): the golden
// package's referee on the root and three player devices. Neighborhood reads and LVars on the state carrier, a claim to
// the root and its one timeline event, organizer events while paused, restarts, and a full journal as a hard error.
// Built twice: on Chronicler, and as partial_run_journal_tests on a ForwardingJournal (TET_FORWARDING_JOURNAL), a
// second `chronicler::Journal` that offers nothing beyond the concept.
#include "bricks/tet/node.hpp"
#include "support/forwarding_journal.hpp"
#include "support/recording_hardware.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace {

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

using namespace bricks::tet::test;
namespace tet = bricks::tet;
#ifdef TET_FORWARDING_JOURNAL
using Node = tet::test::BasicNode<tet::test::ForwardingJournal>;
#else
using Node = tet::test::BasicNode<>;
#endif
using Status = Node::Status;

/// Everyone in reach of everyone.
enum : std::size_t { Root, Red, Rose, Blue, Count };

std::vector<std::uint8_t> package;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

std::vector<std::uint8_t> read_hex(const std::string& path) {
    std::ifstream input(path);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    std::vector<std::uint8_t> out;

    for (std::size_t i = 0; i + 1 < text.size() && text[i] != '\n'; i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));

    return out;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;
    std::map<std::uint8_t, std::size_t> sent; ///< Frames by tag.

    Resident(std::size_t i, std::size_t journal_sectors)
        : index(i), skew(1000 + 333'333 * i), journal(journal_sectors * 4096), random(i),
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
        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", index == Root ? "referee" : "player", Router::max_payload_size, index == Root,
            [this] { return random(); });
        node->send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
            [[maybe_unused]] const std::uint8_t ttl =
                options.kind == bricks::disnet::mesh::Kind::Neighborhood ? 1 : options.ttl;
            if (options.kind == bricks::disnet::mesh::Kind::Neighborhood) {
                require(bytes.size() <= Router::max_payload_size, "every packet must fit the transport");
                ++sent[bytes[0]];
                router->send(packet(bytes), 1);
            } else {
                ++sent[bytes[0]];
                router->send(packet(bytes), ttl);
            }
            return bricks::disnet::mesh::SendResult::Queued;
        };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
        });
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;
    std::uint64_t session = 0;

    /// Red's journal may be small, to fill it.
    explicit Field(std::size_t red_journal_sectors = 16) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}, red_journal_sectors]() mutable {
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, i == Red ? red_journal_sectors : 16)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload, dbm(event.rssi));
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], {.x = 1.5 * static_cast<double>(i), .y = 0.0});
        }

        const auto index = tet::decode_package_index(package);
        const auto key =
            std::find_if(index.keys.begin(), index.keys.end(), [](const auto& k) { return k.name == "team"; });
        require(key != index.keys.end(), "the golden package has a team key");
        const auto player = [&](std::size_t i, std::uint32_t team) {
            return tet::Setup::Row{
                .match = tet::Setup::Row::mac_match, .id = mac(i), .values = {{.key = key->key, .value = team}}};
        };
        const tet::Setup plan{.name = "flags",
                              .revision = 1,
                              .game = index.name,
                              .rows = {player(Red, 0), player(Rose, 0), player(Blue, 1)}};

        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(package);

        setup = node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    Node& node(std::size_t i) {
        return *resident(i).node;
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

    void create() {
        act(Root, [this](Node& n, std::uint64_t local) { session = n.create_session(setup, local); });
        pass(3000ms);
    }

    void start() {
        act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    void pause() {
        act(Root, [](Node& n, std::uint64_t local) { n.pause(local); });
        pass(1000ms);
    }

    /// A press on the resident's hardware, as its handler hands it to the node.
    template <typename Event> std::size_t press(std::size_t i) {
        const auto before = node(i)._events;
        act(i, [](Node& n, std::uint64_t) { n.hardware().post<Event>(); });
        return node(i)._events - before;
    }

    bool input(std::size_t i, const std::string& name) {
        bool applied = false;
        act(i, [&](Node& n, std::uint64_t local) { applied = n.input(name, local); });
        return applied;
    }

    std::optional<std::string> shown(std::size_t i) {
        act(i, [](Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown;
    }

    std::uint32_t timeline_events(std::size_t i) {
        const auto* run = node(i).partial();
        require(run != nullptr, "a partial-root run is loaded");
        return i == Root ? run->root()->timeline_events() : run->local()->timeline_events();
    }

    /// The organizer pauses and resumes until a timeline event of one small argument no longer fits beside the
    /// reserves; it ends running. How many starts and pauses it took.
    std::size_t fill_timeline() {
        std::size_t toggles = 0;

        for (; node(Root).device().fits(1, std::array<std::uint8_t, 1>{0}); ++toggles) {
            act(Root, [](Node& n, std::uint64_t local) {
                n.device().state().timeline.running() ? n.pause(local) : n.start(local);
            });
        }

        if (!node(Root).device().state().timeline.running())
            start();

        pass(3000ms);
        return toggles;
    }

    void restart(std::size_t i) {
        act(i, [this, i](Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }
};

/// Picks on every player device, then scores for red until its points reach 10 on the residents and the root.
void score_red(Field& field) {
    for (const auto player : {Red, Rose, Blue})
        require(field.press<Pick>(player) == 1, "a pick is an event");

    // Beacons every 5 s: each player device hears the others carrying.
    field.pass(6000ms);

    for (int i = 0; i < 5; ++i) {
        require(field.press<Score>(Red) == 1 && field.press<Score>(Rose) == 1, "a score near a carrier is an event");
        field.pass(200ms);
    }

    field.pass(20'000ms);
}

/// The whole round: LVars converge, a claim is acknowledged and pushes one timeline event, every device reacts once.
void claim_round_trip() {
    Field field;
    field.create();

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).partial(),
                "every device plays a partial-root run");

    require(field.shown(Red) == "finished 0" && field.shown(Root) == "open 1", "each renders its own state");
    require(field.press<Pick>(Red) == 0, "no input before the start");
    field.start();
    require(field.press<Score>(Red) == 0, "a score with nobody carrying in reach is refused");
    score_red(field);

    const auto& root = *field.node(Root).partial()->root();
    require(root.lvar(1) >= 10 && root.lvar(2) == 0, "the root's carrier learned red's 10 points and blue's none");
    require(field.press<Claim>(Blue) == 0, "blue has no 10 points to claim with");
    require(field.press<Claim>(Red) == 1, "red claims");
    field.pass(10'000ms);

    require(field.shown(Root) == "open 0", "the root's rule closed the game");
    require(root.timeline_events() == 1, "one timeline event");

    for (const auto player : {Red, Rose, Blue}) {
        require(field.timeline_events(player) == 1, "every device applied it once");
        require(field.node(player).partial()->outbox().requests().empty(), "and holds no unacknowledged request");
    }

    require(field.shown(Red) == "finished 1" && field.shown(Blue) == "finished 1", "each reacted and celebrated");

    // A second claim is applied (its sequence is consumed) but its guard is false: no timeline event.
    require(field.press<Claim>(Rose) == 1, "rose claims too");
    field.pass(10'000ms);
    require(root.timeline_events() == 1 && field.timeline_events(Rose) == 1,
            "first to arrive wins: still one timeline event");

    // Paused: residents take no input, the organizer's buttons still work and their timeline event still reaches
    // residents.
    field.pause();
    require(field.press<Pick>(Rose) == 0, "a paused resident refuses input");
    require(field.input(Root, "award-blue"), "the organizer awards blue while paused");
    field.pass(10'000ms);
    require(root.timeline_events() == 2, "the organizer's event pushed");

    for (const auto player : {Red, Rose, Blue})
        require(field.timeline_events(player) == 2, "every device applied the bonus while paused");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt && field.node(i).problem().empty(), "nobody failed");

    std::cout << "claim round trip: " << field.resident(Red).sent[0xc1] << " request frames, "
              << field.resident(Root).sent[0xc2] << " acks, " << field.resident(Root).sent['R'] << " register frames\n";
}

/// A restarted resident and root come back from their journals, in the same run.
void restarts() {
    Field field;
    field.create();
    field.start();
    score_red(field);
    require(field.press<Claim>(Red) == 1, "red claims");
    field.pass(10'000ms);

    field.restart(Red);
    field.restart(Root);
    field.pass(5000ms);
    // A restarted root pauses the run; its organizer starts it again.
    field.start();
    field.pass(5000ms);

    require(field.node(Red).status() == Status::Loaded && field.timeline_events(Red) == 1,
            "red's timeline event came back from flash");
    require(field.shown(Red) == "finished 1", "and its state");
    require(field.timeline_events(Root) == 1 && field.shown(Root) == "open 0", "the root replayed its records");
    require(field.node(Root).partial()->root()->replayed() > 0, "by replay, not from scratch");
    require(field.press<Pick>(Red) == 1, "red plays on");
}

/// A full timeline refuses the root's push and the game goes on: the organizer's award applies, the organizer is told,
/// nobody fails, residents play on, and the organizer can still pause and resume. A restarted root replays the refused
/// push the same.
void full_timeline() {
    Field field;
    field.create();
    field.start();
    const auto toggles = field.fill_timeline();
    const auto& register_ = field.node(Root).device().state();
    const auto& root = *field.node(Root).partial()->root();
    require(field.input(Root, "award-blue"), "the organizer's award applies");
    field.pass(3000ms);
    require(root.timeline_events() == 0 && root.refused() == 1 && register_.timeline.game_events() == 0,
            "its timeline event is refused, nothing pushed");
    require(field.node(Root).error() == std::nullopt && field.node(Root).problem().empty() &&
                field.node(Root).warning() == "the timeline is full: 1 timeline event refused; the game goes on",
            "not a hard error: the organizer is warned");
    require(field.shown(Root) == "open 1", "the root renders as before");

    for (const auto player : {Red, Rose, Blue}) {
        require(field.press<Pick>(player) == 1 && field.timeline_events(player) == 0,
                "residents play on, nothing applied");
        require(field.node(player).warning().empty(), "only the root warns");
    }

    // The reserve still holds an organizer pause and resume.
    field.pause();
    field.start();
    require(register_.timeline.running(), "the organizer paused and resumed");

    field.restart(Root);
    field.pass(5000ms);
    field.start();
    const auto& again = *field.node(Root).partial()->root();
    require(again.timeline_events() == 0 && again.refused() == 1 && again.replayed() > 0 &&
                field.node(Root).warning() == "the timeline is full: 1 timeline event refused; the game goes on",
            "a restarted root replays the refused push the same");
    require(field.input(Root, "award-red") && again.refused() == 2 && field.node(Root).error() == std::nullopt,
            "and goes on refusing");
    std::cout << "full timeline after " << toggles << " organizer starts and pauses: "
              << field.node(Root).device().state().timeline.bytes() << " B of " << tet::Timeline::capacity << "\n";
}

/// Power is cut on the root after the record of the organizer's award and before the register that pushes its timeline
/// event: the restarted root replays the record and pushes the event at its next poll, so every device applies it.
void crash_before_push() {
    Field field;
    field.create();
    field.start();
    auto& flash = field.resident(Root).journal;
    bool recorded = false;

    // A record's data is one write starting with its kind; its two-byte header and its CRC are writes of their own.
    flash.cut_before = [&](std::span<const std::uint8_t> bytes) {
        if (bytes.size() > 2 && bytes[0] == 'E')
            recorded = true;
        else if (recorded && bytes.size() > 2)
            return true;

        return false;
    };
    field.input(Root, "award-blue");
    require(recorded && flash.cut && field.node(Root).device().state().timeline.game_events() == 0,
            "the record is durable, the push is not");

    flash.cut_before = {};
    flash.cut = false;
    field.restart(Root);
    field.pass(5000ms);
    const auto& root = *field.node(Root).partial()->root();
    require(root.timeline_events() == 1 && root.replayed() == 1, "the restarted root replays the award");
    require(field.node(Root).device().state().timeline.game_events() == 1, "and pushes its timeline event");

    for (const auto player : {Red, Rose, Blue})
        require(field.timeline_events(player) == 1, "every device applies it");

    field.start();
    require(field.input(Root, "award-red"), "the organizer goes on");
    field.pass(5000ms);
    require(root.timeline_events() == 2 && field.timeline_events(Red) == 2, "numbered next");
    std::cout << "crash before push: the restarted root pushed the replayed timeline event\n";
}

/// A full journal is a hard error: the device stops, each render tick indicates it, and a new run clears it.
void full_journal() {
    Field field(8);
    field.create();
    field.start();
    std::size_t presses = 0;

    while (field.press<Pick>(Red) == 1)
        ++presses;

    require(presses > 10, "red played until its journal was full");
    require(field.node(Red).error() == tet::Error::StorageFull && field.node(Red).status() == Status::Failed,
            "a full journal stops the game on the device");
    require(!field.node(Red).problem().empty() && field.node(Red).partial() == nullptr, "with a reason, run unloaded");
    require(!field.shown(Red) && field.node(Red).hardware()._error == tet::Error::StorageFull,
            "each render tick indicates the error instead of rendering");
    require(field.press<Pick>(Rose) == 1, "the others play on");

    // A new run clears it.
    field.create();
    require(field.node(Red).error() == std::nullopt && field.node(Red).status() == Status::Loaded,
            "a new run clears the error");
    field.start();
    require(field.press<Pick>(Red) == 1, "red plays again");
    require(field.shown(Red) == "finished 0" && !field.node(Red).hardware()._error, "and renders again");
    std::cout << "full journal after " << presses << " picks\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_run_schwi_tests <package-partial-golden.hex>");
    package = read_hex(argv[1]);
    claim_round_trip();
    full_timeline();
    crash_before_push();
    restarts();
    full_journal();
    std::cout << "Partial-root runs through Node passed\n";
}
