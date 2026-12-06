#include "bricks/tet/bayou/evidence.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/root_archive.hpp"
#include "bricks/tet/bayou/owner_link.hpp"
#include "game.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace {
namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
namespace player = generated::class_player;
using namespace bricks::tet::test;
using Chronicler = bricks::chronicler::Chronicler;

constexpr std::uint8_t root = 1;
constexpr std::uint8_t owner = 2;
constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {root, owner}, .authority = 0};
constexpr std::uint32_t operation_capacity = 4;
constexpr std::uint32_t cycles = 120;
constexpr std::size_t flash_bytes = 6 * 4096;
constexpr std::size_t radio_headers = 4 + sizeof(std::uint32_t);
constexpr std::uint32_t send_interval = 3;
constexpr auto application = player::bootstrap_application();
constexpr auto commit_policy = bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

using Payload = bayou::WordPayload<1>;
using Replica = bayou::Replica<player::GameDefinition::State, Payload, 2, operation_capacity, 1>;
using Operation = Replica::OperationType;
using DeviceJournal = bayou::NativeJournal<2, 1, 1024, player::setup_word_count>;
using RootJournal = bayou::NativeJournal<2, 1, 1024, player::setup_word_count, bayou::RootArchive>;
using RootStore = bayou::ArchivedStore<Replica, RootJournal>;
using Link = bayou::OwnerLink<1>;

constexpr auto root_ram = sizeof(Replica) + sizeof(RootJournal) + sizeof(RootStore) + sizeof(bayou::RootArchiveFile) +
                          sizeof(Link) + Link::max_packet_bytes;
constexpr auto device_ram =
    sizeof(Replica) + sizeof(DeviceJournal) + sizeof(Chronicler) + sizeof(Link) + Link::max_packet_bytes;
static_assert(root_ram < 60 * 1024 && device_ram < 60 * 1024);
static_assert(Link::max_packet_bytes <= Router::max_payload_size);
static_assert(Link::max_packet_bytes <= bayou::link_datagram_bytes);

bool resolve_setup(std::span<std::uint32_t, player::setup_word_count> words) {
    constexpr std::array<bayou::SetupEntry, 1> root_row{{{.key = 1, .value = 2026}}};
    constexpr std::array<bayou::SetupEntry, 1> owner_row{{{.key = 2, .value = 1}}};
    const auto environment =
        generated::resolve_environment({.mac = {0, 0, 0, 0, 0, root}, .run_seed = epoch.epoch, .row = root_row});
    return environment &&
           player::resolve_initial_words({.mac = {0, 0, 0, 0, 0, owner}, .run_seed = epoch.epoch, .row = owner_row},
                                         *environment, words);
}

bool can_forget(void*, const Operation& operation) {
    // These operations have no gameplay outbox or exact local references.
    return operation.payload[0] == player::operation_award || operation.payload[0] == player::operation_discover;
}

constexpr Payload payload_for(std::uint32_t sequence) {
    return {sequence % 2 == 0 ? player::operation_discover : player::operation_award};
}

struct ArchivePath {
    std::filesystem::path directory;

    ArchivePath() {
        auto pattern = (std::filesystem::temp_directory_path() / "bayou-schwi-XXXXXX").string();
        const auto* path = mkdtemp(pattern.data());
        require(path != nullptr, "create a private archive directory");
        directory = path;
    }

    ~ArchivePath() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    ArchivePath(const ArchivePath&) = delete;
    ArchivePath& operator=(const ArchivePath&) = delete;

    std::filesystem::path file() const {
        return directory / "owner.archive";
    }
};

struct RootHistory {
    bayou::RootArchiveFile file;
    RootJournal journal;
    Replica replica;
    RootStore store;

    explicit RootHistory(const std::filesystem::path& path)
        : file(path), journal(file, epoch.epoch),
          replica(epoch, 0, application, player::targets, commit_policy, &RootJournal::persist, &journal),
          store(replica, journal) {
        replica.bind_archive_lookup(RootStore::lookup, &store);
        require(journal.recover(replica, resolve_setup, player::install_initial_words<Replica>),
                "root restores the archive and setup");
    }

    std::uint32_t commit_and_compact(std::uint32_t now, std::uint32_t previous) {
        for (auto sequence = previous + 1; sequence <= previous + operation_capacity; ++sequence) {
            bayou::Commit commit;
            require(replica.commit(now, &commit) == bayou::Result::Applied &&
                        commit == bayou::Commit{.position = sequence - 1, .id = {.origin = 1, .sequence = sequence}},
                    "root durably commits the next owner operation");
        }

        const auto frontier = replica.progress().committed;
        require(frontier == previous + operation_capacity, "root commit positions remain absolute");
        require(journal.compact(replica, frontier, &RootStore::can_forget, &store) == bayou::WriteResult::Accepted,
                "root retires records backed by its durable archive");
        require(replica.retained_operations() == 0, "root reclaimed its hot operation window");
        return frontier;
    }

    bool evidence(std::uint32_t sequence, const Payload& observed) {
        const bayou::ReceiptReference reference{.owner = owner, .sequence = sequence};
        const auto receipt =
            bayou::check_receipt_evidence(std::span(&reference, 1), [&](auto address) -> std::optional<std::uint32_t> {
                if (address != owner)
                    return std::nullopt;

                return replica.progress().received[1];
            });
        if (receipt != bayou::ReceiptStatus::Ready)
            return false;

        const auto* operation = store.operation({.origin = 1, .sequence = sequence});
        return operation && operation->payload == observed;
    }
};

struct DeviceHistory {
    esp_partition_t flash{flash_bytes};
    std::optional<Chronicler> storage;
    std::optional<DeviceJournal> journal;
    std::optional<Replica> replica;
    std::uint32_t setup_resolutions = 0;

    DeviceHistory() {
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
                        return resolve_setup(words);
                    },
                    player::install_initial_words<Replica>),
                "owner restores its flash checkpoint and pending operations");
        require(setup_resolutions == 1, "owner keeps the original setup draw and bundle values");
    }
};

struct Poll {};

struct Resident {
    std::uint8_t address;
    std::unique_ptr<RootHistory> authority;
    std::unique_ptr<DeviceHistory> device;
    SchwiTransport transport;
    Router router;
    Link link;
    std::uint32_t now = 0;
    std::optional<std::uint32_t> last_send;
    std::optional<Packet> delayed;
    std::uint32_t delayed_at = 0;
    bool overtaken = false;
    std::size_t received = 0;
    std::size_t sent = 0;
    std::size_t dropped = 0;
    std::size_t duplicates = 0;
    std::size_t reordered = 0;
    std::size_t peak = 0;

    Resident(std::uint8_t id, const std::filesystem::path& archive)
        : address(id), transport({.value = id}), router(transport), link(scheduler()) {
        if (id == root)
            authority = std::make_unique<RootHistory>(archive);
        else
            device = std::make_unique<DeviceHistory>();

        require(link.observe(link.peer()), "observe the compiled owner link peer");
        router.register_callback([this](Packet packet) { ingress(std::move(packet)); });
        transport.register_callback([this](Packet packet) { router.handle_packet(packet); });
    }

    Link scheduler() const {
        return Link(epoch, address == root ? 0 : 1, player::class_code,
                    {.minimum_ms = send_interval, .heartbeat_ms = 25, .jitter_ms = 1}, application.resolve_stable);
    }

    void restart() {
        device->restart();
        link = scheduler();
        require(link.observe(link.peer()), "owner rediscovers the authority");
        delayed.reset();
    }

    void bind(schwi::Context& context) {
        transport.bind(context);
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    void poll() {
        if (delayed && now >= delayed_at) {
            reordered += overtaken;
            receive(*delayed);
            delayed.reset();
        }

        if (last_send && now - *last_send < send_interval)
            return;

        std::array<std::uint8_t, Link::max_packet_bytes> scratch{};
        const auto packet =
            authority ? link.poll(authority->store, now, scratch) : link.poll(*device->replica, now, scratch);
        if (!packet)
            return;

        last_send = now;
        ++sent;
        peak = std::max(peak, packet->bytes + radio_headers);
        const auto bytes = std::span(scratch).first(packet->bytes);
        router.send({.source = {},
                     .target = {.value = static_cast<std::uint8_t>(packet->peer)},
                     .source_seq = 0,
                     .payload = {bytes.begin(), bytes.end()}},
                    0);
    }

    void ingress(Packet packet) {
        ++received;
        if (received % 7 == 0) {
            ++dropped;
            return;
        }

        if (received % 11 == 0 && !delayed) {
            delayed_at = now + 17;
            delayed = std::move(packet);
            overtaken = false;
            return;
        }

        overtaken |= delayed.has_value();
        receive(packet);
        if (received % 5 == 0) {
            ++duplicates;
            receive(packet);
        }
    }

    void receive(const Packet& packet) {
        require(packet.source.value == link.peer(), "packet came from the owner link peer");
        if (authority)
            link.receive(authority->store, packet.source.value, now, packet.payload);
        else
            link.receive(*device->replica, packet.source.value, now, packet.payload);
    }
};

class Field {
    using Handle = schwi::TypedDeviceHandle<std::unique_ptr<Resident>>;
    schwi::Simulation simulation{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                            .reachability_threshold = -36.0,
                                            .delivery_delay = 7ms}}};
    std::array<Handle, 2> nodes;

  public:
    explicit Field(const std::filesystem::path& archive) : nodes(add_nodes(archive)) {
        simulation.set_position(nodes[0], {.x = 0.0, .y = 0.0});
    }

    Resident& resident(std::uint8_t id) {
        return *simulation.state(nodes[id - root]);
    }

    void connect(bool connected) {
        simulation.set_position(nodes[owner - root], {.x = connected ? 1.0 : 50.0, .y = 0.0});
    }

    void run(std::uint32_t until) {
        while (next_poll <= until) {
            for (const auto& node : nodes)
                simulation.at(std::chrono::milliseconds(next_poll), node, Poll{});

            ++next_poll;
        }

        simulation.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds(until)});
    }

  private:
    std::uint32_t next_poll = 0;

    std::array<Handle, 2> add_nodes(const std::filesystem::path& archive) {
        const auto device = simulation.add_device_class(
            [next = root, archive]() mutable { return std::make_unique<Resident>(next++, archive); },
            schwi::on<Poll>([](schwi::Context& context, std::unique_ptr<Resident>& resident, const Poll&) {
                resident->bind(context);
                resident->poll();
            }),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& context, std::unique_ptr<Resident>& resident, const schwi::PacketReceived& event) {
                    resident->bind(context);
                    require(event.payload.size() <= 192, "each transmission fits one radio frame");
                    resident->transport.handle_radio_receive(event.payload);
                }));
        return {simulation.add_device(device), simulation.add_device(device)};
    }
};

void verify_state(const Replica& replica, std::uint32_t frontier, std::uint32_t strength) {
    require(replica.progress().received[1] == frontier && replica.progress().committed == frontier &&
                replica.compacted_count() == frontier && replica.retained_operations() == 0,
            "all operation slots are free and absolute positions survived compaction");
    require(replica.view() == replica.committed_view() &&
                player::field_value(replica.view(), player::info::field_strength) == strength &&
                player::field_value(replica.view(), player::info::field_team) == 1 &&
                player::field_value(replica.view(), player::state::field_health) == 100 &&
                player::field_value(replica.view(), player::state::field_score) == frontier / 2 * strength,
            "original setup values and committed score survive compaction and replay");
    require(replica.stable_value(0) == frontier / 2 && replica.stable_component(0, 1) == frontier / 2,
            "stable counter and owner component survive compaction and replay");
}

void run_soak(const std::filesystem::path& archive) {
    Field field(archive);
    auto& authority = *field.resident(root).authority;
    auto& owner_resident = field.resident(owner);
    auto& device = *owner_resident.device;
    const auto strength = player::field_value(device.replica->view(), player::info::field_strength);
    Operation first{};
    std::uint32_t now = 0;
    std::uint32_t frontier = 0;
    for (std::uint32_t cycle = 0; cycle < cycles; ++cycle) {
        field.connect(false);
        field.run(now + 25);
        now += 25;
        std::array<Operation, operation_capacity> submitted;
        for (auto sequence = frontier + 1; sequence <= frontier + operation_capacity; ++sequence) {
            bayou::OperationId id;
            require(device.replica->submit(payload_for(sequence), now, {}, &id) == bayou::Result::Applied &&
                        id == bayou::OperationId{.origin = 1, .sequence = sequence},
                    "owner submits while partitioned");
            submitted[sequence - frontier - 1] = *device.replica->operation(id);
        }

        if (cycle == 0)
            first = submitted.front();

        require(device.replica->submit(payload_for(frontier + operation_capacity + 1), now) == bayou::Result::Full,
                "the owner keeps its four-record capacity limit");
        if (cycle % 5 == 0) {
            owner_resident.restart();
            for (const auto& operation : submitted) {
                const auto* recovered = device.replica->operation(operation.id);
                require(recovered && *recovered == operation, "an offline reboot restores the uncommitted suffix");
            }
        }

        field.run(now + 35);
        now += 35;
        require(authority.replica.progress().received[1] == frontier &&
                    device.replica->progress().committed == frontier,
                "a radio partition hides the newly submitted operations from the root");
        field.connect(true);
        field.run(now + 280);
        now += 280;
        if (authority.replica.progress().received[1] != frontier + operation_capacity)
            std::cerr << "cycle " << cycle << ", root received " << authority.replica.progress().received[1]
                      << ", expected " << frontier + operation_capacity << ", sends " << field.resident(root).sent
                      << "/" << owner_resident.sent << ", receives " << field.resident(root).received << "/"
                      << owner_resident.received << "\n";

        require(authority.replica.progress().received[1] == frontier + operation_capacity,
                "anti-entropy repairs the partition through loss, duplication and reordering");
        for (const auto& operation : submitted) {
            const auto* received = authority.replica.operation(operation.id);
            require(received && *received == operation, "each operation reaches the root unchanged");
        }

        // Retire the root's commits before the owner can receive them. The
        // live link must serve the absolute positions from the archive.
        frontier = authority.commit_and_compact(now, frontier);
        require(device.replica->progress().committed < frontier, "owner has yet to receive the new commits");
        field.run(now + 280);
        now += 280;
        require(device.replica->progress().committed == frontier, "owner repaired commits from cold history");
        require(device.journal->compact(*device.replica, frontier, can_forget) == bayou::WriteResult::Accepted,
                "owner checkpoints the compact image before reclaiming records");
        const auto revision = device.replica->publication_revision();
        field.connect(false);
        owner_resident.restart();
        require(device.replica->publication_revision() == revision, "recovery preserves publication revision");
        verify_state(authority.replica, frontier, strength);
        verify_state(*device.replica, frontier, strength);
        require(authority.replica.progress() == device.replica->progress() &&
                    authority.replica.view() == device.replica->view(),
                "owner and root converge after every partition and restart");
    }

    require(!authority.replica.operation(first.id) && !authority.replica.committed_id(0),
            "old exact records are gone from root hot memory");
    const auto* cold = authority.store.operation(first.id);
    require(cold && *cold == first && authority.store.committed_id(0) == first.id,
            "old operation and commit survive in the append-only archive");
    require(authority.evidence(1, first.payload) && !authority.evidence(1, payload_for(2)) &&
                !authority.evidence(frontier + 1, first.payload),
            "root validates late references against exact cold payloads");
    auto conflicting = first;
    conflicting.payload = payload_for(2);
    require(authority.store.receive(first, now) == bayou::Result::Duplicate &&
                authority.store.receive(conflicting, now) == bayou::Result::Invalid,
            "root checks late retransmissions against the archived original");
    std::uint32_t operations = 0;
    std::uint32_t commits = 0;
    require(authority.journal.archive_each([&](const Replica::RecordType& record, std::uint32_t) {
        if (const auto* operation = std::get_if<Operation>(&record)) {
            ++operations;
            require(operation->payload == payload_for(operation->id.sequence), "archive preserves original payloads");
        }

        if (const auto* commit = std::get_if<bayou::Commit>(&record)) {
            ++commits;
            require(*commit == bayou::Commit{.position = commits - 1, .id = {.origin = 1, .sequence = commits}},
                    "archive preserves the full commit order");
        }

        return true;
    }) && operations == frontier &&
                commits == frontier,
            "the append-only archive includes every admission");
    auto& root_resident = field.resident(root);
    require(root_resident.dropped + owner_resident.dropped > 0 &&
                root_resident.duplicates + owner_resident.duplicates > 0 &&
                root_resident.reordered + owner_resident.reordered > 0,
            "all delivery impairments were exercised");
    const auto peak = std::max(root_resident.peak, owner_resident.peak);
    require(peak > 0 && peak <= 192, "all transmitted frames fit the radio budget");

    const auto revision = authority.replica.publication_revision();
    root_resident.authority.reset();
    const RootHistory reopened(archive);
    verify_state(reopened.replica, frontier, strength);
    require(reopened.replica.publication_revision() == revision, "reopened root preserves its publication revision");
    const auto* original = reopened.store.operation(first.id);
    require(original && *original == first && reopened.store.committed_id(0) == first.id,
            "root reopening preserves exact historical lookups");
    std::cout << "Compaction Schwi: " << cycles << " cycles, " << frontier << " operations, peak frame " << peak
              << " bytes, root link RAM " << root_ram << " bytes, owner link RAM " << device_ram
              << " bytes, owner flash " << flash_bytes << " bytes\n";
}
} // namespace

int main() {
    const ArchivePath archive;
    run_soak(archive.file());
}
