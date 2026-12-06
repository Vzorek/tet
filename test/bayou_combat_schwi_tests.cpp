#include "bricks/tet/bayou/delta.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "game.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace {
namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
using namespace bricks::tet::test;

// Root, player A, player B, spectator. Codes/roster are compiled, never negotiated.
constexpr bayou::Epoch<4> epoch{.epoch = 44, .members = {1, 2, 3, 4}, .authority = 0};
constexpr auto application = bayou::game_application<generated::game>();
using State = decltype(generated::game.initial);
using Replica = bayou::Replica<State, std::array<std::uint8_t, 1>, 4, 16>;
using Journal = bayou::NativeJournal<4, 1, 2048>;
using Scheduler = bayou::DeltaScheduler<4, 1, 3>;
using Codec = bayou::PacketCodec<4, 1>;
constexpr bayou::DeltaTiming timing{.minimum_ms = 3, .heartbeat_ms = 25, .jitter_ms = 1};
constexpr bayou::OperationId environment_id{.origin = 0, .sequence = 1};
constexpr bayou::OperationId attack_id{.origin = 1, .sequence = 1};
static_assert(sizeof(Replica) + sizeof(Journal) + sizeof(Scheduler) + sizeof(bricks::chronicler::Chronicler) +
                  Scheduler::max_packet_bytes <
              60 * 1024);
static_assert(Scheduler::max_packet_bytes <= Router::max_payload_size);
static_assert(Scheduler::max_packet_bytes <= bayou::max_datagram_bytes);

std::uint32_t value(const State& state, std::uint32_t field) {
    return static_cast<std::uint32_t>(generated::field_value(state, field));
}

// Local presentation only: no clock-dependent replay, extra writes or radio
// packets. Canonical health gates input immediately, even during this animation.
struct HealthDisplay {
    std::uint32_t hp = 100;
    std::uint32_t target = 100;
    std::uint32_t start_hp = 100;
    std::optional<std::uint32_t> started;

    void observe(std::uint32_t health, std::uint32_t now, bool catch_up) {
        require(health <= target, "this game never resurrects a player");
        if (health == target)
            return;

        target = health;
        if (catch_up) {
            start_hp = hp;
            started = now;
        } else {
            hp = target;
            started.reset();
        }
    }

    void tick(std::uint32_t now) {
        if (!started)
            return;

        const auto steps = std::min<std::uint32_t>((now - *started) / 250, 4);
        hp = std::max(target, start_hp - std::min(start_hp, steps * 25));
    }
};

struct Poll {};
struct Play {
    std::uint32_t code;
    bool accepted = true;
};
struct Seal {
    std::uint32_t timestamp;
};
struct Checkpoint {};
struct Restart {};
struct Commit {
    bayou::OperationId expected;
};

struct Resident {
    using Chronicler = bricks::chronicler::Chronicler;
    bayou::Origin origin;
    esp_partition_t flash{8 * 4096};
    std::optional<Chronicler> storage;
    std::optional<Journal> journal;
    std::optional<Replica> replica;
    Scheduler scheduler;
    SchwiTransport transport;
    Router router;
    HealthDisplay display_a;
    bool online = true;
    bool impaired = false;
    bool b_seen_dead = false;
    std::uint32_t now = 0;
    std::optional<std::uint32_t> learned_environment;
    std::uint32_t display_on_discovery = 100;
    std::size_t arrivals = 0;
    std::size_t duplicate_records = 0;
    std::size_t dropped = 0;
    std::size_t peak_datagram = 0;

    explicit Resident(bayou::Origin index)
        : origin(index), scheduler(epoch.epoch, origin, timing, application.resolve_stable), transport(address(origin)),
          router(transport) {
        restart();
        router.register_callback([this](Packet packet) { receive(packet); });
        transport.register_callback([this](Packet packet) {
            if (online)
                router.handle_packet(packet);
        });
    }

    static SchwiAddress address(bayou::Origin index) {
        return {.value = static_cast<std::uint8_t>(epoch.members[index])};
    }

    void bind(schwi::Context& context) {
        transport.bind(context);
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    void restart() {
        replica.reset();
        journal.reset();
        storage.reset();
        storage.emplace(Chronicler::load_or_create(&flash, 1, false));
        journal.emplace(*storage, epoch.epoch);
        replica.emplace(epoch, origin, application, generated::targets,
                        bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 20},
                        &Journal::persist, &*journal);
        require(replica->valid() && journal->recover(*replica), "combat journal recovery succeeds");
        scheduler = Scheduler(epoch.epoch, origin, timing, application.resolve_stable);
        for (bayou::Origin peer = 0; peer < 4; ++peer)
            if (peer != origin)
                require(scheduler.observe(peer), "compiled peer accepted");

        // Animation is not durable game state. Boot displays recovered truth.
        display_a = {};
        display_a.observe(value(replica->view(), generated::field_aHealth), now, false);
        observe();
    }

    void observe() {
        const auto& state = replica->view();
        const auto b_hp = value(state, generated::field_bHealth);
        require(!b_seen_dead || b_hp == 0, "B must never resurrect, even between deliveries or replay steps");
        b_seen_dead = b_seen_dead || b_hp == 0;
        const bool knows_environment = replica->operation(environment_id) != nullptr;
        if (knows_environment && !learned_environment)
            learned_environment = now;

        display_a.observe(value(state, generated::field_aHealth), now, origin == 1 && knows_environment);
        if (learned_environment == now)
            display_on_discovery = display_a.hp;

        display_a.tick(now);
    }

    void handle(const Poll&) {
        observe();
        if (!online)
            return;

        std::array<std::uint8_t, Scheduler::max_packet_bytes> scratch{};
        const auto packet = scheduler.poll(*replica, now, scratch);
        if (!packet)
            return;

        peak_datagram = std::max(peak_datagram, packet->bytes);
        const auto data = std::span(scratch).first(packet->bytes);
        require(Codec(epoch.epoch, application.resolve_stable).decode(data).has_value(),
                "one complete binary datagram");
        router.send(
            {.source = {}, .target = address(packet->peer), .source_seq = 0, .payload = {data.begin(), data.end()}}, 0);
    }

    void receive(const Packet& packet) {
        if (!online)
            return;

        const auto peer = static_cast<bayou::Origin>(packet.source.value - 1);
        require(peer < 4 && peer != origin, "known radio source");
        ++arrivals;
        if (impaired && arrivals % 5 == 0) {
            ++dropped;
            return;
        }

        const auto decoded = Codec(epoch.epoch, application.resolve_stable).decode(packet.payload);
        require(decoded.has_value(), "packet fits the native codec");
        if (const auto* operation = std::get_if<Codec::Record>(&*decoded);
            operation && replica->operation(operation->id))
            ++duplicate_records;

        scheduler.receive(*replica, peer, now, packet.payload);
        observe();
        if (impaired) {
            // Repeat at the application transport boundary; Flood must not hide
            // the retry from native operation/commit deduplication.
            scheduler.receive(*replica, peer, now, packet.payload);
            if (std::holds_alternative<Codec::Record>(*decoded))
                ++duplicate_records;

            observe();
        }
    }

    void handle(const Play& event) {
        // Trusted game ingress identifies the actor. A remote, already accepted
        // hit uses receive(), not this check: replay must retain its victim.
        const bool actor = (origin == 0 && event.code == generated::operation_environmentA) ||
                           (origin == 1 && event.code == generated::operation_killB) ||
                           (origin == 2 && event.code == generated::operation_killA);
        const auto before = replica->progress();
        const auto count = replica->retained_operations();
        const bool allowed = actor && generated::game.check(replica->view(), event.code);
        require(allowed == event.accepted, "game admission checks the actor and current canonical health");
        if (allowed) {
            require(replica->submit({event.code}, now) == bayou::Result::Applied, "game action durably accepted");
        } else {
            require(replica->progress() == before && replica->retained_operations() == count,
                    "refused input allocates no operation or causal sequence");
        }

        observe();
    }

    void handle(const Seal& event) {
        require(replica->seal(event.timestamp, now) == bayou::Result::Applied, "seal accepted");
    }

    void handle(const Checkpoint&) {
        require(journal->checkpoint(*replica) == bayou::WriteResult::Accepted, "combat checkpoint fits");
    }

    void handle(const Restart&) {
        restart();
    }

    void handle(const Commit& event) {
        bayou::Commit record;
        require(replica->commit(now, &record) == bayou::Result::Applied && record.id == event.expected,
                "root commits the expected immutable prefix entry");
        observe();
    }
};

template <class Event> auto on_resident() {
    return schwi::on<Event>([](schwi::Context& context, std::unique_ptr<Resident>& resident, const Event& event) {
        resident->bind(context);
        resident->handle(event);
    });
}

class Field {
    using Handle = schwi::TypedDeviceHandle<std::unique_ptr<Resident>>;
    schwi::Simulation simulation;
    std::vector<Handle> nodes;

  public:
    Field(std::chrono::milliseconds delay, bool reverse, bool impaired)
        : simulation({.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                .reachability_threshold = -36.0,
                                .delivery_delay = delay}}) {
        const auto device = simulation.add_device_class(
            [next = bayou::Origin{0}]() mutable { return std::make_unique<Resident>(next++); }, on_resident<Poll>(),
            on_resident<Play>(), on_resident<Seal>(), on_resident<Checkpoint>(), on_resident<Restart>(),
            on_resident<Commit>(),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& context, std::unique_ptr<Resident>& resident, const schwi::PacketReceived& event) {
                    resident->bind(context);
                    resident->transport.handle_radio_receive(event.payload);
                }));
        for (auto index = 0; index < 4; ++index) {
            nodes.push_back(simulation.add_device(device));
            resident(index).impaired = impaired;
        }

        partition(true);
        for (std::uint32_t now = 0; now <= 2400; ++now)
            for (std::size_t i = 0; i < 4; ++i)
                at(now, reverse ? 3 - i : i, Poll{});
    }

    template <class Event> void at(std::uint32_t time, std::size_t node, Event event) {
        simulation.at(std::chrono::milliseconds(time), nodes[node], std::move(event));
    }

    void run(std::uint32_t time) {
        simulation.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds(time)});
    }

    Resident& resident(std::size_t index) {
        return *simulation.state(nodes[index]);
    }

    void partition(bool disconnected) {
        simulation.set_position(nodes[0], {.x = 0.0, .y = 0.0});
        simulation.set_position(nodes[3], {.x = 1.0, .y = 0.0});
        simulation.set_position(nodes[1], {.x = disconnected ? 50.0 : 2.0, .y = 0.0});
        simulation.set_position(nodes[2], {.x = disconnected ? 51.0 : 3.0, .y = 0.0});
    }

    bool converged(std::uint32_t committed) {
        for (std::size_t i = 0; i < 4; ++i) {
            const auto& replica = *resident(i).replica;
            if (replica.progress().committed != committed || replica.retained_operations() != 2 ||
                value(replica.view(), generated::field_aHealth) != 0 ||
                value(replica.view(), generated::field_bHealth) != 0 ||
                value(replica.view(), generated::field_reconciledKills) != 1)
                return false;
        }

        return true;
    }
};

void partitioned_combat(bool late, std::chrono::milliseconds delay, bool reverse, bool impaired) {
    Field field(delay, reverse, impaired);
    auto& root = field.resident(0);
    auto& a = field.resident(1);
    auto& b = field.resident(2);
    if (late)
        field.at(1, 0, Seal{.timestamp = 8});

    // Time stands in for the out-of-scope real-world environmental trigger.
    field.at(10, 0, Play{.code = generated::operation_environmentA});
    field.at(35, 0, Commit{.expected = environment_id});
    field.run(50);
    require(value(root.replica->committed_view(), generated::field_aHealth) == 0, "A was already dead at root");
    require(value(a.replica->view(), generated::field_aHealth) == 100 &&
                value(b.replica->view(), generated::field_aHealth) == 100,
            "partition hides the environment from A and B");

    field.at(60, 1, Play{.code = generated::operation_killB});
    field.run(90);
    for (auto* player : {&a, &b}) {
        require(value(player->replica->view(), generated::field_bHealth) == 0, "A really kills B during local play");
        require(value(player->replica->view(), generated::field_aHealth) == 100, "A is still apparently alive");
    }

    const auto attack = *a.replica->operation(attack_id);
    require(attack.dependencies[0] == 0 && !a.replica->stable_has(attack_id),
            "attack knew no environmental event and has no fabricated permanent authorization");
    require((attack.timestamp < root.replica->operation(environment_id)->timestamp) == late,
            "exercise both late reconciliation and failed-precondition reconciliation");
    field.at(91, 1, Checkpoint{});
    field.at(92, 1, Restart{});
    field.run(95);
    require(*a.replica->operation(attack_id) == attack && a.display_a.hp == 100,
            "offline restart preserves accepted attack identity without learning the environment");

    field.partition(false);
    std::uint32_t now = 95;
    while (!field.converged(1) && now < 500)
        field.run(++now);

    require(field.converged(1), "all four replicas preserve B's death while catching up to environmental truth");
    require(a.learned_environment && a.display_on_discovery == 100, "A begins catch-up from its prior visible health");
    const auto learned = *a.learned_environment;
    require(now < learned + 249, "radio converges before the first catch-up tick");
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& replica = *field.resident(i).replica;
        require(replica.committed_id(0) == environment_id && replica.committed_view() == root.replica->committed_view(),
                "receipt of the attack cannot rewrite the environmental committed prefix");
        require(value(replica.committed_view(), generated::field_bHealth) == 100,
                "B's retained death is still tentative before commitment");
    }

    field.at(now + 1, 1, Play{.code = generated::operation_killB, .accepted = false});
    field.at(now + 1, 2, Play{.code = generated::operation_killA, .accepted = false});
    field.run(learned + 249);
    require(a.display_a.hp == 100, "no damage animation before 250 ms, despite input already being disabled");
    for (std::uint32_t tick = 1; tick <= 4; ++tick) {
        field.run(learned + tick * 250);
        require(a.display_a.hp == 100 - tick * 25, "A catches up by 25 HP each 250 ms");
        require(field.converged(1), "display ticks neither resurrect B nor append replication operations");
    }

    now = learned + 1001;
    field.at(now, 0, Commit{.expected = attack_id});
    field.run(now);
    while (!field.converged(2) && now < 2000)
        field.run(++now);

    require(field.converged(2), "late/invalidated attack commits after environment with both players dead");
    std::array<bayou::Progress<4>, 4> saved_progress{};
    std::array<State, 4> saved_state{};
    std::size_t duplicates = 0, dropped = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        auto& resident = field.resident(i);
        require(resident.replica->committed_id(0) == environment_id && resident.replica->committed_id(1) == attack_id,
                "same immutable prefix at every replica");
        require(resident.replica->committed_view() == resident.replica->view(), "all final effects are committed");
        require(*resident.replica->operation(attack_id) == attack, "reconciliation does not replace attack identity");
        require(resident.peak_datagram > 0 && resident.peak_datagram <= bayou::max_datagram_bytes, "no fragmentation");
        duplicates += resident.duplicate_records;
        dropped += resident.dropped;
        saved_progress[i] = resident.replica->progress();
        saved_state[i] = resident.replica->view();
        resident.online = false;
        field.at(now + 1, i, Checkpoint{});
        field.at(now + 2, i, Restart{});
    }

    if (impaired)
        require(duplicates > 0 && dropped > 0, "loss and duplicate deliveries were actually exercised");

    field.run(now + 20);
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& resident = field.resident(i);
        require(resident.replica->view() == saved_state[i] && resident.replica->progress() == saved_progress[i] &&
                    *resident.replica->operation(attack_id) == attack && resident.display_a.hp == 0,
                "every resident recovers both deaths and attack identity from Chronicler without radio repair");
    }
}

void healthy_duel(bool b_attacks) {
    Field field(2ms, false, false);
    const auto attacker = b_attacks ? 2 : 1;
    const auto victim = b_attacks ? 1 : 2;
    const auto attack = b_attacks ? generated::operation_killA : generated::operation_killB;
    const auto retaliation = b_attacks ? generated::operation_killB : generated::operation_killA;
    field.at(10, attacker, Play{.code = attack});
    field.run(60);
    for (auto index : {1, 2}) {
        const auto& replica = *field.resident(index).replica;
        require(value(replica.view(), b_attacks ? generated::field_aHealth : generated::field_bHealth) == 0 &&
                    value(replica.view(), b_attacks ? generated::field_bHealth : generated::field_aHealth) == 100 &&
                    value(replica.view(), generated::field_reconciledKills) == 0,
                "either living player can kill the other");
    }

    field.at(61, victim, Play{.code = retaliation, .accepted = false});
    field.at(61, attacker, Play{.code = retaliation, .accepted = false}); // cannot impersonate the other actor
    field.run(65);
}

void dead_attacker_with_live_target() {
    Field field(2ms, false, false);
    field.at(10, 0, Play{.code = generated::operation_environmentA});
    field.at(35, 0, Commit{.expected = environment_id});
    field.run(50);
    field.partition(false);
    auto& a = field.resident(1);
    std::uint32_t now = 50;
    while (!a.learned_environment && now < 200)
        field.run(++now);

    require(a.learned_environment && value(a.replica->view(), generated::field_aHealth) == 0 &&
                value(a.replica->view(), generated::field_bHealth) == 100 && a.display_a.hp == 100,
            "control isolates a dead attacker with an apparently healthy display and a live victim");
    // Unlike the main scenario, B is still alive: target underflow cannot mask
    // incorrectly using animated rather than canonical attacker health.
    field.at(now + 1, 1, Play{.code = generated::operation_killB, .accepted = false});
    field.run(now + 2);
    require(value(a.replica->view(), generated::field_bHealth) == 100 && a.replica->retained_operations() == 1 &&
                a.replica->progress().received[1] == 0,
            "canonical death prevents a new kill while the health display still shows 100");
}

} // namespace

int main() {
    healthy_duel(false);
    healthy_duel(true);
    dead_attacker_with_live_target();
    for (bool late : {false, true}) {
        partitioned_combat(late, 2ms, false, false);
        partitioned_combat(late, 7ms, true, true);
    }
}
