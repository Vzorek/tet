// Hardware events with parameters through Node over the Schwi radio (docs/screens.md#buttons): the chords example, a
// player class and a full root. A chord's `buttons` reach the generic device adapter's handler, which passes them on
// into the input of the event `chord`: the device records them in its journal as that input, replays them after a
// restart, and the full root's view of the device, rebuilt after the root's restart too, shows them. A strum is the
// same kind of hardware event, whose handler passes nothing on: its record holds nothing of the buttons.
#include "bricks/tet/node.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace partial = tet::partial;
using namespace tet::test;
using Status = tet::test::Node::Status;

/// Everyone in reach of everyone.
enum : std::size_t { Root, Ann, Ben, Count };

/// The player class's fields.
enum : std::size_t { Buttons, Chords, Strums };

std::vector<std::uint8_t> package;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;
    std::map<std::uint8_t, std::size_t> sent; ///< Frames by tag.

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i) {
        boot();
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    void boot() {
        node.reset();
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", index == Root ? "game" : "player", MeshNetwork::payload_bytes, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        node->send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            require(payload.size() <= MeshNetwork::payload_bytes, "every packet must fit the transport");
            ++sent[payload[0]];
            return network->send(options, payload);
        };
        node->writable = [this](std::uint8_t priority) { return network->writable(priority); };
        network->receive = [this](const bricks::disnet::mesh::Received& message) { node->receive(message); };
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
    std::uint16_t setup = 1;

    Field() {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->network->heard(mac(event.source.value), event.payload);
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            near(i);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.number = 1, .name = "chords", .game = index.name};

        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(package);

        node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.network->bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "a session is loaded");
        return *out;
    }

    /// Player `i`'s own play.
    const partial::LocalPlay& local(std::size_t i) {
        const auto* play = run(i).local();
        require(play != nullptr, "the player plays its class");
        return *play;
    }

    void near(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1.5 * static_cast<double>(i), .y = 0.0});
    }

    void away(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0, .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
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

    /// Devices join within 4 s of hearing the session, and the root answers half a second after the first.
    void create() {
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(6000ms);
    }

    void start() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    std::optional<std::string> shown(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown;
    }

    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    const partial::RootPlay& root() {
        const auto* play = run(Root).root();
        require(play != nullptr, "the root plays the root class");
        return *play;
    }

    /// Value `index` of the root's view of player `i`, read by its class's layout.
    std::uint64_t viewed(std::size_t i, std::size_t index) {
        const auto* views = run(Root).views();
        require(views != nullptr, "the full root keeps views of its devices");
        const auto* device = views->device(mac(i));
        require(device != nullptr && device->broken.empty(), "the root follows every player");
        return views->loaded(device->class_index)->value(device->view->actual(), index);
    }

    /// Passes time a second at a time until `done`, for at most `limit`; whether it got done.
    bool settle(const std::function<bool()>& done, std::chrono::milliseconds limit = 120'000ms) {
        for (auto waited = 0ms; !done(); waited += 1000ms) {
            if (waited >= limit)
                return false;

            pass(1000ms);
        }

        return true;
    }

    /// A chord of `buttons` on device `i`, or a strum; whether it became an event.
    template <typename Event>
    bool press(std::size_t i, std::uint32_t buttons) {
        const auto before = node(i)._events;
        act(i, [buttons](tet::test::Node& n, std::uint64_t) { n.hardware().post(Event{._buttons = buttons}); });
        return node(i)._events == before + 1;
    }

    /// The value of the game `plays`, as the root counts it.
    std::int32_t plays() {
        auto* order = root().order();
        require(order != nullptr, "the root orders the values of the game");
        return order->values()[0].value;
    }

    /// Device `i`'s event records (`E`), each as its bytes, in journal order.
    std::vector<std::vector<std::uint8_t>> events(std::size_t i) {
        std::vector<std::vector<std::uint8_t>> out;
        node(i).device().journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (!bytes.empty() && bytes[0] == partial::LocalRecords::event_kind)
                out.emplace_back(bytes.begin(), bytes.end());

            return true;
        });
        return out;
    }

    /// Device `i`'s own state, as it shows it and as the root's view of it has it, once the root has its records.
    void same(std::size_t i, std::uint64_t buttons, std::uint64_t chords, std::uint64_t strums, const std::string& what) {
        require(local(i).value(Buttons) == buttons && local(i).value(Chords) == chords && local(i).value(Strums) == strums,
                (what + ": the device's state").c_str());
        require(shown(i) == "buttons=" + std::to_string(buttons) + " chords=" + std::to_string(chords) +
                                " strums=" + std::to_string(strums),
                (what + ": what it shows").c_str());
        require(settle([&] {
            return viewed(i, Buttons) == buttons && viewed(i, Chords) == chords && viewed(i, Strums) == strums;
        }),
                (what + ": the root's view of it").c_str());
    }
};

void chords() {
    Field field;
    field.create();

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).partial(), "every device plays the session");

    field.start();

    // Up and right of a cross: bits 0 and 3.
    require(field.press<Chord>(Ann, 0b01001), "a chord is an event");
    field.same(Ann, 0b01001, 1, 0, "after Ann's chord");
    require(field.press<Chord>(Ben, 0b11111), "Ben's chord of all five");
    require(field.press<Strum>(Ann, 0b00011), "a strum is an event too");
    field.same(Ann, 0b01001, 1, 1, "a strum's buttons reach nothing");
    field.same(Ben, 0b11111, 1, 0, "Ben's");
    require(field.settle([&] { return field.plays() == 3; }), "the root counts every play");

    // Past the input's range, 0 to 31: the device refuses it, and records nothing.
    const auto recorded = field.events(Ann).size();
    require(!field.press<Chord>(Ann, 32), "a chord past the input's range is refused");
    require(field.events(Ann).size() == recorded, "and not recorded");

    // The chord's record holds its input; the strum's, the same but for the input, holds nothing of its buttons.
    const auto records = field.events(Ann);
    require(records.size() == 2, "Ann recorded her chord and her strum");
    const auto& chord = records[0];
    const auto& strum = records[1];
    require(chord.back() == 0b01001, "the chord's record ends with its buttons");
    require(chord.size() == strum.size() + 1, "one byte more than the strum's: the input, u32(0, 31), in one byte");

    // A restarted device replays its journal to the same state; so does a restarted root, its views.
    field.restart(Ann);
    field.pass(5000ms);
    require(field.node(Ann).status() == Status::Loaded, "Ann loads again");
    field.same(Ann, 0b01001, 1, 1, "after Ann's restart");
    field.restart(Root);
    field.pass(5000ms);
    require(field.node(Root).status() == Status::Loaded, "the root loads again");
    field.same(Ann, 0b01001, 1, 1, "after the root's restart");
    field.same(Ben, 0b11111, 1, 0, "Ben, after the root's restart");
    field.start();
    require(field.press<Chord>(Ann, 0b10100), "Ann plays on");
    field.same(Ann, 0b10100, 2, 1, "after the restarts");
    require(field.settle([&] { return field.plays() == 4; }), "and the root counts it");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt && field.node(i).problem().empty(), "nobody failed");

    std::cout << "event parameters: a chord's record " << chord.size() << " B, a strum's " << strum.size() << " B\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: event_parameters_schwi_tests <bayou-js-dir>");
    package = read_package(argv[1], "chords");
    chords();
    std::cout << "Hardware events with parameters passed\n";
}
