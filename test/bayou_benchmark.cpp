#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/root_archive.hpp"
#include "bricks/tet/bayou/owner_link.hpp"
#ifndef BAYOU_STORAGE_BENCHMARK
#include "game.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <numeric>
#include <source_location>
#include <string_view>
#include <vector>

namespace {
namespace bayou = bricks::tet::bayou;
using bayou::Result;
using bayou::WriteResult;
using Clock = std::chrono::steady_clock;
constexpr bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::exit(1);
}

struct Samples {
    std::vector<std::uint64_t> ns;

    template <class Run> auto measure(Run&& run) {
        const auto start = Clock::now();
        auto result = run();
        const auto end = Clock::now();
        ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        return result;
    }

    void print() {
        require(!ns.empty(), "sample set must not be empty");
        std::ranges::sort(ns);
        const auto percentile = [&](std::size_t p) { return ns[(p * ns.size() + 99) / 100 - 1]; };
        const auto mean = std::accumulate(ns.begin(), ns.end(), 0.0) / ns.size();
        std::cout << "{\"samples\":" << ns.size() << ",\"mean_ns\":" << mean << ",\"p50_ns\":" << percentile(50)
                  << ",\"p95_ns\":" << percentile(95) << ",\"p99_ns\":" << percentile(99) << ",\"max_ns\":" << ns.back()
                  << '}';
    }
};

#ifdef BAYOU_STORAGE_BENCHMARK
using StoragePayload = bayou::WordPayload<1>;
using StorageState = std::array<std::uint32_t, 1>;
using StorageReplica = bayou::Replica<StorageState, StoragePayload, 1, 4, 1>;
using FlashJournal = bayou::NativeJournal<1, 1, 256>;
using ArchiveJournal = bayou::NativeJournal<1, 1, 256, 0, bayou::RootArchive>;
using Chronicler = bricks::chronicler::Chronicler;
constexpr bayou::Epoch<1> storage_epoch{.epoch = 91, .members = {1}, .authority = 0};
constexpr std::array storage_targets{bayou::Lattice::Counter};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr bayou::Application<StorageState, StoragePayload> storage_app{
    .initial = {},
    .check = nullptr,
    .apply = [](StorageState& state, const StoragePayload& payload, const auto&) { state[0] += payload[0]; },
};
constexpr auto forget_storage = +[](void*, const StorageReplica::OperationType&) { return true; };

void flash_benchmark(std::uint32_t rounds) {
    esp_partition_t flash(4 * 4096);
    Samples compact, recover;
    for (std::uint32_t i = 1; i <= rounds; ++i) {
        auto log = Chronicler::load_or_create(&flash, 1, false);
        FlashJournal journal(log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(recover.measure([&] { return journal.recover(replica); }), "recover durable flash history");
        require(replica.view()[0] == i - 1 && replica.compacted_count() == i - 1 && replica.stable_value(0) == i - 1,
                "flash recovery preserves exact state and stable total");
        auto submit = replica.submit({1}, i, increment);
        if (submit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate flash before append");
            submit = replica.submit({1}, i, increment);
        }

        require(submit == Result::Applied, "flash admission succeeds");
        auto commit = replica.commit(i);
        if (commit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate flash before commit");
            commit = replica.commit(i);
        }

        require(commit == Result::Applied, "flash commit succeeds");
        require(compact.measure([&] { return journal.compact(replica, i, forget_storage); }) == WriteResult::Accepted,
                "persist flash compaction");
        require(replica.retained_operations() == 0 && replica.committed_view()[0] == i &&
                    replica.stable_component(0, 0) == i,
                "flash checkpoint retires only durable records");
    }

    {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "can reopen latest flash checkpoint");
        FlashJournal journal(*log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(journal.recover(replica) && replica.view()[0] == rounds, "last flash checkpoint survives reopen");
    }

    std::cout << "{\"profile\":\"nor_journal\",\"rounds\":" << rounds << ",\"compact\":";
    compact.print();
    std::cout << ",\"recover\":";
    recover.print();
    std::cout << "}\n";
}

void flash_power_cut() {
    esp_partition_t baseline(4 * 4096);
    {
        auto log = Chronicler::create(&baseline, 1, false);
        FlashJournal journal(log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(journal.recover(replica) && replica.submit({1}, 1, increment) == Result::Applied &&
                    replica.commit(1) == Result::Applied && replica.submit({1}, 2, increment) == Result::Applied,
                "prepare committed prefix with tentative suffix before interruption");
    }

    Samples recover;
    unsigned old_images = 0, new_images = 0;
    for (int cut = 0; cut < 15; ++cut) {
        auto flash = baseline;
        {
            auto log = Chronicler::load(&flash, 1, false);
            require(log.has_value(), "open interruption baseline");
            FlashJournal journal(*log, storage_epoch.epoch);
            StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                                   &journal);
            require(journal.recover(replica), "recover interruption baseline");
            flash.writes_until_failure = cut;
            const auto outcome = journal.compact(replica, 1, forget_storage);
            require(outcome == WriteResult::Accepted || outcome == WriteResult::Fault, "inject one write failure");
            if (outcome == WriteResult::Fault)
                require(replica.compacted_count() == 0 && replica.retained_operations() == 2,
                        "failed checkpoint leaves live history intact");
        }

        flash.writes_until_failure = -1;
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "open flash after interruption");
        FlashJournal journal(*log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(recover.measure([&] { return journal.recover(replica); }) && replica.view()[0] == 2 &&
                    replica.committed_view()[0] == 1 && replica.stable_value(0) == 2,
                "interrupted replacement recovers the complete committed and tentative state");
        if (replica.compacted_count() == 0 && replica.retained_operations() == 2)
            ++old_images;
        else if (replica.compacted_count() == 1 && replica.retained_operations() == 1)
            ++new_images;
        else
            require(false, "checkpoint is wholly old or wholly new");
    }

    require(old_images > 0 && new_images > 0, "exercise both outcomes of atomic replacement");
    std::cout << "{\"profile\":\"nor_power_cut\",\"old_images\":" << old_images << ",\"new_images\":" << new_images
              << ",\"recover\":";
    recover.print();
    std::cout << "}\n";
}

class TemporaryArchive {
  public:
    explicit TemporaryArchive(const std::filesystem::path& directory) {
        auto pattern = (directory / "archive-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create archive benchmark directory");
        path = std::filesystem::path(pattern) / "root";
    }

    ~TemporaryArchive() {
        std::error_code error;
        std::filesystem::remove_all(path.parent_path(), error);
    }

    std::filesystem::path path;
};

struct ArchiveLookup {
    ArchiveJournal& journal;
    static bool find(void* object, bayou::OperationId id, StorageReplica::OperationType& operation) {
        auto& self = *static_cast<ArchiveLookup*>(object);
        bool found = false;
        self.journal.archive_each([&](const auto& record, auto) {
            const auto* candidate = std::get_if<StorageReplica::OperationType>(&record);
            if (!candidate || candidate->id != id)
                return true;

            operation = *candidate;
            found = true;
            return false;
        });
        return found;
    }
};

void archive_benchmark(const std::filesystem::path& directory, std::uint32_t rounds, bool smoke) {
    TemporaryArchive archive(directory);
    constexpr auto file_limit = 4 * 1024 * 1024;
    Samples append, commit, compact, hot, cold, reopen;
    {
        bayou::RootArchiveFile file(archive.path, file_limit);
        ArchiveJournal journal(file, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, ArchiveJournal::persist,
                               &journal);
        ArchiveLookup lookup{.journal = journal};
        replica.bind_archive_lookup(&ArchiveLookup::find, &lookup);
        require(journal.recover(replica), "initialize durable root archive");
        for (std::uint32_t i = 1; i <= rounds; ++i) {
            require(append.measure([&] { return replica.submit({1}, i, increment); }) == Result::Applied,
                    "archive admits exactly one operation");
            require(commit.measure([&] { return replica.commit(i); }) == Result::Applied, "archive commits admission");
            if (i == rounds) {
                for (int sample = 0; sample < (smoke ? 3 : 61); ++sample)
                    require(hot.measure([&] { return replica.stable_has({.origin = 0, .sequence = i}); }),
                            "retained proof is exact");
            }

            require(compact.measure([&] { return journal.compact(replica, i, forget_storage); }) ==
                        WriteResult::Accepted,
                    "persist archive compaction");
            require(replica.retained_operations() == 0 && replica.view()[0] == i && replica.stable_value(0) == i &&
                        replica.compacted_count() == i,
                    "archive totals survive retirement");
        }

        for (int sample = 0; sample < (smoke ? 3 : 61); ++sample)
            require(cold.measure([&] { return replica.stable_has({.origin = 0, .sequence = rounds}); }),
                    "exact proof from archive tail");

        require(!replica.stable_has({.origin = 0, .sequence = rounds + 1}),
                "no proof is invented for an unknown operation");
    }

    for (int sample = 0; sample < (smoke ? 3 : 11); ++sample) {
        bayou::RootArchiveFile file(archive.path, file_limit);
        ArchiveJournal journal(file, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, ArchiveJournal::persist,
                               &journal);
        require(reopen.measure([&] { return journal.recover(replica); }) && replica.view()[0] == rounds &&
                    replica.stable_value(0) == rounds && replica.compacted_count() == rounds,
                "restore exact tail state from root archive");
    }

    std::cout << "{\"profile\":\"root_archive\",\"operations\":" << rounds << ",\"frames\":" << 3 * rounds
              << ",\"archive_bytes\":" << std::filesystem::file_size(archive.path)
              << ",\"file_limit_bytes\":" << file_limit << ",\"durable_append\":";
    append.print();
    std::cout << ",\"durable_commit\":";
    commit.print();
    std::cout << ",\"durable_compact\":";
    compact.print();
    std::cout << ",\"retained_proof\":";
    hot.print();
    std::cout << ",\"archive_tail_proof\":";
    cold.print();
    std::cout << ",\"recover\":";
    reopen.print();
    std::cout << "}\n";
}
#endif

#ifndef BAYOU_STORAGE_BENCHMARK
namespace fixture = tet_generated_game;
#if defined(BAYOU_BENCH_SURVIVAL)
namespace player = fixture::class_player;
constexpr auto game_name = "survival";
constexpr auto refill = player::operation_refuel;
constexpr auto play = player::operation_explore;
constexpr auto drain = player::operation_drainFuel;
constexpr auto report = player::operation_reportMappedRoute;
constexpr std::array<std::uint32_t, 3> input{3, 2, 1};
constexpr std::array<std::uint32_t, 3> maximum_input{8, 10, 10};
#elif defined(BAYOU_BENCH_TERRITORY)
namespace player = fixture::class_station;
constexpr auto game_name = "territory";
constexpr auto refill = player::operation_receiveOre;
constexpr auto play = player::operation_fabricate;
constexpr auto drain = player::operation_seizeOre;
constexpr auto report = player::operation_reportShipment;
constexpr std::array<std::uint32_t, 3> input{4, 2, 3};
constexpr std::array<std::uint32_t, 3> maximum_input{16, 10, 10};
#elif defined(BAYOU_BENCH_QUEST)
namespace player = fixture::class_player;
constexpr auto game_name = "quest";
constexpr auto refill = player::operation_recharge;
constexpr auto play = player::operation_completeQuest;
constexpr auto drain = player::operation_blackout;
constexpr auto report = player::operation_recordQuest;
constexpr auto input = [] {
    std::array<std::uint32_t, 24> words;
    words.fill(1);
    words.front() = 4;
    words[22] = 2;
    words[23] = 5;
    return words;
}();
constexpr auto maximum_input = [] {
    std::array<std::uint32_t, 24> words;
    words.fill(10);
    words.front() = 12;
    words[22] = 5;
    words[23] = 20;
    return words;
}();
#endif
constexpr auto payload_words = player::event_payload_words;
using Codec = bayou::PacketCodec<2, payload_words>;
using Envelope = bayou::LinkEnvelope<>;
using RadioLink = bayou::OwnerLink<payload_words>;
using Operation = Codec::Record;
using State = player::GameDefinition::State;
using Journal = bayou::NativeJournal<2, payload_words, 2048, player::setup_word_count>;
constexpr auto app = player::bootstrap_application();
constexpr auto drain_payload = player::pack_event_payload(drain, {}).value();
constexpr std::array actions{
    drain_payload,
    player::pack_event_payload(refill, {}).value(),
    player::pack_event_payload(play, input).value(),
    player::pack_event_payload(report, {}).value(),
};
constexpr auto operation_descriptor = app.resolve_stable(actions.back()).value();
constexpr auto report_target = operation_descriptor.target;
static_assert(operation_descriptor.authorization == bayou::Authorization::Unconditional &&
              operation_descriptor.value == 1 && player::targets[report_target] == bayou::Lattice::Counter);
static_assert(RadioLink::max_packet_bytes + bayou::link_transport_header_bytes <= bayou::link_frame_bytes);

struct Wire {
    bayou::LinkAddress address;
    Codec codec;
    std::size_t maximum_frame = 0;
    std::uint64_t frame_count = 0;

    template <class Value> Value round_trip(const Value& value) {
        std::array<std::uint8_t, bayou::link_datagram_bytes> buffer{};
        const auto size = codec.encode(value, Envelope::payload_buffer(buffer));
        require(size.has_value(), "encode complete native packet");
        const auto datagram = std::span(buffer).first(*size + Envelope::header_bytes);
        require(Envelope::write_header(address, datagram), "write owner-link address");
        const auto frame = Envelope::decode(datagram);
        require(frame && frame->address == address, "decode matching owner-link address");
        const auto decoded = codec.decode(frame->payload);
        require(decoded && std::get_if<Value>(&*decoded) && std::get<Value>(*decoded) == value,
                "whole frame round-trip is lossless");
        const auto on_air = datagram.size() + bayou::link_transport_header_bytes;
        require(on_air <= bayou::link_frame_bytes, "whole frame fits radio without fragmentation");
        maximum_frame = std::max(maximum_frame, on_air);
        ++frame_count;
        return std::get<Value>(*decoded);
    }
};

std::size_t upper_bound_frame_probe() {
    const auto top = std::numeric_limits<std::uint32_t>::max();
    Wire wire{.address = {.owner = top, .class_id = player::class_code}, .codec = Codec(top, app.resolve_stable)};
    const auto full_payload = player::pack_event_payload(play, maximum_input).value();
    const Operation operation{.id = {.origin = 1, .sequence = top - 1},
                              .timestamp = top,
                              .dependencies = {top - 2, top - 2},
                              .payload = full_payload,
                              .stable = app.resolve_stable(full_payload).value()};
    wire.round_trip(operation);
    wire.round_trip(bayou::Progress<2>{.received = {top, top}, .committed = top, .sealed = {top, top}});
    wire.round_trip(bayou::Commit{.position = top - 1, .id = {.origin = 1, .sequence = top}});
    wire.round_trip(bayou::Watermark{.origin = 1, .sequence = top, .timestamp = top});
    return wire.maximum_frame;
}

bayou::ExecutionContext execution(const bayou::Epoch<2>& epoch, const Operation& operation, bool late = false) {
    return {.id = operation.id,
            .timestamp = operation.timestamp,
            .late = late,
            .reason = late ? bayou::Reason::Late : bayou::Reason::None,
            .epoch = epoch.epoch,
            .origin_identity = epoch.members[operation.id.origin],
            .owner_identity = epoch.members.back()};
}

// The direct interpreter has no replica or network state. The benchmark supplies
// the expected order and late flag, including the authority's prior commitment.
void interpret(const player::GameDefinition& rule, State& state, const bayou::Epoch<2>& epoch,
               const Operation& operation, bool late) {
    const auto& payload = operation.payload;
    auto context = execution(epoch, operation, late);
    const bool passes = rule.check(state, payload.front(), context, payload);
    const auto prior = state;
    if (late || !passes) {
        if (!late)
            context.reason = bayou::Reason::DependencyCheck;

        require(rule.reconcile(state, payload.front(), context, payload), "expected fixture reconciliation succeeds");
    } else {
        require(rule.apply(state, payload.front(), context, payload), "expected fixture application succeeds");
    }

    if (payload.front() != play)
        return;

    const auto delta = [&](std::uint32_t field) { return state[field - 1] - prior[field - 1]; };
#if defined(BAYOU_BENCH_SURVIVAL)
    const auto finds = [&](unsigned index) {
        return rule.capture(play, player::captures_explore::capture_finds, index, context, payload).value();
    };
    require(delta(player::state::field_ore) == finds(0) && delta(player::state::field_food) == finds(1) &&
                delta(player::state::field_scrap) == finds(2) &&
                delta(player::state::field_campSupplies) == input[1] + input[2] &&
                delta(player::state::field_sectorsSurveyed) == 1,
            "exploration preserves all finds and route supplies");
#elif defined(BAYOU_BENCH_TERRITORY)
    const auto bonus = rule.capture(play, player::captures_fabricate::capture_bonus, 0, context, payload).value();
    require(delta(player::state::field_components) == input[1] + input[2] + bonus,
            "fabrication preserves both shipment entries and random bonus");
#elif defined(BAYOU_BENCH_QUEST)
    std::uint32_t reward = input[23];
    for (unsigned index = 0; index < 3; ++index)
        reward += rule.capture(play, player::captures_completeQuest::capture_bonus, index, context, payload).value();

    require(delta(player::state::field_cargoExported) == 21 && delta(player::state::field_questsCompleted) == 1 &&
                delta(player::state::field_reputation) == input[22] && delta(player::state::field_reward) == reward,
            "quest preserves every cargo slot and all rewards");
#endif
}

struct GameMetrics {
    std::uint64_t owner_events = 0, authority_events = 0, complex_events = 0, late_events = 0;
    std::uint64_t duplicate_deliveries = 0, stable_total = 0, frames = 0;
    std::size_t maximum_frame = 0, largest_replay = 0, largest_late_replay = 0;
    Samples receive, gap_release, late_gap_release, commit, compact;
};

template <std::size_t Capacity>
using History = bayou::Replica<State, player::EventPayload, 2, Capacity, player::targets.size()>;

template <std::size_t Capacity>
void run_owner(std::uint32_t owner, std::uint32_t events, const fixture::EnvironmentInitial& environment,
               const std::array<bayou::SetupEntry, fixture::bundle_keys.size()>& bundle, GameMetrics& metrics) {
    using Replica = History<Capacity>;
    constexpr auto forget = +[](void*, const Operation&) { return true; };
    const bayou::Epoch<2> epoch{.epoch = 91, .members = {1, owner}, .authority = 0};
    const auto initial = player::resolve_initial(
        {.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(owner)}, .run_seed = 7321, .row = bundle}, environment);
    require(initial && player::valid_initial(*initial), "resolve generated owner-specific setup");
    const auto rules = player::bind_game(*initial);
    Replica root(epoch, 0, app, player::targets, immediate);
    require(root.initialize(initial->fields, initial->targets), "install generated setup once");
    Wire wire{.address = {.owner = owner, .class_id = player::class_code},
              .codec = Codec(epoch.epoch, app.resolve_stable)};
    State expected = initial->fields;
    std::uint32_t now = 0, timestamp = 0, owner_sequence = 0, root_sequence = 0, reports = 0;
    for (std::uint32_t batch = 0; owner_sequence < events; ++batch) {
        // Vary the starting order across owners so both replay paths reach
        // their capacity even when one owner's link is short.
        const bool late_batch = (batch + owner) % 2 == 1;
        const auto count = std::min<std::uint32_t>(events - owner_sequence, Capacity - late_batch);
        std::array<Operation, Capacity> pending{};
        auto offline = expected;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto sequence = owner_sequence + i + 1;
            const auto& payload = actions[(sequence - 1) % actions.size()];
            auto& op = pending[i];
            op = {{1, sequence},
                  timestamp + i + 1,
                  {root_sequence, sequence - 1},
                  payload,
                  app.resolve_stable(payload).value()};
            require(rules.admit(offline, payload.front(), execution(epoch, op), payload),
                    "offline owner can generate each operation under its own visible state");
            interpret(rules, offline, epoch, op, false);
            if (payload.front() == play)
                ++metrics.complex_events;
        }

        if (late_batch) {
            const auto seal_timestamp = timestamp + count;
            require(root.seal(seal_timestamp, ++now) == Result::Applied, "create a newer authority timestamp");
            wire.round_trip(*root.latest_seal(0));
            bayou::OperationId id;
            require(root.submit(drain_payload, ++now, {}, &id) == Result::Applied && id.sequence == ++root_sequence,
                    "apply generated drain while owner is disconnected");
            const auto op = wire.round_trip(*root.operation(id));
            require(op.timestamp == seal_timestamp + 1, "authority operation is newer than the offline batch");
            interpret(rules, expected, epoch, op, false);
            bayou::Commit drain_commit;
            require(metrics.commit.measure([&] { return root.commit(++now, &drain_commit); }) == Result::Applied &&
                        drain_commit.id == id,
                    "commit newer authority operation before old owner events arrive");
            wire.round_trip(drain_commit);
            ++metrics.authority_events;
        }

        const auto before_replay = expected;
        for (std::uint32_t i = count; i != 0; --i) {
            const auto op = wire.round_trip(pending[i - 1]);
            auto& times = i != 1 ? metrics.receive : (late_batch ? metrics.late_gap_release : metrics.gap_release);
            require(times.measure([&] { return root.receive(op, ++now); }) == Result::Applied,
                    "accept owner event from binary frame");
            if (i != 1)
                require(root.view() == before_replay, "unresolved reversed suffix cannot execute");
        }

        metrics.largest_replay = std::max<std::size_t>(metrics.largest_replay, count);
        if (late_batch)
            metrics.largest_late_replay = std::max<std::size_t>(metrics.largest_late_replay, count);

        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& op = pending[i];
            interpret(rules, expected, epoch, op, late_batch);
            if (op.payload.front() == report)
                ++reports;
        }

        const auto stable = initial->targets[report_target] + reports;
        require(root.view() == expected && root.stable_value(report_target) == stable &&
                    root.stable_component(report_target, 1) == reports,
                "released owner events match direct action replay and exact stable totals");
        const auto before_duplicate = root.progress();
        require(root.receive(wire.round_trip(pending[count - 1]), ++now) == Result::Duplicate &&
                    root.progress() == before_duplicate && root.view() == expected &&
                    root.stable_value(report_target) == stable,
                "duplicate cannot execute or contribute twice");
        ++metrics.duplicate_deliveries;
        for (std::uint32_t i = 0; i < count; ++i) {
            bayou::Commit commit;
            require(metrics.commit.measure([&] { return root.commit(++now, &commit); }) == Result::Applied &&
                        commit.id == pending[i].id,
                    "commit released events in owner chain order");
            wire.round_trip(commit);
        }

        owner_sequence += count;
        timestamp += count + late_batch;
        metrics.late_events += late_batch ? count : 0;
        require(root.committed_view() == expected && root.progress().committed == owner_sequence + root_sequence,
                "authority commits agree with direct expected state and positions");

        // This CPU profile models a verified archive frontier. Durable I/O and
        // exact archived lookups are measured separately in the storage profile.
        typename Replica::Compaction plan;
        require(metrics.compact.measure([&] {
            return root.prepare_compaction(owner_sequence + root_sequence, plan, forget) == Result::Applied &&
                   root.apply_compaction(plan);
        }),
                "retire committed capacity for the next burst");
        require(root.retained_operations() == 0 && root.view() == expected &&
                    root.stable_component(report_target, 1) == reports,
                "compaction preserves the validated state");
        require(root.receive(wire.round_trip(pending[count - 1]), ++now) == Result::Obsolete &&
                    root.view() == expected && root.stable_value(report_target) == stable,
                "compacted redelivery cannot change state");
        ++metrics.duplicate_deliveries;
        wire.round_trip(root.progress());
    }

    require(reports == events / actions.size(), "expected report count for owner");
    metrics.owner_events += owner_sequence;
    metrics.stable_total += reports;
    metrics.frames += wire.frame_count;
    metrics.maximum_frame = std::max(metrics.maximum_frame, wire.maximum_frame);
}

template <std::size_t Capacity>
void game_benchmark(unsigned devices, std::uint32_t events, std::size_t boundary_frame) {
    using Replica = History<Capacity>;
    std::array<bayou::SetupEntry, fixture::bundle_keys.size()> bundle{};
    for (std::size_t i = 0; i < bundle.size(); ++i)
        bundle[i] = {.key = static_cast<std::uint32_t>(i + 1), .value = 1};

    const auto environment = fixture::resolve_environment({.mac = {0, 0, 0, 0, 0, 1}, .run_seed = 7321, .row = bundle});
    require(environment.has_value(), "resolve generated authority environment");
    GameMetrics metrics;
    const auto owners = devices - 1;
    for (unsigned i = 0; i < owners; ++i)
        run_owner<Capacity>(i + 2, events / owners + (i < events % owners), *environment, bundle, metrics);

    require(metrics.owner_events == events, "deliver the complete workload");
    require(metrics.largest_replay == Capacity && metrics.largest_late_replay == Capacity - 1,
            "exercise full normal retention and maximum late replay beside an authority event");
    // Estimate visible fixed buffers for one deployed owner history. Keep two
    // order arrays for commit -> replay and two plans for compact -> prepare.
    constexpr auto scratch_bytes = 2 * sizeof(typename Replica::Compaction) + bayou::link_datagram_bytes +
                                   Capacity * (sizeof(bool) + 2 * sizeof(std::uint16_t)) + 3 * sizeof(State);
    constexpr auto fixed_bytes = sizeof(Replica) + sizeof(Journal) + sizeof(RadioLink);
    std::cout << "{\"profile\":\"" << game_name << "\",\"devices\":" << devices
              << ",\"execution\":\"sequential_independent_owner_links\""
              << ",\"capacity\":" << Capacity << ",\"owner_events\":" << metrics.owner_events
              << ",\"authority_events\":" << metrics.authority_events
              << ",\"complex_events\":" << metrics.complex_events << ",\"late_events\":" << metrics.late_events
              << ",\"stable_total\":" << metrics.stable_total
              << ",\"duplicate_redeliveries\":" << metrics.duplicate_deliveries
              << ",\"largest_replay\":" << metrics.largest_replay
              << ",\"largest_late_replay\":" << metrics.largest_late_replay << ",\"frames\":" << metrics.frames
              << ",\"max_workload_frame_bytes\":" << metrics.maximum_frame
              << ",\"max_probe_frame_bytes\":" << boundary_frame
              << ",\"codec_bound_frame_bytes\":" << RadioLink::max_packet_bytes + bayou::link_transport_header_bytes
              << ",\"fragmented_frames\":0,\"replica_bytes\":" << sizeof(Replica)
              << ",\"journal_bytes\":" << sizeof(Journal) << ",\"link_bytes\":" << sizeof(RadioLink)
              << ",\"estimated_scratch_bytes\":" << scratch_bytes
              << ",\"estimated_total_bytes\":" << fixed_bytes + scratch_bytes
              << ",\"exceeds_60kib\":" << (fixed_bytes + scratch_bytes > 60 * 1024 ? "true" : "false")
              << ",\"reverse_pending_receive\":";
    metrics.receive.print();
    std::cout << ",\"gap_release_replay\":";
    metrics.gap_release.print();
    std::cout << ",\"late_gap_release_replay\":";
    metrics.late_gap_release.print();
    std::cout << ",\"commit\":";
    metrics.commit.print();
    std::cout << ",\"in_memory_compact\":";
    metrics.compact.print();
    std::cout << "}\n";
}
#endif

} // namespace

int main(int argc, char** argv) {
    bool smoke = false;
#ifdef BAYOU_STORAGE_BENCHMARK
    auto archive_dir = std::filesystem::temp_directory_path();
#else
    std::uint32_t events = 12000;
#endif
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "--smoke")
            smoke = true;
#ifdef BAYOU_STORAGE_BENCHMARK
        else if (argument == "--archive-dir" && i + 1 < argc)
            archive_dir = argv[++i];
#else
        else if (argument == "--events" && i + 1 < argc) {
            char* end = nullptr;
            const auto value = std::strtoul(argv[++i], &end, 10);
            require(*end == '\0' && value >= 10000 && value <= 1000000, "--events must be from 10000 to 1000000");
            events = static_cast<std::uint32_t>(value);
        }
#endif
        else
            require(false, "unknown benchmark argument");
    }
#ifdef BAYOU_STORAGE_BENCHMARK
    flash_benchmark(smoke ? 20 : 1000);
    flash_power_cut();
    if (smoke)
        archive_benchmark(archive_dir, 4, true);
    else
        for (const auto count : {100, 1000, 10000})
            archive_benchmark(archive_dir, count, false);
#else
    const auto boundary_frame = upper_bound_frame_probe();
    if (smoke)
        game_benchmark<4>(4, 36, boundary_frame);
    else
        for (const auto devices : {16, 64}) {
            game_benchmark<4>(devices, events, boundary_frame);
            game_benchmark<16>(devices, events, boundary_frame);
            game_benchmark<64>(devices, events, boundary_frame);
            game_benchmark<128>(devices, events, boundary_frame);
        }
#endif
}
