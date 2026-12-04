#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/publication.hpp"
#include "bricks/tet/bayou/root_archive.hpp"
#include "game.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <string_view>

namespace {
namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
namespace player = generated::class_player;
using namespace bricks::tet::test;
using Chronicler = bricks::chronicler::Chronicler;
using Payload = player::EventPayload;
using State = player::GameDefinition::State;
using Link = bayou::OwnerLink<player::event_payload_words>;
using Codec = bayou::PacketCodec<2, player::event_payload_words>;
using Envelope = bayou::LinkEnvelope<>;
constexpr std::uint8_t root = 1;
constexpr std::size_t flash_bytes = 8 * 4096;
constexpr std::size_t radio_header_bytes = 2 + sizeof(std::uint32_t);
constexpr std::size_t hot_capacity = 24;
constexpr std::uint32_t compact_batch = 6;
constexpr std::size_t max_owners = 31;
constexpr std::size_t max_events = 24;
constexpr auto application = player::bootstrap_application();
constexpr auto commit_policy = bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

template <std::size_t Capacity> using History = bayou::Replica<State, Payload, 2, Capacity, player::targets.size()>;
using Replica = History<hot_capacity>;
using Operation = Replica::OperationType;
using DeviceJournal = bayou::NativeJournal<2, player::event_payload_words, 1024, player::setup_word_count>;
using RootJournal =
    bayou::NativeJournal<2, player::event_payload_words, 1024, player::setup_word_count, bayou::RootArchive>;
using Archived = bayou::ArchivedStore<Replica, RootJournal>;

bayou::Epoch<2> roster(std::uint32_t seed, std::uint8_t owner) {
    return {.epoch = seed, .members = {root, owner}, .authority = 0};
}

Link scheduler(bayou::Epoch<2> epoch, bayou::Origin local) {
    Link link(epoch, local, player::class_code,
              {.minimum_ms = local == 0 ? 11u : 23u, .heartbeat_ms = 119, .jitter_ms = 5}, application.resolve_stable);
    require(link.observe(link.peer()), "discover configured link peer");
    return link;
}

bool setup(bayou::Epoch<2> epoch, std::span<std::uint32_t, player::setup_word_count> words) {
    constexpr std::array root_bundle{bayou::SetupEntry{.key = 2, .value = 1}};
    const std::array owner_bundle{bayou::SetupEntry{.key = 3, .value = epoch.members[1] % 8}};
    const auto environment =
        generated::resolve_environment({.mac = {0, 0, 0, 0, 0, root}, .run_seed = epoch.epoch, .row = root_bundle});
    return environment &&
           player::resolve_initial_words({.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(epoch.members[1])},
                                          .run_seed = epoch.epoch,
                                          .row = owner_bundle},
                                         *environment, words);
}

bool can_forget(void*, const Operation& operation) {
    // Exploration retains its draws through deterministic replay. None of these
    // events creates an outbox receipt or needs an exact reference from another event.
    switch (operation.payload[0]) {
    case player::operation_refuel:
    case player::operation_explore:
    case player::operation_publishNotes:
        return true;
    }

    return false;
}

struct RootHistory {
    bayou::RootArchiveFile file;
    RootJournal journal;
    Replica replica;
    Archived archive;
    Link link;
    std::array<bayou::Publication, 2> publications{};

    RootHistory(const std::filesystem::path& path, bayou::Epoch<2> epoch)
        : file(path), journal(file, epoch.epoch),
          replica(epoch, 0, application, player::targets, commit_policy, &RootJournal::persist, &journal),
          archive(replica, journal), link(scheduler(epoch, 0)) {
        replica.bind_archive_lookup(Archived::lookup, &archive);
        require(journal.recover(
                    replica, [&](auto words) { return setup(epoch, words); }, player::install_initial_words<Replica>),
                "recover root archive");
    }

    static bool can_retire(void* context, const Operation& operation) {
        return can_forget(nullptr, operation) && Archived::can_forget(context, operation);
    }

    void commit(std::uint32_t now) {
        bayou::Commit commit;
        auto result = replica.commit(now, &commit);
        if (result == bayou::Result::Waiting)
            return;

        require(result == bayou::Result::Applied &&
                    commit.id == bayou::OperationId{.origin = 1, .sequence = commit.position + 1},
                "root commits the owner prefix in sequence order");
        const auto frontier = replica.progress().committed;
        if (frontier - replica.compacted_count() >= compact_batch)
            require(journal.compact(replica, frontier, can_retire, &archive) == bayou::WriteResult::Accepted,
                    "root retires only archive-backed pure events");
    }
};

struct OwnerHistory {
    bayou::Epoch<2> epoch;
    esp_partition_t flash{flash_bytes};
    std::optional<Chronicler> storage;
    std::optional<DeviceJournal> journal;
    std::optional<Replica> replica;
    Link link;
    bayou::PublicationQueue<2> publications;
    std::uint32_t setup_resolutions = 0;

    explicit OwnerHistory(bayou::Epoch<2> epoch)
        : epoch(epoch), link(scheduler(epoch, 1)), publications(epoch.epoch, 127) {
        restart();
    }

    void restart() {
        replica.reset();
        journal.reset();
        storage.reset();
        storage.emplace(Chronicler::load_or_create(&flash, 1, false));
        journal.emplace(*storage, epoch.epoch);
        replica.emplace(epoch, 1, application, player::targets, commit_policy, &DeviceJournal::persist, &*journal);
        require(journal->recover(
                    *replica,
                    [&](auto words) {
                        ++setup_resolutions;
                        return setup(epoch, words);
                    },
                    player::install_initial_words<Replica>),
                "recover owner's durable image and suffix");
        require(setup_resolutions == 1, "setup is recovered instead of rerolled");
        link = scheduler(epoch, 1);
        publications = {epoch.epoch, 127};
    }

    void compact() {
        const auto frontier = replica->progress().committed;
        if (frontier - replica->compacted_count() >= compact_batch)
            require(journal->compact(*replica, frontier, can_forget) == bayou::WriteResult::Accepted,
                    "owner checkpoints a compacted pure-event prefix");
    }
};

// Fixed frame slots model radio admission queues. A synthetic shared airtime
// gate grants one frame per tick. Schwi handles reachability and propagation.
struct Frame {
    std::array<std::uint8_t, Link::max_packet_bytes> payload{};
    std::uint32_t ready = 0;
    std::uint8_t peer = 0;
    std::uint8_t bytes = 0;

    std::span<const std::uint8_t> view() const {
        return std::span(payload).first(bytes);
    }
};

template <std::size_t Capacity> struct Queue {
    std::array<Frame, Capacity> slots{};
    std::size_t size = 0;

    bool push(const Frame& frame) {
        if (size == Capacity)
            return false;

        slots[size++] = frame;
        return true;
    }

    std::optional<Frame> pop(std::uint32_t now) {
        for (std::size_t i = 0; i < size; ++i) {
            if (slots[i].ready > now)
                continue;

            const auto frame = slots[i];
            for (std::size_t j = i + 1; j < size; ++j)
                slots[j - 1] = slots[j];

            --size;
            return frame;
        }

        return std::nullopt;
    }
};

struct Statistics {
    std::size_t sent = 0, bytes = 0, public_sent = 0, peak_frame = 0;
    std::size_t egress_drop = 0, ingress_drop = 0, loss_drop = 0, partition_drop = 0, root_deferred = 0;
    std::size_t duplicate_injected = 0, delayed = 0, retries = 0, restarts = 0;
    std::size_t peak_in = 0, peak_out = 0, peak_hot = 0;
};

constexpr std::array public_fields{player::state::field_sectorsSurveyed, player::state::field_campSupplies};

constexpr auto wire_field(std::uint32_t scalar_field) {
    // Bindings enumerate scalar fields in view order but their wire codes also
    // reserve positions for lattice fields.
    return player::field_bindings[scalar_field - 1].field_code;
}

auto publication_codec(std::uint32_t epoch) {
    return bayou::PublicationCodec(epoch, player::field_bindings);
}

struct DeviceQueues {
    Queue<2> egress;
    Queue<4> ingress;
    std::uint32_t random_state;
    std::uint32_t sequence = 0;

    std::uint32_t draw() {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 17;
        random_state ^= random_state << 5;
        return random_state;
    }
};

constexpr auto owner_profile = sizeof(OwnerHistory) + sizeof(DeviceQueues) + sizeof(SchwiTransport) + sizeof(Frame);
constexpr auto root_profile = sizeof(RootHistory);
static_assert(owner_profile < 60 * 1024);
static_assert(Link::max_packet_bytes + radio_header_bytes <= 192);

struct Observation {
    Operation operation{};
    std::uint32_t submitted = 0;
    std::uint32_t converged = 0;
};

class Resident {
  public:
    Resident(std::uint8_t id, Statistics& stats, std::uint32_t seed, std::uint32_t count,
             const std::filesystem::path& directory, unsigned nodes)
        : id(id), stats(stats), seed(seed), goal(count), transport({.value = id}),
          queues{.egress = {}, .ingress = {}, .random_state = seed * 443u + id * 997u} {
        if (id == root) {
            for (auto owner_id = 2u; owner_id <= nodes; ++owner_id)
                histories.push_back(
                    std::make_unique<RootHistory>(directory / std::to_string(owner_id), roster(seed, owner_id)));
        } else {
            owner = std::make_unique<OwnerHistory>(roster(seed, id));
        }

        transport.register_callback([this](Packet packet) {
            if (packet.target.value == this->id)
                admit(packet);
        });
    }

    std::uint8_t id;
    Statistics& stats;
    std::uint32_t seed, goal;
    SchwiTransport transport;
    DeviceQueues queues;
    std::unique_ptr<OwnerHistory> owner;
    std::vector<std::unique_ptr<RootHistory>> histories;
    // Host-only instrumentation. Device budget is measured independently.
    std::array<Observation, max_events> events{};
    std::array<std::uint32_t, max_events> owner_attempts{};
    std::size_t submitted = 0, confirmed = 0;
    std::uint32_t now = 0;
    bool partitioned = false, did_restart = false;
    bool impairments = true;
    bayou::LinkAirtime<max_owners> airtime{2};

    void bind(schwi::Context& context) {
        transport.bind(context);
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    void tick(bool grant) {
        if (grant)
            transmit();

        if (const auto frame = queues.ingress.pop(now))
            receive(*frame);

        if (owner) {
            submit();
            offer_owner();
        } else {
            offer_root();
        }
    }

    void admit(const Packet& packet) {
        require(packet.payload.size() <= Link::max_packet_bytes, "bounded ingress frame");
        const auto chance = queues.draw() % 100;
        const bool loss_burst = (now + seed * 7) % 211 < 13;
        if (impairments && (chance < 8 || (loss_burst && chance < 60))) {
            ++stats.loss_drop;
            return;
        }

        Frame frame{
            .ready = now, .peer = packet.source.value, .bytes = static_cast<std::uint8_t>(packet.payload.size())};
        std::ranges::copy(packet.payload, frame.payload.begin());
        if (impairments && chance >= 78) {
            frame.ready += 7 + queues.draw() % 22;
            ++stats.delayed;
        }

        buffer(frame);
        if (impairments && chance >= 91) {
            ++stats.duplicate_injected;
            frame.ready += 3;
            buffer(frame);
        }
    }

    void buffer(const Frame& frame) {
        if (!queues.ingress.push(frame))
            ++stats.ingress_drop;

        stats.peak_in = std::max(stats.peak_in, queues.ingress.size);
    }

    void transmit() {
        const auto frame = queues.egress.pop(now);
        require(frame.has_value(), "airtime grant has a frame");
        ++stats.sent;
        const auto bytes = frame->bytes + radio_header_bytes;
        stats.bytes += bytes;
        stats.peak_frame = std::max(stats.peak_frame, bytes);

        if (const auto link = Envelope::decode(frame->view())) {
            const Codec codec(seed, application.resolve_stable);
            const auto decoded = codec.decode(link->payload);
            require(decoded.has_value(), "wire frame contains a legal link record");
            if (owner) {
                if (const auto* record = std::get_if<Operation>(&*decoded)) {
                    const auto seq = record->id.sequence;
                    require(seq > 0 && seq <= goal, "valid owner retry sequence");
                    if (owner_attempts[seq - 1]++ > 0)
                        ++stats.retries;
                }
            }
        } else {
            ++stats.public_sent;
        }

        const auto payload = frame->view();
        transport.send({.source = {.value = id},
                        .target = {.value = frame->peer},
                        .source_seq = ++queues.sequence,
                        .payload = {payload.begin(), payload.end()}});
    }

    void receive(const Frame& frame) {
        if (const auto packet = Envelope::decode(frame.view())) {
            require(packet->address.class_id == player::class_code, "correct link class");
            if (owner) {
                require(packet->address.owner == id && frame.peer == root, "owner receives its own link");
                auto& replica = *owner->replica;
                owner->link.receive(replica, frame.peer, now, frame.view());
                const auto committed = replica.progress().committed;
                while (confirmed < committed)
                    events[confirmed++].converged = now;

                stats.peak_hot = std::max(stats.peak_hot, replica.retained_operations());
                owner->compact();
            } else {
                require(packet->address.owner == frame.peer && frame.peer >= 2 && frame.peer - 2u < histories.size(),
                        "root scopes owner link by transport address");
                auto& slot = *histories[frame.peer - 2];
                slot.link.receive(slot.archive, frame.peer, now, frame.view());
                stats.peak_hot = std::max(stats.peak_hot, slot.replica.retained_operations());
                slot.commit(now);
            }

            return;
        }

        require(!owner && frame.peer >= 2 && frame.peer - 2u < histories.size(), "owner publications reach root");
        const auto publication =
            publication_codec(seed).decode(frame.view(), {.owner = frame.peer, .class_id = player::class_code});
        require(publication.has_value(), "publication matches the generated binding");
        const auto position = std::ranges::find(public_fields, publication->field_code, wire_field);
        require(position != public_fields.end(), "publication matches watched field");
        auto& current = histories[frame.peer - 2]->publications[position - public_fields.begin()];
        if (current.revision == publication->revision)
            require(current == *publication, "duplicate publication has identical contents");

        if (current.revision < publication->revision)
            current = *publication;
    }

    void submit() {
        auto& replica = *owner->replica;
        if (partitioned && !did_restart && submitted > confirmed && now > 150) {
            const auto progress = replica.progress();
            const auto view = replica.view();
            const auto revision = replica.publication_revision();
            owner->restart();
            queues.ingress = {};
            queues.egress = {};
            require(owner->replica->progress() == progress && owner->replica->view() == view &&
                        owner->replica->publication_revision() == revision,
                    "offline restart retains pending work");
            for (auto seq = confirmed + 1; seq <= submitted; ++seq) {
                const auto* recovered =
                    owner->replica->operation({.origin = 1, .sequence = static_cast<std::uint32_t>(seq)});
                require(recovered && *recovered == events[seq - 1].operation,
                        "retained event keeps its capture inputs");
            }

            ++stats.restarts;
            did_restart = true;
            return;
        }

        if (submitted == goal || submitted - confirmed >= 12 || now < id % 7 || (now + 2 * id) % 10 != 0)
            return;

        const auto op = std::array{player::operation_refuel, player::operation_explore,
                                   player::operation_publishNotes}[submitted % 3];
        const std::array inputs{1u + queues.draw() % 8, queues.draw() % 11, queues.draw() % 11};
        const auto packed =
            player::pack_event_payload(op, op == player::operation_explore ? std::span<const std::uint32_t>(inputs)
                                                                           : std::span<const std::uint32_t>{});
        require(packed.has_value(), "pack generated event inputs");
        auto& live = *owner->replica;
        require(live.submit(*packed, now) == bayou::Result::Applied, "accept bounded local workload");
        const auto seq = static_cast<std::uint32_t>(submitted + 1);
        const auto* record = live.operation({.origin = 1, .sequence = seq});
        require(record && record->payload == *packed, "owner durably accepts original event");
        events[submitted++] = {.operation = *record, .submitted = now, .converged = 0};
        stats.peak_hot = std::max(stats.peak_hot, live.retained_operations());
    }

    void enqueue(Frame& frame, std::uint32_t peer, std::size_t bytes) {
        require(bytes <= frame.payload.size() && peer <= max_owners + 1, "bounded egress frame");
        frame.bytes = static_cast<std::uint8_t>(bytes);
        frame.peer = static_cast<std::uint8_t>(peer);
        if (!queues.egress.push(frame))
            ++stats.egress_drop;

        stats.peak_out = std::max(stats.peak_out, queues.egress.size);
    }

    void offer_owner() {
        auto& replica = *owner->replica;
        const bayou::PublicationSource source{.owner = id, .class_id = player::class_code};
        const auto codec = publication_codec(seed);
        for (auto field : public_fields) {
            const bayou::Publication publication{.kind = bayou::PublicationKind::Neighborhood,
                                                 .epoch = seed,
                                                 .owner = id,
                                                 .class_id = player::class_code,
                                                 .revision = replica.publication_revision(),
                                                 .field_code = wire_field(field),
                                                 .value = replica.view()[field - 1]};
            const auto result = owner->publications.update(publication, codec, source);
            require(result == bayou::PublicationResult::Applied || result == bayou::PublicationResult::Ignored,
                    "publication coalesces in a fixed queue");
        }

        Frame frame;
        if ((now + 2 * id) % 14 == 0) {
            if (const auto publication = owner->publications.poll(now, frame.payload))
                enqueue(frame, root, publication->bytes);
        }

        if (const auto datagram = owner->link.poll(replica, now, frame.payload))
            enqueue(frame, datagram->peer, datagram->bytes);
    }

    void offer_root() {
        // The root's round-robin cursor advances when a datagram is produced.
        // Leave that cursor alone until one of its datagrams can be enqueued.
        if (queues.egress.size == queues.egress.slots.size()) {
            ++stats.root_deferred;
            return;
        }

        Frame frame;
        const auto datagram = airtime.poll(now, frame.payload, [this](std::size_t i, auto time, auto output) {
            if (i >= histories.size())
                return std::optional<bayou::LinkDatagram>{};

            auto& slot = *histories[i];
            return slot.link.poll(slot.archive, time, output);
        });
        if (datagram)
            enqueue(frame, datagram->peer, datagram->bytes);
    }
};

struct Tick {
    std::uint8_t grant;
};

class Field {
    using Handle = schwi::TypedDeviceHandle<std::unique_ptr<Resident>>;
    schwi::Simulation simulation;
    std::vector<Handle> nodes;
    std::uint8_t next_owner = 2;

  public:
    Statistics stats;

    Field(unsigned count, std::uint32_t seed, std::uint32_t goal, const std::filesystem::path& directory)
        : simulation({.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                .reachability_threshold = -37.0,
                                .delivery_delay = std::chrono::milliseconds(2 + seed % 7)}}) {
        const auto device = simulation.add_device_class(
            [this, seed, goal, directory, count, next = root]() mutable {
                return std::make_unique<Resident>(next++, stats, seed, goal, directory, count);
            },
            schwi::on<Tick>([](schwi::Context& context, std::unique_ptr<Resident>& node, Tick tick) {
                node->bind(context);
                node->tick(tick.grant == node->id);
            }),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& context, std::unique_ptr<Resident>& node, const schwi::PacketReceived& packet) {
                    node->bind(context);
                    require(packet.payload.size() <= 192, "Schwi received one bounded radio frame");
                    node->transport.handle_radio_receive(packet.payload);
                }));
        for (unsigned id = 1; id <= count; ++id) {
            nodes.push_back(simulation.add_device(device));
            simulation.set_position(nodes.back(), {.x = 0.0, .y = 0.0});
        }
    }

    Resident& resident(std::size_t id) {
        return *simulation.state(nodes[id - 1]);
    }

    bool done() {
        for (std::size_t id = 2; id <= nodes.size(); ++id) {
            auto& owner = resident(id);
            if (owner.confirmed != owner.goal)
                return false;

            const auto& root_slot = *resident(root).histories[id - 2];
            for (const auto& publication : root_slot.publications)
                if (publication.revision != owner.owner->replica->publication_revision())
                    return false;
        }

        return true;
    }

    std::uint32_t run(std::uint32_t seed) {
        for (std::uint32_t now = 0; now <= 60'000; now += 2) {
            for (std::size_t id = 2; id <= nodes.size(); ++id) {
                const auto group = (id + seed) % 3;
                const bool apart = group != 0 && now >= 48 + 16 * group && now < 320 + 160 * group + seed % 20;
                auto& node = resident(id);
                if (node.partitioned != apart) {
                    simulation.set_position(nodes[id - 1], {.x = apart ? 40.0 * group : 0.0, .y = 0.0});
                    node.partitioned = apart;
                }

                // Restore an unimpaired channel after the stress window.
                node.impairments = now < 8'000;
            }

            resident(root).impairments = now < 8'000;
            const auto grant = grant_airtime(now);
            simulation.at(std::chrono::milliseconds(now), Tick{.grant = grant});
            simulation.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds(now)});
            if (now > 660 && done())
                return now;
        }

        for (std::size_t id = 2; id <= nodes.size(); ++id) {
            const auto& owner = resident(id);
            const auto& history = *resident(root).histories[id - 2];
            std::cerr << "owner " << id << " submitted " << owner.submitted << " confirmed " << owner.confirmed
                      << " root received " << history.replica.progress().received[1] << " root committed "
                      << history.replica.progress().committed << " expected publication "
                      << owner.owner->replica->publication_revision() << " got " << history.publications[0].revision
                      << " and " << history.publications[1].revision << '\n';
        }

        require(false, "every owner link and publication converges within the simulated deadline");
        return 0;
    }

  private:
    std::uint8_t grant_airtime(std::uint32_t now) {
        // Alternate root and owner service under contention so the root's
        // downlink capacity isn't divided by the number of owners.
        auto& central = resident(root);
        if (now % 4 == 0 && central.queues.egress.size)
            return account_partition(central);

        for (std::size_t examined = 1; examined < nodes.size(); ++examined) {
            const auto id = next_owner;
            next_owner = id == nodes.size() ? 2 : id + 1;
            auto& node = resident(id);
            if (node.queues.egress.size)
                return account_partition(node);
        }

        return central.queues.egress.size ? account_partition(central) : 0;
    }

    std::uint8_t account_partition(Resident& sender) {
        if (sender.partitioned || resident(sender.queues.egress.slots.front().peer).partitioned)
            ++stats.partition_drop;

        return sender.id;
    }
};

struct ArchiveDirectory {
    std::filesystem::path path;
    ArchiveDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "bayou-stress-schwi-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "create private temporary archives");
        path = std::move(pattern);
    }

    ~ArchiveDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

void verify(Resident& resident, RootHistory& root_history, std::uint32_t now) {
    auto& owner = *resident.owner->replica;
    const auto& central = root_history.replica;
    History<max_events> reference(resident.owner->epoch, 0, application, player::targets, commit_policy);
    std::array<std::uint32_t, player::setup_word_count> words{};
    require(setup(resident.owner->epoch, words) && player::install_initial_words(reference, words),
            "set up the unpruned sequential reference");
    for (std::uint32_t i = 0; i < resident.submitted; ++i) {
        const auto& operation = resident.events[i].operation;
        const auto* archived = root_history.archive.operation({.origin = 1, .sequence = i + 1});
        require(archived && *archived == operation && root_history.archive.committed_id(i) == operation.id,
                "root archive serves every original payload and absolute commit position");
        require(reference.receive(operation, now) == bayou::Result::Applied &&
                    reference.commit(now) == bayou::Result::Applied,
                "replay direct owner order");
    }

    require(owner.progress() == central.progress() && owner.progress() == reference.progress() &&
                owner.view() == central.view() && owner.view() == reference.view() &&
                owner.committed_view() == central.committed_view() &&
                owner.committed_view() == reference.committed_view(),
            "compacted replicas agree with an independent unpruned sequential replay");
    require(owner.compacted_count() == resident.goal && central.compacted_count() == resident.goal &&
                owner.retained_operations() == 0 && central.retained_operations() == 0,
            "owner and root reclaimed their full hot histories");
    for (bayou::Target target = 0; target < player::targets.size(); ++target)
        require(owner.stable_value(target) == central.stable_value(target) &&
                    owner.stable_value(target) == reference.stable_value(target),
                "stable values converge");

    for (std::size_t i = 0; i < public_fields.size(); ++i)
        require(root_history.publications[i].value == reference.view()[public_fields[i] - 1],
                "competing publication converges to the replayed state");

    const auto revision = owner.publication_revision();
    resident.owner->restart();
    const auto& recovered = *resident.owner->replica;
    require(recovered.view() == reference.view() && recovered.progress() == reference.progress() &&
                revision == recovered.publication_revision(),
            "final compacted owner image survives restart");
}

void stress(unsigned nodes, std::uint32_t seed, std::uint32_t count) {
    ArchiveDirectory directory;
    Field field(nodes, seed, count, directory.path);
    const auto finish = field.run(seed);
    std::vector<std::uint32_t> latencies;
    std::uint32_t longest_pending_gap = 0;
    for (unsigned id = 2; id <= nodes; ++id) {
        auto& owner = field.resident(id);
        verify(owner, *field.resident(root).histories[id - 2], finish);
        std::uint32_t last_confirmed = 0;
        for (std::size_t i = 0; i < owner.submitted; ++i) {
            const auto& event = owner.events[i];
            require(event.converged >= event.submitted, "every event has a convergence observation");
            latencies.push_back(event.converged - event.submitted);
            longest_pending_gap =
                std::max(longest_pending_gap, event.converged - std::max(event.submitted, last_confirmed));
            last_confirmed = event.converged;
        }
    }

    std::ranges::sort(latencies);
    const auto& stats = field.stats;
    require(stats.restarts && stats.partition_drop && stats.loss_drop && stats.delayed && stats.duplicate_injected &&
                stats.public_sent && stats.retries && stats.peak_frame <= 192,
            "faults and competing traffic exercised");
    std::cout << "nodes=" << nodes << " seed=" << seed << " accepted=" << latencies.size() << " finish_ms=" << finish
              << " p50_ms=" << latencies[(latencies.size() * 50 + 99) / 100 - 1]
              << " p95_ms=" << latencies[(latencies.size() * 95 + 99) / 100 - 1] << " worst_ms=" << latencies.back()
              << " max_pending_gap_ms=" << longest_pending_gap << " starved=0"
              << " sends=" << stats.sent << " bytes=" << stats.bytes
              << " radio_frames_per_event=" << static_cast<double>(stats.sent) / latencies.size()
              << " radio_bytes_per_event=" << static_cast<double>(stats.bytes) / latencies.size()
              << " publications=" << stats.public_sent << " owner_op_retries=" << stats.retries
              << " injected_dup=" << stats.duplicate_injected << " delayed=" << stats.delayed
              << " egress_drop=" << stats.egress_drop << " root_deferred_polls=" << stats.root_deferred
              << " ingress_drop=" << stats.ingress_drop << " modeled_loss=" << stats.loss_drop
              << " partition_drop=" << stats.partition_drop << " offline_restarts=" << stats.restarts
              << " peak_ingress=" << stats.peak_in << " peak_egress=" << stats.peak_out
              << " peak_hot=" << stats.peak_hot << " peak_frame=" << stats.peak_frame
              << " owner_profile_bytes=" << owner_profile << " owner_flash_bytes=" << flash_bytes
              << " root_slot_bytes=" << root_profile << " root_fixed_profile_bytes="
              << sizeof(DeviceQueues) + sizeof(SchwiTransport) + sizeof(Frame) + sizeof(bayou::LinkAirtime<max_owners>)
              << " root_slots_bytes=" << (nodes - 1) * root_profile << std::endl;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        stress(4, 1, 12);
    } else {
        require(argc == 2 && std::string_view(argv[1]) == "--large", "expected --large or no arguments");
        for (unsigned nodes : {4, 16, 32})
            for (unsigned seed = 1; seed <= 10; ++seed)
                stress(nodes, seed, 24);
    }
}
