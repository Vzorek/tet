#include "bricks/tet/bayou/session.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

/*
 * An owner history has `session_window` RAM slots, and its journal admits an operation only while the compact
 * checkpoint that would replace the image still fits one 4,079-byte record with it, counting real record sizes and
 * the real commit each pending operation will need. These tests fill histories with small, worst-case and mixed
 * operations and check the exact counts, compaction, recovery and peer backpressure. They also print the host RAM
 * of one device session.
 */
namespace {

namespace bayou = bricks::tet::bayou;
namespace limits = bayou::device_limits;
using bayou::Result;
using bayou::WriteResult;
using bricks::chronicler::Chronicler;

using State = bayou::SessionGame::State;
using Payload = std::array<std::uint8_t, limits::payload_bytes>;
using Journal = bayou::DeviceJournal;
using Codec = bayou::PacketCodec<limits::members, limits::payload_bytes>;
using Replica = bayou::Replica<State, Payload, limits::members, bayou::session_window, limits::targets, limits::seals>;
// One more seal than the device keeps: the extra one is retired by the compaction under test.
using SealReplica =
    bayou::Replica<State, Payload, limits::members, bayou::session_window, limits::targets, limits::seals + 1>;
using SetupBytes = std::span<std::uint8_t, bayou::SessionGame::setup_bytes>;
using SetupValues = std::span<const std::uint8_t, bayou::SessionGame::setup_bytes>;

constexpr std::uint32_t max_word = 0xffff'ffff;
// Smallest value whose varint takes five bytes.
constexpr std::uint32_t base = 1u << 28;
constexpr std::size_t record_header_bytes = 6;
constexpr std::size_t prefix_bytes = 8 + 4 * limits::members + 2 + bayou::SessionGame::setup_bytes;
constexpr std::size_t fields_bytes = Journal::compaction_bytes(limits::state_bytes, limits::targets);
constexpr bayou::Epoch<2> worst_epoch{.epoch = max_word, .members = {11, 22}, .authority = 0};
constexpr bayou::Epoch<2> epoch{.epoch = 7, .members = {11, 22}, .authority = 0};
constexpr bayou::Application<State, Payload> application{
    .initial = {},
    .apply = [](State&, const Payload&, const bayou::ExecutionContext&) {},
    .requires_initialization = true,
};
constexpr bayou::CommitPolicy never{.select = bayou::CommitPolicy::watermark};
constexpr bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::immediate};
constexpr std::size_t flash_bytes = 8 * 4096;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

bool forget(void*, const auto&) {
    return true;
}

template <class Target> bool recover(Journal& journal, Target& replica) {
    return journal.recover(
        replica,
        [](SetupBytes bytes) {
            std::ranges::fill(bytes, 0xff);
            return true;
        },
        [](Target& target, SetupValues) {
            const std::array<std::uint32_t, limits::targets> stable{};
            return target.initialize(State{}, stable);
        });
}

static_assert(Codec::max_payload_bytes == limits::payload_bytes);

std::array<bayou::Lattice, limits::targets> maxima() {
    std::array<bayou::Lattice, limits::targets> targets{};
    targets.fill(bayou::Lattice::Maximum);
    return targets;
}

/** One device's flash, journal and replica; `restart` rebuilds the last two from flash as a power cycle does. */
class Device {
  public:
    Device(bayou::Origin local, bayou::CommitPolicy policy) : m_local(local), m_policy(policy) {
        m_log.emplace(Chronicler::create(&m_flash, 1, false));
        start();
    }

    void restart() {
        m_replica.reset();
        m_journal.reset();
        m_log.reset();
        auto log = Chronicler::load(&m_flash, 1, false);
        require(log.has_value(), "reload the device's log");
        m_log.emplace(std::move(*log));
        start();
    }

    Journal& journal() {
        return *m_journal;
    }

    Replica& replica() {
        return *m_replica;
    }

    const Replica& replica() const {
        return *m_replica;
    }

    /// The device's next receipt time.
    bayou::TimePoint tick() {
        return ++m_now;
    }

    /// Bytes the admission check adds up: the compact image plus the reserve for owed commits.
    std::size_t charged() const {
        return m_journal->compact_image_bytes() + m_journal->reserved_bytes();
    }

  private:
    esp_partition_t m_flash{flash_bytes};
    std::optional<Chronicler> m_log;
    std::optional<Journal> m_journal;
    std::optional<Replica> m_replica;
    bayou::Origin m_local;
    bayou::CommitPolicy m_policy;
    bayou::TimePoint m_now = 0;

    void start() {
        m_journal.emplace(*m_log, epoch.epoch);
        m_replica.emplace(epoch, m_local, application, maxima(), m_policy, Journal::persist, &*m_journal);
        require(recover(*m_journal, *m_replica), "recover the device's journal");
    }
};

Payload small_payload() {
    Payload payload{};
    payload[0] = 1;
    payload[1] = 2;
    return payload;
}

Payload large_payload() {
    Payload payload{};
    payload.fill(0xff);
    return payload;
}

/** Image bytes of a retained operation and of the commit reserved for it, encoded independently of the journal. */
struct Cost {
    std::size_t record;
    std::size_t reserve;
};

Cost cost_of(const Replica::OperationType& operation) {
    const Codec codec(epoch.epoch);
    std::array<std::uint8_t, Codec::max_packet_bytes> packet{};
    const auto record = codec.encode(operation, packet);
    const bayou::Commit commit{.position = max_word - 1, .id = operation.id};
    const auto reserve = codec.encode(commit, packet);
    require(record && reserve, "encode the operation and its commit");
    return {.record = record_header_bytes + *record, .reserve = record_header_bytes + *reserve};
}

/** Submit `payloads` in turn until the journal refuses one; returns how many were admitted. */
std::size_t fill(Device& device, auto&& payload_for) {
    std::size_t admitted = 0;
    while (true) {
        const auto result = device.replica().submit(payload_for(admitted), device.tick());
        if (result == Result::Full)
            return admitted;

        require(result == Result::Applied, "admit an operation until the checkpoint is full");
        ++admitted;
    }
}

/**
 * How many of the device's operations fit the checkpoint, from the empty compact image the journal starts with, each
 * at the cost the codec gives it. The refused operation, never stored, costs what the admitted one `period` before it
 * did: the payloads repeat with that period and no varint grows meanwhile.
 */
std::size_t predicted(const Device& device, std::size_t admitted, std::size_t period) {
    std::vector<Cost> costs;
    for (std::uint32_t k = 1; k <= admitted; ++k)
        costs.push_back(cost_of(*device.replica().operation({.origin = 1, .sequence = k})));

    costs.push_back(costs[costs.size() - period]);

    std::size_t used = prefix_bytes + fields_bytes;
    std::size_t count = 0;
    for (const auto cost : costs) {
        if (used + cost.record + cost.reserve > limits::checkpoint_bytes)
            break;

        used += cost.record + cost.reserve;
        ++count;
    }

    return count;
}

/** Deliver the root's commits for the device's first `count` operations. */
void commit_from_root(Device& device, std::uint32_t count) {
    for (std::uint32_t k = 0; k < count; ++k) {
        const bayou::Commit commit{.position = k, .id = {.origin = 1, .sequence = k + 1}};
        require(device.replica().receive(commit, device.tick()) == Result::Applied, "a pending commit always fits");
    }
}

void small_events_fill_the_checkpoint() {
    Device device(1, never);
    const auto admitted = fill(device, [](std::size_t) { return small_payload(); });
    const auto small = cost_of(*device.replica().operation({.origin = 1, .sequence = 2}));
    require(admitted == predicted(device, admitted, 1), "admit exactly what the checkpoint holds");
    require(admitted == 106, "small events: 106 operations");
    require(small.record == 16 && small.reserve == 15, "a small event costs its 16-byte record and 15-byte commit");
    require(device.replica().retained_operations() == admitted, "every admitted operation is retained");
    require(device.charged() <= limits::checkpoint_bytes &&
                device.charged() + small.record + small.reserve > limits::checkpoint_bytes,
            "the refused operation is the first that does not fit");

    commit_from_root(device, static_cast<std::uint32_t>(admitted));
    require(device.journal().compact(device.replica(), device.replica().progress().committed,
                                     forget<Replica::OperationType>) == WriteResult::Accepted,
            "the full window compacts");
    require(device.replica().retained_operations() == 0 && device.journal().reserved_bytes() == 0 &&
                device.journal().image_bytes() == prefix_bytes + fields_bytes,
            "compaction leaves only the prefix and the compaction fields");
    require(device.replica().submit(small_payload(), device.tick()) == Result::Applied, "compaction frees the window");

    const auto charged = device.charged();
    device.restart();
    require(device.charged() == charged && device.journal().compact_image_bytes() == device.journal().image_bytes(),
            "recovery of a compact checkpoint knows it already carries the compaction fields");
    std::cout << "small events (" << small.record << " B record + " << small.reserve
              << " B commit reserve): " << admitted << " retained, " << device.journal().image_bytes()
              << " B after compaction\n";
}

void mixed_events_are_counted_at_their_size() {
    Device device(1, never);
    const auto payload_for = [](std::size_t k) { return k % 3 == 2 ? large_payload() : small_payload(); };
    const auto admitted = fill(device, payload_for);
    const auto small = cost_of(*device.replica().operation({.origin = 1, .sequence = 2}));
    const auto large = cost_of(*device.replica().operation({.origin = 1, .sequence = 3}));
    require(large.record > small.record + 30, "large events are larger");
    require(admitted == predicted(device, admitted, 3), "admit exactly what the checkpoint holds of mixed sizes");
    std::cout << "mixed events: " << admitted << " retained\n";
    require(admitted == 53, "mixed events: 53 operations");

    commit_from_root(device, static_cast<std::uint32_t>(admitted));
    require(device.journal().compact(device.replica(), device.replica().progress().committed,
                                     forget<Replica::OperationType>) == WriteResult::Accepted,
            "the mixed window compacts");
    std::cout << "mixed events (two of " << small.record << " B, one of " << large.record << " B): " << admitted
              << " retained\n";
}

/** Fill, commit part, optionally restart, then fill again: returns the total admitted. */
std::size_t refill(bool restart) {
    Device device(1, never);
    const auto first = fill(device, [](std::size_t) { return small_payload(); });
    commit_from_root(device, static_cast<std::uint32_t>(first / 2));
    const auto image = device.journal().image_bytes();
    const auto compact = device.journal().compact_image_bytes();
    const auto reserved = device.journal().reserved_bytes();

    if (restart) {
        device.restart();
        require(device.journal().image_bytes() == image && device.journal().compact_image_bytes() == compact &&
                    device.journal().reserved_bytes() == reserved,
                "recovery restores the image, compact image and commit reserve byte for byte");
        require(device.replica().retained_operations() == first, "recovery restores every retained operation");
    }

    // Each commit frees its reserve less the commit record, so a few more operations fit.
    const auto second = fill(device, [](std::size_t) { return small_payload(); });
    require(second > 0, "commits free part of their reserve");
    return first + second;
}

void recovery_preserves_the_accounting() {
    const auto uninterrupted = refill(false);
    require(refill(true) == uninterrupted, "a restart admits exactly what an uninterrupted device admits");
    std::cout << "half committed, with and without a restart: " << uninterrupted << " admitted\n";
}

/** Archive lookup for the compacted prefix: every retired operation was a settled stable contribution. */
bool archived(void*, bayou::OperationId id, bayou::Operation<Payload, limits::members>& operation) {
    operation = {};
    operation.id = id;
    operation.timestamp = base + 100;
    operation.stable = {.authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
    return true;
}

SealReplica::OperationType worst_operation(std::uint32_t k) {
    SealReplica::OperationType operation{};
    operation.id = {.origin = 1, .sequence = base + k};
    operation.timestamp = base + 1000 + 10 * k;
    operation.dependencies = {base, base + k - 1};
    operation.payload.fill(max_word);
    operation.stable = {.authorization = bayou::Authorization::Stable,
                        .target = 0,
                        .value = max_word,
                        .threshold = 1,
                        .threshold_value = max_word,
                        .requires_id = {.origin = 1, .sequence = base + k - 1}};
    return operation;
}

constexpr std::size_t worst_image(std::size_t operations) {
    return prefix_bytes + fields_bytes + limits::seals * Journal::max_seal_record_bytes +
           operations * Journal::max_operation_record_bytes;
}

/*
 * The worst case built for real: every varint at its five-byte maximum, every optional field present, all seals
 * retained. Admission stops at `worst_case_operations`, that window compacts into exactly the predicted image, and
 * the next operation is still refused.
 */
void worst_case_events_compact() {
    esp_partition_t flash(flash_bytes);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, worst_epoch.epoch);
    SealReplica replica(worst_epoch, 0, application, maxima(), never, Journal::persist, &journal);
    require(recover(journal, replica), "recover an empty journal");

    // A compacted prefix of 2^28 operations from each member puts sequences and timestamps at five bytes.
    SealReplica::Compaction plan{};
    plan.committed_state.fill(0xff);
    plan.committed_count = 2 * base;
    plan.publication_revision = 1 + 2 * plan.committed_count;
    plan.now = base + 200;
    plan.greatest_id = {.origin = 1, .sequence = base};
    plan.greatest_timestamp = base + 100;
    plan.retired_sequences = {base, base};
    plan.retired_timestamps = {base + 100, base + 100};
    plan.stable_values.fill(0);
    require(replica.restore_compaction(plan), "install the compacted prefix");
    replica.finish_compaction_restore();
    replica.bind_archive_lookup(archived, nullptr);

    const auto now = base + 2000;
    for (std::uint32_t k = 1; k <= limits::seals; ++k) {
        const bayou::Watermark seal{.origin = 1, .sequence = base + k, .timestamp = base + 1000 + 10 * k + 1};
        require(replica.receive(seal, now) == Result::Applied, "admit a worst-case seal");
    }

    // The covered seal is what the compaction retires; it leaves the image.
    const bayou::Watermark covered{.origin = 1, .sequence = base, .timestamp = base + 100};
    require(replica.receive(covered, now) == Result::Applied, "admit a seal covered by the prefix");

    std::uint32_t admitted = 0;
    while (replica.receive(worst_operation(admitted + 1), now) == Result::Applied)
        ++admitted;

    // The covered seal takes its record in the image until the compaction retires it.
    constexpr auto expected =
        Journal::worst_case_operations(limits::state_bytes, limits::targets, limits::seals + 1);
    static_assert(expected + 1 == bayou::session_worst_case_operations);
    require(admitted == expected, "admit exactly the worst-case operations");
    require(replica.receive(worst_operation(admitted + 1), now) == Result::Full, "the next one is refused as Full");
    require(journal.reserved_bytes() == expected * Journal::max_commit_reserve_bytes,
            "every worst-case commit reserve takes 23 bytes");

    const auto result = journal.compact(replica, replica.progress().committed, forget<SealReplica::OperationType>);
    require(result == WriteResult::Accepted, "a full window of worst-case records compacts");
    require(journal.image_bytes() == worst_image(expected), "every record and field takes its worst-case size");
    std::cout << "worst-case events: " << admitted << " retained; compact image " << journal.image_bytes() << " B + "
              << journal.reserved_bytes() << " B commit reserve of " << limits::checkpoint_bytes << " B\n";

    // The retired seal's room takes one more, the device's worst case, and no more.
    require(replica.receive(worst_operation(admitted + 1), now) == Result::Applied &&
                replica.receive(worst_operation(admitted + 2), now) == Result::Full,
            "after compaction the session's worst case fits and no more");
}

/*
 * A peer's operation that does not fit is refused, not dropped: the receiver neither stores nor acknowledges it, so
 * the sender keeps it and sends it again, and it is admitted once a compaction frees space.
 */
void remote_operations_wait_for_space() {
    Device root(0, immediate);
    Device device(1, never);
    const auto root_admitted = fill(root, [](std::size_t) { return small_payload(); });
    const auto full_image = root.journal().image_bytes();
    require(device.replica().submit(small_payload(), device.tick()) == Result::Applied,
            "the device admits its own operation");

    constexpr bayou::DeltaTiming timing{.minimum_ms = 100, .heartbeat_ms = 1000, .jitter_ms = 0};
    bayou::SessionLink root_link(epoch, 0, 1, timing);
    bayou::SessionLink device_link(epoch, 1, 1, timing);
    require(root_link.observe(root_link.peer()) && device_link.observe(device_link.peer()),
            "the peers know each other");

    std::uint32_t now = 10'000;
    std::size_t refused = 0;
    const auto exchange = [&](std::uint32_t until) {
        std::array<std::uint8_t, bayou::link_datagram_bytes> buffer{};
        for (; now < until; now += 50) {
            if (const auto sent = device_link.poll(device.replica(), now, buffer)) {
                if (!root_link.receive(root.replica(), epoch.members[1], now, std::span(buffer).first(sent->bytes)))
                    ++refused;
            }

            if (const auto sent = root_link.poll(root.replica(), now, buffer))
                device_link.receive(device.replica(), epoch.members[0], now, std::span(buffer).first(sent->bytes));
        }
    };

    exchange(20'000);
    require(root.replica().progress().received[1] == 0, "the full root does not admit the device's operation");
    require(root.journal().image_bytes() == full_image, "nothing was written for it");
    require(refused >= 2, "the device sends it again while the root refuses it");
    require(device.replica().operation({.origin = 1, .sequence = 1}), "the device keeps its operation");

    while (root.replica().commit(now) == Result::Applied) {
    }

    require(root.journal().compact(root.replica(), root.replica().progress().committed,
                                   forget<Replica::OperationType>) == WriteResult::Accepted,
            "the root compacts its committed prefix");
    exchange(30'000);
    require(root.replica().progress().received[1] == 1, "the retransmitted operation is admitted after compaction");
    std::cout << "a full root (" << root_admitted << " operations) refused the device's operation " << refused
              << " times and admitted it after compaction\n";
}

void print_session_ram() {
    using Wider = bayou::Replica<bayou::SessionGame::State, bayou::SessionGame::Payload, limits::members,
                                 bayou::session_window + 1, limits::targets, limits::seals, bayou::SessionGame::App>;
    std::cout << "host per-slot replica bytes " << sizeof(Wider) - sizeof(bayou::SessionReplica) << '\n'
              << "host SessionReplica (" << bayou::session_window << " slots) " << sizeof(bayou::SessionReplica)
              << ", DeviceJournal " << sizeof(Journal) << ", SessionLink " << sizeof(bayou::SessionLink)
              << ", DeviceSession " << sizeof(bayou::DeviceSession) << ", SessionGame without its JS arena "
              << sizeof(bayou::SessionGame) << '\n';
}

} // namespace

int main() {
    small_events_fill_the_checkpoint();
    mixed_events_are_counted_at_their_size();
    recovery_preserves_the_accounting();
    worst_case_events_compact();
    remote_operations_wait_for_space();
    print_session_ram();
    std::cout << "bayou window tests passed\n";
}
