// Shared values (tet/docs/shared-state.md) through Node over the Schwi radio, every reception lost one time in three:
// the raid-boss example with its boss on the root, two altars in the west, a shrine in the east and an altar that
// comes late. Two groups apart, one of which hands the other's hits to the root, where they count when they happened;
// everyone converges on the root's value after a device's reboot, the root's, a late joiner, a pause and a long
// scramble, with no write lost or counted twice; the root's own event changes the value too.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
using namespace tet::test;

enum : std::size_t { Root, West, Wing, East, Late, Count };

constexpr std::array classes{"boss", "altar", "altar", "shrine", "altar"};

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
    bool off = false; ///< It neither polls nor hears.
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this, lost = std::mt19937(static_cast<unsigned>(i))](Packet packet) mutable {
            if (lost() % 3 && !off)
                router->handle_packet(packet);
        });
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", classes[index], Router::max_payload_size, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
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

    explicit Field(const std::vector<std::uint8_t>& package) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));
        const auto index = tet::decode_package_index(package);
        tet::Setup plan{.name = "raid-boss", .revision = 1, .game = index.name};

        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 100});

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            place(i, 0);
            node(i).library().put(package);
        }

        place(Late, 5000);
        setup = node(Root).library().put(tet::encode(plan));
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(6000ms);
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(3000ms);
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    /// Puts `i` in the group at `x`; groups far apart do not hear each other.
    void place(std::size_t i, double x) {
        sim.set_position(nodes[i], {.x = x + static_cast<double>(i), .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) {
                    if (!resident(i).off)
                        node(i).poll(local);
                }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// A power cut: `i` starts again from its journal. A root that does asks its neighbours the time and has paused the
    /// run, which then goes on.
    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });

        if (i == Root) {
            pass(3000ms);
            act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        }
    }

    bool input(std::size_t i, const char* event) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(event, local); });
        return applied;
    }

    void inputs(std::size_t i, const char* event, int times) {
        for (; times > 0; --times) {
            require(input(i, event), "an input applies");
            pass(300ms);
        }
    }

    /// The boss's hit points on `i`'s screen; -1 if it plays nothing.
    int hp(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        const auto text = node(i).hardware()._shown.value_or("");
        return text.starts_with("boss=") ? std::stoi(text.substr(5)) : -1;
    }

    /// Passes time until every one of `who` shows `expected`, for at most a minute.
    bool show(std::vector<std::size_t> who, int expected) {
        const auto agree = [&] { return std::ranges::all_of(who, [&](std::size_t i) { return hp(i) == expected; }); };

        for (int waited = 0; waited < 60 && !agree(); ++waited)
            pass(1000ms);

        if (!agree()) {
            for (const auto i : who)
                std::cerr << classes[i] << ' ' << i << " shows " << hp(i) << '\n';
        }

        return agree();
    }

    /// The root has every record of `i` and its view is `i`'s state.
    bool agreed(std::size_t i) {
        const auto* own = node(i).partial();
        const auto* view = node(Root).partial()->views()->device(mac(i));
        return view && view->admitted == own->records().made() && view->view->actual() == own->local()->state() &&
               view->broken.empty();
    }

    const tet::shared::Order& order() {
        return *node(Root).partial()->root()->order();
    }

    const tet::shared::Held& held(std::size_t i) {
        return *node(i).partial()->local()->shared();
    }
};

/// The worked example, tet/docs/shared-state.md#worked-example-two-groups-one-health-bar, but from 1000.
void two_groups(Field& field) {
    require(field.show({Root, West, Wing, East}, 1000), "the boss starts whole");
    field.inputs(West, "hit", 1);
    require(field.show({Root, West, Wing, East}, 900), "a hit shows everywhere");

    // West and East out of the root's reach, apart.
    field.place(West, 1000);
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.inputs(West, "hit", 2);
    field.inputs(Wing, "hit", 1);
    field.inputs(East, "heal", 2);
    require(field.show({West, Wing}, 600), "the west sees its own hits");
    require(field.hp(East) == 1000 && field.hp(Root) == 900, "and no one else does");

    field.place(East, 0);
    require(field.show({Root, East}, 1000), "one heal is wasted on a whole boss");
    field.pass(10'000ms); // Until East has heard so too.

    // East comes west, and brings the hits home alone.
    field.place(East, 1000);
    require(field.show({West, Wing, East}, 700), "the hits on top of the root's answer");
    field.place(East, 0);
    require(field.show({Root, East}, 800), "the hits were first, so no heal was wasted");
    require(field.order().counted(mac(West)) == 3 && field.order().counted(mac(Wing)) == 1, "handed over by another");
    require(field.hp(West) == 700, "the west does not know");

    field.place(West, 0);
    field.place(Wing, 0);
    require(field.show({Root, West, Wing, East}, 800), "until it is back");
    require(field.held(West).writes() == 0 && field.held(East).writes() == 0, "what is counted is forgotten");
}

void reboots(Field& field) {
    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.restart(West);
    field.pass(1000ms);
    field.inputs(West, "hit", 1);
    field.restart(Root);
    field.restart(East);
    field.pass(2000ms);
    require(field.hp(Root) == 800, "a root that restarts has its values at once");
    require(field.show({Wing, East}, 800), "and answers on");
    field.place(West, 0);
    require(field.show({Root, West, Wing, East}, 600), "writes from before and after a reboot count once");

    // The last write, and a power cut on both sides at once.
    field.pass(3000ms);
    require(field.input(West, "hit"), "a last hit");
    field.restart(West);
    field.restart(Root);
    require(field.show({Root, West, Wing, East}, 500), "and one just made");
}

void pause(Field& field) {
    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    field.place(West, 0);
    require(field.show({Root, West, Wing, East}, 400), "gossip goes on in a pause");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
}

void late(Field& field) {
    field.place(Late, 0);
    require(field.show({Root, West, Wing, East, Late}, 400), "a late joiner learns the value");
    field.inputs(Late, "hit", 1);
    require(field.show({Root, West, Wing, East, Late}, 300), "and takes part");
}

/// A root that reboots alone, and among devices that stayed on: what is done after they meet counts in order.
void alone(Field& field) {
    const auto clock = [&](std::size_t i) { return field.node(i).device().clock().now(field.resident(i).local()); };
    const auto apart = [&](std::size_t i) {
        field.pass(20ms);
        return std::int64_t(clock(i)) - std::int64_t(clock(Root));
    };
    const auto games = [&](std::size_t i) { return field.node(i).device().game_time(field.resident(i).local()); };

    // The root is off for a minute while everyone is away, and starts again alone.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 900}}, local);
    });
    require(field.show({Root, West, Wing, East, Late}, 900), "the boss at 900");
    field.place(West, 1000);
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.place(Late, 3000);
    field.resident(Root).off = true;
    field.pass(60'000ms);
    field.resident(Root).off = false;
    field.restart(Root);
    require(apart(East) > 40'000 && apart(East) < 80'000, "its clock is about a minute behind");

    // A clock that cannot be right moves it not: too far ahead, or of another run.
    const auto tell = [&](std::uint64_t ahead, std::uint64_t run) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            tet::RegisterPacket packet{.state = n.device().state(), .time = n.device().clock().now(local) + ahead};
            packet.state.run = run;
            --packet.state.seq;
            n.receive(mac(East), tet::encode(packet), local);
        });
    };
    const auto run = field.node(Root).device().state().run;
    tell(13ULL * 3600 * 1000, run);
    tell(60'000, run - 1);
    require(apart(East) > 40'000, "a wrong clock is not taken");

    // West comes home, and the root hears its clock.
    const auto before = games(Root);
    field.place(West, 0);
    require(field.show({Root, West}, 900), "one comes home");
    field.pass(3000ms);
    require(std::abs(apart(East)) < 1000 && std::abs(apart(West)) < 1000, "and the root has its time");
    require(games(Root) - before < 60'000, "game time leaves out what it skipped");
    tell(60'000, run);
    require(std::abs(apart(East)) < 1000, "once only");
    field.inputs(West, "hit", 3);
    require(field.show({Root, West}, 600), "three hits at home");

    field.inputs(East, "heal", 2);
    require(field.show({East}, 1000), "then two heals away, of which the healer sees one wasted");

    for (const auto i : {Wing, East, Late})
        field.place(i, 0);

    require(field.show({Root, West, Wing, East, Late}, 800), "none was: they came after the hits");

    // Again, but only West is there when the root restarts, and it restarts too.
    for (const auto i : {Wing, East, Late})
        field.place(i, 1000.0 * static_cast<double>(i));

    field.restart(West);
    field.restart(Root);
    field.pass(5000ms);
    require(field.hp(West) == 800, "soon answered");
    field.inputs(West, "hit", 3);
    require(field.show({Root, West}, 500), "three more hits");
    field.inputs(East, "heal", 4);
    require(field.show({East}, 1000), "two wasted, as the healer sees it");

    for (const auto i : {Wing, East, Late})
        field.place(i, 0);

    require(field.show({Root, West, Wing, East, Late}, 900), "again none was");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 300}}, local);
    });
    require(field.show({Root, West, Wing, East, Late}, 300), "and it goes on");
    field.pass(3000ms);
}

/// The organizer sets and adds, whatever is heard late, and is warned of an invariant that would not hold.
void organizer(Field& field) {
    using Operation = tet::shared::Operation;
    using Parts = std::vector<tet::shared::Part>;

    const auto change = [&](const Parts& parts) {
        bool made = false;
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            try {
                n.change(parts, local);
                made = true;
            } catch (const std::invalid_argument&) {
            }
        });
        return made;
    };
    const auto warned = [&](const Parts& parts) {
        std::size_t out = 0;
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { out = n.preview(parts, local).size(); });
        return out == 1;
    };
    const auto shown = [&] { return field.node(Root).warning().find("a hundred left") != std::string::npos; };

    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.pass(1000ms);
    require(warned({{Operation::Set, 0, 50}}) && !warned({{Operation::Add, 0, -200}}) && !shown(), "a preview");

    // A hit by a device whose clock is far ahead happens when the root hears it, so a set after it overrides it.
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        std::vector<std::uint8_t> bytes(100);
        std::optional<tet::shared::Write> hit{{.device = 77, .number = 1, .when = 0xf000'0000, .event = 1,
                                               .parts = {{Operation::Add, 0, -1}}}};
        bytes.resize(*tet::shared::WriteFrame::write(
            bytes, static_cast<std::uint32_t>(n.device().state().run), [&] { return std::exchange(hit, std::nullopt); }, [](const auto&) {}));
        n.receive(77, bytes, local);
    });
    require(field.order().counted(77) == 1 && field.hp(Root) == 299, "a hit from the future");
    require(change({{Operation::Set, 0, 50}}), "a set");
    require(field.show({Root, Wing, East, Late}, 50) && field.hp(West) == 200, "shows where it is heard");
    field.pass(3000ms);
    require(shown(), "and is warned of");

    field.place(West, 0);
    require(field.show({Root, West, Wing, East, Late}, 50), "a hit from before it no longer matters");
    require(!change({{Operation::Set, 0, 1001}}) && !change({{Operation::Add, 1, 5}}) && !change({}) &&
                !change({{Operation::Raise, 0, 5}}) && !change(Parts(5, {Operation::Add, 0, 1})),
            "what is no change of the game's values is refused");

    require(change({{Operation::Add, 0, 250}}), "an add");
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 300), "counts once, also by a root that restarts");
    field.pass(3000ms);
    require(!shown(), "and the warning goes");
}

/// `package`, which has no invariants, with one over the shared value.
std::vector<std::uint8_t> with_invariant(std::vector<std::uint8_t> package) {
    const std::string code = R"(({ names: ["a hundred left"], shared: ["hp"],
        classes: [{ name: "altar", fields: [] }, { name: "boss", fields: [] }, { name: "shrine", fields: [] }],
        check: function (game) { return game.boss[0].state.hp >= 100 ? [] : [[0, false]]; } }))";
    package.resize(package.size() - 4);

    for (unsigned i = 0; i < 4; ++i)
        package.push_back(static_cast<std::uint8_t>(code.size() >> 8 * i));

    package.insert(package.end(), code.begin(), code.end());
    return package;
}

/// Everyone wanders and plays for two minutes; at the end the bar is what the hits and heals make in the order they were
/// made. Only then: a device that reboots alone, or a root, has a wrong clock, so each reboots with another in reach.
void scramble(Field& field) {
    std::mt19937 random(7);
    std::array<std::uint16_t, Count> made{};
    auto truth = field.hp(Root);

    for (std::size_t i = West; i < Count; ++i)
        made[i] = field.held(i).heard(mac(i));

    for (int step = 0; step < 240; ++step) {
        const auto i = West + random() % (Count - West);

        if (random() % 4 == 0)
            field.place(i, 1000.0 * (random() % 3));

        if (random() % 60 == 0) {
            const auto cut = random() % Count;
            field.place(cut == Root ? West : cut, 0);
            field.pass(3000ms);
            field.restart(cut);
            field.pass(3000ms);
        }

        if (field.input(i, i == East ? "heal" : "hit")) {
            ++made[i];
            truth = std::clamp(truth + (i == East ? 100 : -100), 0, 1000);
        }

        field.pass(500ms);
    }

    for (std::size_t i = West; i < Count; ++i)
        field.place(i, 0);

    field.pass(20'000ms);
    require(field.show({Root, West, Wing, East, Late}, truth), "everyone converges on what happened");

    for (std::size_t i = West; i < Count; ++i) {
        require(field.order().counted(mac(i)) == made[i] && field.held(i).heard(mac(i)) == made[i],
                "with no write lost or made up");

        for (int waited = 0; waited < 10 && field.held(i).writes(); ++waited)
            field.pass(1000ms);

        require(field.held(i).writes() == 0, "all counted");
    }

    // Records wait for shared writes, but not in a pause.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });

    for (int waited = 0; waited < 60 && !(field.agreed(West) && field.agreed(East)); ++waited)
        field.pass(1000ms);

    require(field.agreed(West) && field.agreed(East), "and the root has the events");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
}

/// The root's own event changes the value, once, also if it loses power right after.
void revive(Field& field) {
    require(!field.input(Root, "revive") || field.hp(Root) == 1000, "the dead alone are revived");

    while (field.hp(Root) > 0) {
        field.input(West, "hit");
        field.pass(1000ms);
    }

    require(field.show({Root, West, Wing, East, Late}, 0), "killed");
    require(!field.input(West, "hit"), "a dead boss is not hit");

    // Power is cut at each write of it in turn, so first at one that has the event journaled and its change not.
    for (int cut = 0; field.hp(Root) == 0; ++cut) {
        require(cut < 20, "revived");
        field.resident(Root).journal.writes_until_failure = cut;
        field.input(Root, "revive");
        field.resident(Root).journal.writes_until_failure = -1;
        field.restart(Root);
        field.pass(500ms);
    }

    require(field.show({Root, West, Wing, East, Late}, 1000), "everywhere");
    field.pass(3000ms);
    field.inputs(West, "hit", 1);
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 900), "and once");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: shared_schwi_tests <bayou-js-dir>");
    Field field(with_invariant(read_package(argv[1], "raid-boss")));
    two_groups(field);
    reboots(field);
    pause(field);
    late(field);
    organizer(field);
    alone(field);
    scramble(field);
    revive(field);
    std::cout << "Shared values over the radio passed\n";
}
