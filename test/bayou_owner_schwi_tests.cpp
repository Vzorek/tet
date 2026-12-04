#include "bricks/tet/bayou/evidence.hpp"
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
namespace player = tet_generated_game::class_player;
namespace incoming = player::captures_hit;
using namespace bricks::tet::test;
using Chronicler = bricks::chronicler::Chronicler;
using Payload = player::EventPayload;
constexpr std::size_t operation_capacity = 12;
using Replica = bayou::Replica<player::GameDefinition::State, Payload, 2, operation_capacity>;
using Journal = bayou::NativeJournal<2, player::event_payload_words, 1024, player::setup_word_count>;
using Link = bayou::OwnerLink<player::event_payload_words>;
using Codec = bayou::PacketCodec<2, player::event_payload_words>;
using Envelope = bayou::LinkEnvelope<>;
constexpr std::uint8_t root = 1, a = 2, b = 3, c = 4;
constexpr std::uint32_t run_epoch = 92;
constexpr std::size_t flash_bytes = 6 * 4096;
constexpr std::uint32_t interval = 3;
constexpr std::uint32_t initial_shot_retry = 12;
constexpr std::uint32_t maximum_shot_retry = 192;
static_assert(initial_shot_retry >= interval && maximum_shot_retry % initial_shot_retry == 0);
constexpr std::size_t radio_headers = 4 + sizeof(std::uint32_t);
constexpr bayou::OperationId storm_id{.origin = 0, .sequence = 1};
constexpr bayou::OperationId first_owner_event{.origin = 1, .sequence = 1};
constexpr std::uint8_t shot_tag = 0x67;
constexpr std::uint8_t load_tag = 0x68;
struct Shot {
    static constexpr std::size_t bytes = 1 + 4 * sizeof(std::uint32_t);
    std::uint32_t target;
    std::uint32_t damage;
    std::uint32_t sequence;

    static std::uint32_t read(std::span<const std::uint8_t, 4> input) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < input.size(); ++i)
            value |= std::uint32_t{input[i]} << (8 * i);

        return value;
    }

    std::array<std::uint8_t, bytes> encode() const {
        std::array<std::uint8_t, bytes> output{shot_tag};
        const std::array words{run_epoch, target, damage, sequence};
        for (std::size_t j = 0; j < words.size(); ++j)
            for (std::size_t i = 0; i < sizeof(std::uint32_t); ++i)
                output[1 + j * sizeof(std::uint32_t) + i] = static_cast<std::uint8_t>(words[j] >> (8 * i));

        return output;
    }

    static std::optional<Shot> decode(std::span<const std::uint8_t> input) {
        if (input.size() != bytes || input.front() != shot_tag || read(input.subspan<1, 4>()) != run_epoch)
            return std::nullopt;

        return Shot{.target = read(input.subspan<5, 4>()),
                    .damage = read(input.subspan<9, 4>()),
                    .sequence = read(input.subspan<13, 4>())};
    }
};
constexpr auto application = player::bootstrap_application();

static_assert(Link::max_packet_bytes <= Router::max_payload_size);
static_assert(bayou::link_transport_header_bytes >= SchwiTransport::max_payload_size - Router::max_payload_size);
static_assert(Shot::bytes + radio_headers <= bayou::link_frame_bytes);
static_assert(Link::max_packet_bytes + radio_headers <= 192);

struct History {
    bayou::Epoch<2> epoch;
    bayou::Origin local;
    esp_partition_t flash{flash_bytes};
    std::optional<Chronicler> storage;
    std::optional<Journal> journal;
    std::optional<Replica> replica;
    Link link;
    std::size_t setup_resolutions = 0;

    static Link scheduler(bayou::Epoch<2> epoch, bayou::Origin local) {
        return Link(epoch, local, player::class_code, {.minimum_ms = interval, .heartbeat_ms = 25, .jitter_ms = 1},
                    application.resolve_stable);
    }

    History(std::uint8_t resident, std::uint8_t owner)
        : epoch{.epoch = run_epoch, .members = {root, owner}, .authority = 0}, local(resident == root ? 0 : 1),
          link(scheduler(epoch, local)) {
        restart();
    }

    void restart() {
        replica.reset();
        journal.reset();
        storage.reset();
        storage.emplace(Chronicler::load_or_create(&flash, 1, false));
        journal.emplace(*storage, epoch.epoch);
        replica.emplace(epoch, local, application, player::targets,
                        bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0},
                        &Journal::persist, &*journal);
        require(replica->valid() &&
                    journal->recover(
                        *replica,
                        [&](auto words) {
                            ++setup_resolutions;
                            const std::array row{bayou::SetupEntry{.key = 1, .value = 100}};
                            return player::resolve_initial_words(
                                bayou::SetupContext{.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(epoch.members[1])},
                                                    .run_seed = 21,
                                                    .row = row},
                                words);
                        },
                        player::install_initial_words<Replica>),
                "recover owner link including setup");
        link = scheduler(epoch, local);
        require(link.observe(link.peer()), "compiled peer accepted");
    }

    std::uint32_t field(std::uint32_t code) const {
        return replica->view()[code - 1];
    }

    std::uint32_t health() const {
        return field(player::state::field_health);
    }

    void commit(std::uint32_t now, bayou::OperationId expected) {
        bayou::Commit result;
        require(replica->commit(now, &result) == bayou::Result::Applied && result.id == expected,
                "root commits the expected operation on this owner link");
    }
};

struct Poll {};
struct Fire {
    std::uint8_t target;
    bool accepted = true;
};
struct Storm {};
struct Restart {
    bool checkpoint = true;
};
struct CommitHit {};

struct Resident {
    std::uint8_t id;
    std::array<std::unique_ptr<History>, 3> histories;
    bayou::LinkAirtime<3> airtime{interval};
    SchwiTransport transport;
    Router router;
    std::uint32_t shot_cursor = 0;
    std::uint32_t next_shot = 0;
    std::uint32_t shot_retry = initial_shot_retry;
    std::uint32_t peak_shot_retry = 0;
    std::optional<Packet> delayed;
    std::uint32_t delayed_at = 0;
    bool overtaken = false;
    std::uint32_t now = 0;
    std::optional<std::uint32_t> last_send;
    bool impaired = false;
    bool online = true;
    bool b_seen_dead = false;
    std::size_t received = 0, sent = 0, dropped = 0, duplicates = 0, reordered = 0;
    std::size_t shots_sent = 0, load_sent = 0, peak = 0, waiting_for_evidence = 0;
    std::size_t foreign_links = 0, repeated_hits = 0;
    std::optional<std::uint32_t> first_hit;

    explicit Resident(std::uint8_t address) : id(address), transport({.value = id}), router(transport) {
        for (auto owner : {a, b, c}) {
            if (id == root || id == owner)
                histories[owner - a] = std::make_unique<History>(id, owner);
        }

        router.register_callback([this](Packet packet) { ingress(std::move(packet)); });
        transport.register_callback([this](Packet packet) {
            if (online)
                router.handle_packet(packet);
        });
    }

    void bind(schwi::Context& context) {
        transport.bind(context);
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    History* find(std::uint32_t owner) {
        return owner >= a && owner <= c ? histories[owner - a].get() : nullptr;
    }

    History& history(std::uint8_t owner) {
        auto* result = find(owner);
        require(result != nullptr, "resident owns this link");
        return *result;
    }

    void send(std::uint32_t target, std::span<const std::uint8_t> bytes) {
        require(bytes.size() + radio_headers <= 192 && (!last_send || now - *last_send >= interval),
                "all traffic shares the resident send limit and fits one frame");
        last_send = now;
        peak = std::max(peak, bytes.size() + radio_headers);
        ++sent;
        router.send({.source = {},
                     .target = {.value = static_cast<std::uint8_t>(target)},
                     .source_seq = 0,
                     .payload = {bytes.begin(), bytes.end()}},
                    0);
    }

    std::optional<Shot> next_retained_shot() {
        if (id == root)
            return std::nullopt;

        const auto& own = history(id);
        const auto frontier = own.replica->progress().received[1];
        // This fixture retains the full owner log. Each gameplay slot examines
        // at most one replica's capacity and advances past the selected fire.
        require(frontier <= operation_capacity, "owner frontier fits retained history");
        for (std::uint32_t checked = 0; checked < frontier; ++checked) {
            shot_cursor = shot_cursor < frontier ? shot_cursor + 1 : 1;
            const auto* record = own.replica->operation({.origin = 1, .sequence = shot_cursor});
            if (!record || record->payload[0] != player::operation_fire)
                continue;

            const auto target = record->payload[player::captures_fire::input_word_target];
            if (target >= a && target <= c && target != id)
                return Shot{
                    .target = target, .damage = own.field(player::info::field_strength), .sequence = shot_cursor};
        }

        return std::nullopt;
    }

    void handle(const Poll&) {
        if (!online)
            return;

        if (delayed && now >= delayed_at) {
            if (overtaken)
                ++reordered;

            receive(*delayed);
            delayed.reset();
        }

        observe_b();
        if (last_send && now - *last_send < interval)
            return;

        // Reserve gameplay slots ahead of background load. Reconstruct each
        // outgoing frame from durable state and share the same airtime limit.
        if (now >= next_shot) {
            next_shot = now + initial_shot_retry;
            if (const auto shot = next_retained_shot()) {
                require(shot_retry >= initial_shot_retry && shot_retry <= maximum_shot_retry,
                        "gameplay retry spacing stays within its budget");
                next_shot = now + shot_retry;
                peak_shot_retry = std::max(peak_shot_retry, shot_retry);
                shot_retry = std::min(maximum_shot_retry, 2 * shot_retry);
                ++shots_sent;
                send(shot->target, shot->encode());
                return;
            }
        }

        std::array<std::uint8_t, Link::max_packet_bytes> scratch{};
        const auto packet = airtime.poll(now, scratch, [this](std::size_t i, auto time, auto output) {
            auto* slot = histories[i].get();
            return slot ? slot->link.poll(*slot->replica, time, output) : std::nullopt;
        });
        if (packet)
            send(packet->peer, std::span(scratch).first(packet->bytes));
        else if (impaired && id != root) {
            // Offers exceed the radio budget. No queue grows to retain them.
            ++load_sent;
            const std::array<std::uint8_t, 1> load{load_tag};
            send(root, load);
        }
    }

    void observe_b() {
        if (const auto* victim = find(b)) {
            require(!b_seen_dead || victim->health() == 0, "B never resurrects during delivery or replay");
            b_seen_dead = b_seen_dead || victim->health() == 0;
        }
    }

    void ingress(Packet packet) {
        ++received;
        if (impaired && received % 7 == 0) {
            ++dropped;
            return;
        }

        if (impaired && received % 11 == 0 && !delayed) {
            delayed_at = now + 17;
            delayed = std::move(packet);
            overtaken = false;
            return;
        }

        overtaken |= delayed.has_value();
        receive(packet);
        if (impaired && received % 5 == 0) {
            ++duplicates;
            receive(packet);
        }
    }

    bool evidence(const Payload& payload, std::uint32_t victim) {
        const bayou::ReceiptReference reference{.owner = payload[incoming::input_word_attacker],
                                                .sequence = payload[incoming::input_word_sequence]};
        if (reference.owner == victim || !find(reference.owner))
            return false;

        const auto status = bayou::check_receipt_evidence(std::span(&reference, 1),
                                                          [this](std::uint32_t owner) -> std::optional<std::uint32_t> {
                                                              const auto* source = find(owner);
                                                              if (!source)
                                                                  return std::nullopt;

                                                              return source->replica->progress().received[1];
                                                          });
        if (status != bayou::ReceiptStatus::Ready) {
            ++waiting_for_evidence;
            return false;
        }

        const auto& source = *find(reference.owner);
        const auto* fire = source.replica->operation({.origin = 1, .sequence = reference.sequence});
        return fire && fire->payload[0] == player::operation_fire &&
               fire->payload[player::captures_fire::input_word_target] == victim &&
               payload[incoming::input_word_damage] == source.field(player::info::field_strength);
    }

    void receive_shot(const Packet& packet) {
        const auto shot = Shot::decode(packet.payload);
        if (!shot || shot->target != id || packet.source.value < a || packet.source.value > c ||
            packet.source.value == id || id == root)
            return;

        auto& store = *history(id).replica;
        std::array<std::uint32_t, player::event_payload_words - 1> inputs{};
        inputs[incoming::input_word_attacker - 1] = packet.source.value;
        inputs[incoming::input_word_damage - 1] = shot->damage;
        inputs[incoming::input_word_sequence - 1] = shot->sequence;
        const auto payload = player::pack_event_payload(player::operation_hit, inputs);
        if (!payload)
            return;

        const auto frontier = store.progress().received[1];
        require(frontier <= operation_capacity, "owner frontier fits retained history");
        for (std::uint32_t sequence = 1; sequence <= frontier; ++sequence) {
            const auto* record = store.operation({.origin = 1, .sequence = sequence});
            if (record && record->payload[0] == player::operation_hit &&
                record->payload[incoming::input_word_attacker] == packet.source.value &&
                record->payload[incoming::input_word_sequence] == shot->sequence) {
                ++repeated_hits;
                return;
            }
        }

        if (history(id).health() == 0)
            return;

        require(store.submit(*payload, now) == bayou::Result::Applied, "B durably admits one observed hit");
        first_hit = now;
        observe_b();
    }

    void receive(const Packet& packet) {
        if (packet.payload.empty())
            return;

        if (packet.payload.front() == shot_tag) {
            receive_shot(packet);
            return;
        }

        if (packet.payload.front() == load_tag)
            return;

        const auto frame = Envelope::decode(packet.payload);
        require(frame && frame->address.class_id == player::class_code, "valid owner link envelope");
        auto* slot = find(frame->address.owner);
        if (!slot) {
            ++foreign_links;
            return;
        }

        if (packet.source.value != slot->link.peer())
            return;

        const auto decoded = Codec(slot->epoch.epoch, application.resolve_stable).decode(frame->payload);
        require(decoded.has_value(), "valid inner packet");
        if (const auto* record = std::get_if<Codec::Record>(&*decoded)) {
            if (id == root && record->id.origin == 1) {
                if (record->payload[0] == player::operation_storm)
                    return;

                if (record->payload[0] == player::operation_hit && !evidence(record->payload, frame->address.owner))
                    return;
            }
        }

        slot->link.receive(*slot->replica, packet.source.value, now, packet.payload);
        observe_b();
    }

    void handle(const Fire& event) {
        auto& own = history(id);
        const auto before = own.replica->progress();
        const auto payload =
            player::pack_event_payload(player::operation_fire, std::array<std::uint32_t, 1>{event.target});
        require(payload.has_value(), "valid target capture");
        const auto result = own.replica->submit(*payload, now);
        require((result == bayou::Result::Applied) == event.accepted, "canonical local health gates fire");
        if (!event.accepted) {
            require(before == own.replica->progress(), "refused fire allocates no sequence");
            return;
        }

        if (event.target) {
            next_shot = now;
            shot_retry = initial_shot_retry;
        }
    }

    void handle(const Storm&) {
        auto& target = history(a);
        require(target.replica->seal(8, now) == bayou::Result::Applied, "root seals A's link");
        require(target.replica->submit({player::operation_storm}, now) == bayou::Result::Applied,
                "root environmental stimulus writes into A's history");
        target.commit(now, storm_id);
    }

    void handle(const CommitHit&) {
        history(a).commit(now, first_owner_event);
        history(b).commit(now, first_owner_event);
        history(c).commit(now, first_owner_event);
    }

    void handle(const Restart& event) {
        for (auto& slot : histories) {
            if (!slot)
                continue;

            if (event.checkpoint)
                require(slot->journal->checkpoint(*slot->replica) == bayou::WriteResult::Accepted,
                        "complete owner checkpoint fits");

            slot->restart();
            require(slot->setup_resolutions == 1, "recovery uses persisted setup");
        }

        shot_cursor = 0;
        next_shot = now;
        shot_retry = initial_shot_retry;
        delayed.reset();
        observe_b();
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
            [next = root]() mutable { return std::make_unique<Resident>(next++); }, on_resident<Poll>(),
            on_resident<Fire>(), on_resident<Storm>(), on_resident<CommitHit>(), on_resident<Restart>(),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& context, std::unique_ptr<Resident>& resident, const schwi::PacketReceived& event) {
                    resident->bind(context);
                    resident->transport.handle_radio_receive(event.payload);
                }));
        for (auto address : {root, a, b, c}) {
            nodes.push_back(simulation.add_device(device));
            resident(address).impaired = impaired;
        }

        for (std::uint32_t now = 0; now <= 2200; ++now)
            for (std::uint8_t i = 0; i < 4; ++i)
                at(now, reverse ? c - i : root + i, Poll{});

        move(root, 0);
        move(c, 1);
        move(a, 50);
        move(b, 51);
    }

    template <class Event> void at(std::uint32_t now, std::uint8_t id, Event event) {
        simulation.at(std::chrono::milliseconds(now), nodes[id - root], std::move(event));
    }

    void run(std::uint32_t now) {
        simulation.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds(now)});
    }

    Resident& resident(std::uint8_t id) {
        return *simulation.state(nodes[id - root]);
    }

    void move(std::uint8_t id, double position) {
        simulation.set_position(nodes[id - root], {.x = position, .y = 0.0});
    }
};

constexpr auto per_link_ram = sizeof(Replica) + sizeof(Journal) + sizeof(Link) + sizeof(Chronicler);
constexpr auto shared_ram = sizeof(bayou::LinkAirtime<3>) + Link::max_packet_bytes;
constexpr auto root_ram = 3 * per_link_ram + shared_ram;
constexpr auto player_ram = per_link_ram + shared_ram;
static_assert(root_ram < 60 * 1024);

void combat(std::chrono::milliseconds delay, bool reverse, bool impaired, bool restart_before_delivery = false) {
    Field field(delay, reverse, impaired);
    auto& authority = field.resident(root);
    auto& attacker = field.resident(a);
    auto& victim = field.resident(b);
    auto& third = field.resident(c);

    field.at(9, root, Storm{});
    field.at(20, c, Fire{.target = 0});
    field.run(50);
    require(authority.history(a).health() == 0 && attacker.history(a).health() == 100 &&
                victim.history(b).health() == 100,
            "A's committed storm is hidden by the partition");
    if (restart_before_delivery)
        field.move(b, 100);

    field.at(51, a, Fire{.target = b});
    if (restart_before_delivery) {
        field.at(59, a, Restart{.checkpoint = false});
        field.run(65);
        require(!victim.first_hit && victim.history(b).health() == 100 &&
                    attacker.history(a).replica->operation(first_owner_event),
                "A reboots with its durable fire while B remains out of range");
        field.move(b, 51);
    }

    field.run(105);
    require(victim.history(b).health() == 0 && victim.first_hit && *victim.first_hit < 100 &&
                attacker.history(a).health() == 100,
            "partitioned A kills B through a bounded gameplay frame");
    if (restart_before_delivery)
        require(*victim.first_hit > 65, "hit was first delivered after A's journal recovery");

    const auto fire = *attacker.history(a).replica->operation(first_owner_event);
    const auto hit = *victim.history(b).replica->operation(first_owner_event);
    require(fire.timestamp < authority.history(a).replica->operation(storm_id)->timestamp,
            "offline fire is late relative to the committed storm");
    field.at(106, a, Restart{});
    field.at(106, b, Restart{});
    field.run(110);
    require(*attacker.history(a).replica->operation(first_owner_event) == fire &&
                *victim.history(b).replica->operation(first_owner_event) == hit,
            "both partitioned residents recover their original event and captured inputs");
    field.move(b, 3);
    field.run(370);
    require(authority.waiting_for_evidence > 0 && authority.history(b).replica->retained_operations() == 0 &&
                authority.history(b).health() == 100 && victim.history(b).health() == 0,
            "root withholds admission while A's referenced receipt is missing");
    field.move(a, 2);
    field.run(1000);
    require(authority.history(b).health() == 0 && attacker.history(a).health() == 0 &&
                authority.history(c).health() == 100 && third.history(c).health() == 100 &&
                authority.history(c).field(player::state::field_shots) == 1,
            "A's receipt repairs B's root link without changing C or resurrecting B");
    require(attacker.history(a).replica->progress().committed == 1 &&
                attacker.history(a).replica->committed_id(0) == storm_id,
            "the late fire leaves A's committed storm at the head");
    field.at(1001, a, Fire{.target = c, .accepted = false});
    field.at(1001, root, CommitHit{});
    field.run(1700);

    require(victim.repeated_hits > 0, "retransmitted gameplay is deduplicated against retained history");
    require(attacker.peak_shot_retry == maximum_shot_retry && attacker.shots_sent <= 20,
            "gameplay retries reach the cap without consuming the shared airtime budget");
    std::array<bayou::Progress<2>, 3> saved_progress{};
    for (auto owner : {a, b, c}) {
        const auto& central = *authority.history(owner).replica;
        const auto& local = *field.resident(owner).history(owner).replica;
        require(central.progress() == local.progress() && central.view() == local.view() &&
                    central.committed_view() == local.committed_view(),
                "owner and matching root history agree on durable state");
        saved_progress[owner - a] = central.progress();
        require(central.retained_operations() == (owner == a ? 2 : 1), "only own operations are retained");
        for (auto other : {a, b, c}) {
            if (other != owner)
                require(!field.resident(owner).find(other), "peer private history is never instantiated");
        }
    }

    for (auto id : {root, a, b, c}) {
        auto& resident = field.resident(id);
        require(resident.foreign_links == 0 && resident.sent > 0 && resident.peak <= 192,
                "all frames use scoped routing");
        resident.online = false;
        field.at(1701, id, Restart{});
    }

    field.run(1750);
    for (auto owner : {a, b, c}) {
        require(authority.history(owner).replica->progress() == saved_progress[owner - a] &&
                    field.resident(owner).history(owner).replica->progress() == saved_progress[owner - a],
                "both sides restore every committed link frontier offline");
    }

    require(*authority.history(a).replica->operation(first_owner_event) == fire &&
                *authority.history(b).replica->operation(first_owner_event) == hit &&
                *victim.history(b).replica->operation(first_owner_event) == hit && authority.history(a).health() == 0 &&
                attacker.history(a).health() == 0 && authority.history(b).health() == 0 &&
                victim.history(b).health() == 0 && third.history(c).health() == 100 &&
                third.history(c).replica->progress().committed == 1,
            "commits and recorded hit survive checkpoint and restart with the radios off");
    std::size_t peak = 0, sent = 0, dropped = 0, duplicates = 0, reordered = 0, load = 0;
    for (auto id : {root, a, b, c}) {
        auto& resident = field.resident(id);
        peak = std::max(peak, resident.peak);
        sent += resident.sent;
        dropped += resident.dropped;
        duplicates += resident.duplicates;
        reordered += resident.reordered;
        load += resident.load_sent;
    }

    if (impaired)
        require(dropped && duplicates && reordered && load && attacker.shots_sent,
                "load, drops, duplication, delayed ordering, and gameplay all exercised");

    std::cout << "Owner combat: delay " << delay.count() << " ms, root link RAM " << root_ram
              << " bytes, player link RAM " << player_ram << " bytes, root flash " << 3 * flash_bytes
              << " bytes, player flash " << flash_bytes << " bytes, peak frame " << peak << " bytes, sends " << sent
              << " (root " << authority.sent << ", gameplay " << attacker.shots_sent << ", load " << load << "), drops "
              << dropped << ", duplicates " << duplicates << ", reordered " << reordered << '\n';
}

} // namespace

int main() {
    combat(2ms, false, false);
    combat(2ms, true, true);
    combat(7ms, false, true);
    combat(7ms, true, true);
    combat(7ms, true, true, true);
}
