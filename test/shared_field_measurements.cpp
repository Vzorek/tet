// Shared values (docs/full-root.md) measured as built: 50 and 100 devices that play raid-boss through `Node`, one
// write each per 30 s, over ns-3's ESP-NOW MAC and PHY (carrier sense, collisions, hidden terminals, fading). With
// `roll-call`, each device changes its own value that `all` counts instead, testing the count each time.
//
// Usage: shared_field_measurements <bayou-js-dir> dense|spread <devices> <seed> [roll-call]
//   dense   everyone in 10 m: the root on, off for 5 minutes, back, and nothing happening
//   spread  a 40 m square, several hops: together, then half of them out of reach for 2 minutes, and back
// One run a process, as ns-3 allows no more. Each phase prints one line.
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include "bricks/schwi/ns3_radio.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
using namespace tet::test;
using Ms = std::chrono::milliseconds;

constexpr std::size_t root = 0;
constexpr std::uint64_t write_ms = 30'000;
constexpr std::size_t max_queued = 32; ///< As the firmware's `max_queued_packets`.

/// The firmware's headers are 15 bytes longer than the test transport's; frames are padded to its airtime.
constexpr std::size_t header_pad = (16 + 7) - (6 + 2);

/// Whether the devices play roll-call, which counts them, rather than raid-boss.
bool counting = false;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

/// What went on air of one kind of frame.
struct Sent {
    std::size_t own = 0, repeated = 0;
    double us = 0;
};

/// Frames on air of every device, by kind.
std::map<std::string, Sent> air;

std::string kind(std::uint8_t tag) {
    switch (tag) {
    case 0xc1: return "records";
    case 0xc2: return "acks";
    case 0xc8: return "writes";
    case 0xc9: return "answers";
    case 0xca: return "digests";
    default: return "other";
    }
}

/// Schwi's transport with the firmware's frame sizes, counting what goes on air.
class AirTransport {
  public:
    using Address = SchwiAddress;
    /// With the padding and Schwi's 6 bytes, ESP-NOW's 1,470.
    static constexpr std::size_t max_payload_size = 1470 - 6 - header_pad;

    explicit AirTransport(Address self) : m_radio(self) {}

    static constexpr Address broadcast_address() {
        return SchwiTransport::broadcast_address();
    }

    Address my_address() const {
        return m_radio.my_address();
    }

    void bind(schwi::Context& ctx) {
        m_radio.bind(ctx);
    }

    void send(Packet packet) {
        // Flood's header: the TTL, then the origin.
        auto& sent = air[kind(packet.payload.size() > 2 ? packet.payload[2] : 0)];
        ++(packet.payload[1] == my_address().value ? sent.own : sent.repeated);
        sent.us += air_us(packet.payload.size() - 2);
        packet.payload.resize(packet.payload.size() + header_pad);
        m_radio.send(std::move(packet));
    }

    void register_callback(bricks::disnet::TransportReceiveCallback<Address> callback) {
        m_radio.register_callback(std::move(callback));
    }

    void handle_radio_receive(std::vector<std::byte> payload, std::optional<std::int8_t> rssi) const {
        if (payload.size() < header_pad)
            return;

        payload.resize(payload.size() - header_pad);
        m_radio.handle_radio_receive(payload, rssi);
    }

  private:
    SchwiTransport m_radio;
};

using Flood = bricks::disnet::Flood<AirTransport>;

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    Ms booted{0}, now{0};
    bool off = true;
    esp_partition_t journal{128 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    AirTransport transport;
    std::unique_ptr<Flood> router;
    std::unique_ptr<tet::test::Node> node;
    std::vector<std::pair<std::vector<std::byte>, std::optional<std::int8_t>>> inbox;
    std::uint64_t next_write = 0; ///< In simulation time.

    Resident(std::size_t i, std::uint64_t seed)
        : index(i), skew(1000 + 33'333 * i), random(seed * 1000 + i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    void boot() {
        node.reset();
        router = std::make_unique<Flood>(transport, Flood::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", index == root ? "game" : counting ? "member" : index % 2 ? "altar" : "shrine",
            Flood::max_payload_size,
            index == root, [this] { return random(); }, tet::RootType::Full);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 1); };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
        });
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

double percentile(std::vector<double> values, double p) {
    if (values.empty())
        return NAN;

    std::ranges::sort(values);
    return values[static_cast<std::size_t>(p * static_cast<double>(values.size() - 1))];
}

/// A write on its way to everyone.
struct Write {
    std::size_t device;
    std::uint16_t number;
    Ms made;
    std::vector<bool> has; ///< By device; the root once it counted it.
    std::size_t lacking;
};

struct Field {
    std::size_t count;
    schwi::Simulation sim;
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::vector<std::chrono::microseconds> phase; ///< When in each 20 ms a device's loop runs.
    std::vector<schwi::Position> positions;
    std::mt19937_64 random;
    Ms now{0};
    std::uint16_t setup = 1;
    bool writing = false;
    std::vector<Write> writes;             ///< Those not everyone has yet.
    std::size_t made = 0;                  ///< In this phase,
    std::vector<double> reached, counted;  ///< seconds until a device has a write, and until the root counts it,
    std::size_t received = 0, dropped = 0; ///< and frames.

    Field(const std::vector<std::uint8_t>& package, std::size_t devices, double side, std::uint64_t seed)
        : count(devices), sim({.seed = seed,
                               // The fit of the research: boards reach 5-15 m.
                               .radio_backend_factory = schwi::ns3_radio({.tx_power_dbm = 20,
                                                                          .rng_run = seed,
                                                                          .path_loss_exponent = 4.7,
                                                                          .fading_m = 1.0}),
                               .record = schwi::Config::Record::Off}),
          random(seed) {
        const auto type = sim.add_device_class(
            [seed, index = std::size_t{0}]() mutable {
                return State{.resident = std::make_unique<Resident>(index++, seed)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    auto& resident = *state.resident;
                    bind(ctx, resident);

                    if (resident.off)
                        return;

                    ++received;

                    if (resident.inbox.size() < max_queued)
                        resident.inbox.emplace_back(event.payload, static_cast<std::int8_t>(std::lround(event.rssi)));
                    else
                        ++dropped;
                }));
        const auto index = tet::decode_package_index(package);
        tet::Setup plan{.number = 1, .name = counting ? "roll-call" : "raid-boss", .game = index.name};

        // Of 1 hit point each, so that the boss never dies.
        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 1});

        std::uniform_real_distribution<> at(0, side);

        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(sim.add_device(type));
            positions.push_back({at(random), at(random)});
            sim.set_position(nodes[i], positions[i]);
            phase.emplace_back(1 + random() % 20'000);
            node(i).library().put(package);
        }

        node(root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<Ms>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    const tet::shared::Held* held(std::size_t i) {
        const auto* session = node(i).partial();
        return session && session->local() ? session->local()->shared() : nullptr;
    }

    const tet::shared::Order* order() {
        const auto* run = resident(root).off ? nullptr : node(root).partial();
        return session && session->root() ? session->root()->order() : nullptr;
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> what) {
        now += 1ms;
        sim.at(now, nodes[i], Act{.run = [&](std::uint64_t local) { what(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
        now += 19ms;
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void loop(std::size_t i, std::uint64_t local) {
        auto& resident = this->resident(i);

        if (resident.off)
            return;

        for (auto& [frame, rssi] : std::exchange(resident.inbox, {}))
            resident.transport.handle_radio_receive(std::move(frame), rssi);

        resident.node->poll(local);
        const auto at = static_cast<std::uint64_t>(now.count());

        if (i == root || !writing || at < resident.next_write)
            return;

        resident.next_write = at + write_ms;
        resident.node->input(counting ? (up[i] ? "sit" : "rise") : i % 2 ? "hit" : "heal", local);
        up[i] = !up[i];
        const auto number = held(i)->heard(mac(i));

        if (number == 0 || (last.contains(i) && last[i] == number))
            return;

        last[i] = number;
        ++made;
        writes.push_back({.device = i, .number = number, .made = now, .has = std::vector<bool>(count), .lacking = count - 1});
        writes.back().has[i] = true;
    }

    std::map<std::size_t, std::uint16_t> last; ///< Each device's last write.
    std::map<std::size_t, bool> up;            ///< In roll-call, whether a device is up.

    void pass(Ms duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < count; ++i)
                sim.at(schwi::Simulation::TimePoint{now + phase[i]}, nodes[i],
                       Act{.run = [this, i](std::uint64_t local) { loop(i, local); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
            watch();
        }
    }

    void watch() {
        const auto* at_root = order();

        for (auto& write : writes) {
            for (std::size_t i = 0; i < count; ++i) {
                if (write.has[i] || (i == root && !at_root))
                    continue;

                const auto heard = i == root ? at_root->counted(mac(write.device)) : held(i)->heard(mac(write.device));

                if (heard < write.number)
                    continue;

                write.has[i] = true;
                --write.lacking;
                (i == root ? counted : reached).push_back(static_cast<double>((now + 20ms - write.made).count()) / 1000);
            }
        }

        std::erase_if(writes, [](const Write& write) { return write.lacking == 0; });
    }

    /// Whether everyone has the root's last answer, which counts every write.
    bool agreed() {
        const auto* at_root = order();

        if (!at_root)
            return false;

        for (std::size_t i = 1; i < count; ++i) {
            if (!held(i) || held(i)->number() != at_root->number() || held(i)->writes() != 0 ||
                (last.contains(i) && at_root->counted(mac(i)) != last[i]))
                return false;
        }

        return !counting || counts_agree();
    }

    /// Whether every device counts as many up as the root.
    bool counts_agree() {
        auto* at_root = const_cast<tet::shared::Order*>(order());

        for (std::size_t i = 1; i < count; ++i) {
            if (held(i)->count(0) != at_root->work_out(0))
                return false;
        }

        return true;
    }

    /// Passes time until everyone agrees; the seconds it took, -1 for over 3 minutes.
    double agree() {
        const auto from = now;

        while (!agreed() && now < from + 180s)
            pass(100ms);

        return agreed() ? static_cast<double>((now - from).count()) / 1000 : -1;
    }

    std::size_t behind() {
        std::size_t out = 0;

        for (std::size_t i = 1; i < count; ++i)
            out += node(i).partial()->records().made() - node(i).partial()->records().acked();

        return out;
    }

    /// Runs `duration` and prints what it cost.
    void measure(const char* name, Ms duration) {
        air.clear();
        made = received = dropped = 0;
        reached.clear();
        counted.clear();
        const auto root_flash = resident(root).journal.bytes_written, flash = resident(1).journal.bytes_written;
        pass(duration);

        const auto seconds = static_cast<double>(duration.count()) / 1000;
        const auto hourly = [&](std::size_t before, std::size_t i) {
            return static_cast<double>(resident(i).journal.bytes_written - before) * 3.6 / seconds;
        };
        Sent all;
        std::size_t frames = 0, lacking = 0;

        for (const auto& [_, sent] : air) {
            frames += sent.own + sent.repeated;
            all.us += sent.us;
        }

        for (const auto& write : writes)
            lacking += write.lacking;

        std::printf("%s: air %.0f %%, frames/s %.0f, heard %.0f %%, dropped %zu | made %zu, reached s p50 %.2f p90 %.2f "
                    "p99 %.2f max %.1f, lacking %zu | root counted s p50 %.2f p90 %.2f max %.1f | records behind %zu | "
                    "flash KB/h root %.0f device %.1f |",
                    name, all.us / seconds / 1e4, static_cast<double>(frames) / seconds,
                    100.0 * static_cast<double>(received) / static_cast<double>(frames * (count - 1)), dropped, made,
                    percentile(reached, .5), percentile(reached, .9), percentile(reached, .99), percentile(reached, 1),
                    lacking, percentile(counted, .5), percentile(counted, .9), percentile(counted, 1), behind(),
                    hourly(root_flash, root), hourly(flash, 1));

        for (const auto& [kind, sent] : air)
            std::printf(" %s %.1f+%.0f/s %.1f%%", kind.c_str(), static_cast<double>(sent.own) / seconds,
                        static_cast<double>(sent.repeated) / seconds, sent.us / seconds / 1e4);

        std::printf("\n");
        std::fflush(stdout);
    }

    /// Everyone joins and plays.
    void begin() {
        for (std::size_t i = 0; i < count; ++i) {
            resident(i).off = false;
            pass(20ms * (random() % 3)); // Not in step.
        }

        act(root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        const auto from = now;
        const auto ready = [&] {
            for (std::size_t i = 1; i < count; ++i) {
                if (!held(i) || !node(root).device().state().member(mac(i)))
                    return false;
            }

            return true;
        };

        while (!ready() && now < from + 300s)
            pass(100ms);

        require(ready(), "everyone joins");
        std::printf("joined: %.1f s\n", static_cast<double>((now - from).count()) / 1000);
        act(root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(10s);
        play(true);
        pass(30s);
    }

    void play(bool on) {
        writing = on;

        for (std::size_t i = 1; i < count; ++i)
            resident(i).next_write = static_cast<std::uint64_t>(now.count()) + random() % write_ms;
    }

    /// No more writes, until everyone agrees.
    void settle(const char* name) {
        play(false);
        const auto took = agree();
        std::printf("%s: all agree after %.1f s", name, took);

        if (const auto* at_root = order(); counting && at_root)
            std::printf(", on %d up; the root's table %zu entries, %zu KB", const_cast<tet::shared::Order*>(at_root)->work_out(0),
                        at_root->entries(), at_root->entries() * sizeof(tet::shared::Entry) / 1024);

        std::printf("\n");
        std::fflush(stdout);
    }
};

void dense(Field& field) {
    field.begin();
    field.measure("root on", 120s);

    field.resident(root).off = true;
    field.measure("root off", 150s);
    field.measure("still off", 150s);

    field.act(root, [&](tet::test::Node&, std::uint64_t) {
        auto& resident = field.resident(root);
        resident.booted = resident.now;
        resident.skew = 0;
        resident.inbox.clear();
        resident.boot();
        resident.off = false;
    });
    field.settle("root back");
    field.act(root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.play(true);
    field.measure("first minute after", 60s);
    field.play(false);
    field.pass(30s);
    field.measure("quiet", 60s);
}

void spread(Field& field) {
    field.begin();
    field.measure("together", 120s);

    for (std::size_t i = 1; i < field.count; ++i) {
        if (field.positions[i].x > 20)
            field.sim.set_position(field.nodes[i], {field.positions[i].x + 1000, field.positions[i].y});
    }

    field.measure("apart", 120s);

    for (std::size_t i = 1; i < field.count; ++i)
        field.sim.set_position(field.nodes[i], field.positions[i]);

    field.settle("met");
    field.play(true);
    field.measure("first minute after", 60s);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 5 || (argc == 6 && std::string(argv[5]) == "roll-call"),
            "usage: shared_field_measurements <bayou-js-dir> dense|spread <devices> <seed> [roll-call]");
    const std::string layout = argv[2];
    const bool near = layout == "dense";
    counting = argc == 6;
    const auto package = read_package(argv[1], counting ? "roll-call" : "raid-boss");
    Field field(package, std::stoul(argv[3]), near ? 10 : 40, std::stoull(argv[4]));
    std::printf("%s, %s devices, seed %s\n", argv[2], argv[3], argv[4]);
    near ? dense(field) : spread(field);
}
