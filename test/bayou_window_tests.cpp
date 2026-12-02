#include "bricks/tet/bayou/session.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>

/*
 * The operation window is derived from the largest compact checkpoint. This test builds the worst case for real:
 * every varint at its five-byte maximum, every optional field present, all seals retained. A window of operations
 * compacts into one record; one operation more does not. It also prints the host RAM of one device session.
 */
namespace {

namespace bayou = bricks::tet::bayou;
namespace limits = bayou::device_limits;
using bayou::Result;
using bayou::WriteResult;
using bricks::chronicler::Chronicler;

using State = std::array<std::uint32_t, limits::fields>;
using Payload = bayou::WordPayload<limits::payload_words>;
using Journal = bayou::DeviceJournal;
// One more seal than the device keeps: the extra one is retired by the compaction under test.
template <std::size_t Window>
using FillReplica = bayou::Replica<State, Payload, limits::members, Window, limits::targets, limits::seals + 1>;

constexpr std::uint32_t max_word = 0xffff'ffff;
// Smallest value whose varint takes five bytes.
constexpr std::uint32_t base = 1u << 28;
constexpr bayou::Epoch<2> epoch{.epoch = max_word, .members = {11, 22}, .authority = 0};
constexpr bayou::Application<State, Payload> application{
    .initial = {},
    .apply = [](State&, const Payload&, const bayou::ExecutionContext&) {},
    .requires_initialization = true,
};
constexpr bayou::CommitPolicy never{.select = bayou::CommitPolicy::watermark};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

bool forget(void*, const auto&) {
    return true;
}

constexpr std::size_t worst_image(std::size_t operations) {
    constexpr auto setup_bytes = 2 + 4 * bayou::SessionGame::setup_words;
    constexpr auto context_bytes = 8 + 4 * limits::members;
    return context_bytes + setup_bytes + Journal::compaction_bytes(limits::fields, limits::targets) +
           limits::seals * Journal::max_seal_record_bytes + operations * Journal::max_operation_record_bytes;
}

struct Filled {
    WriteResult compaction;
    std::size_t image_bytes;
};

/** Archive lookup for the compacted prefix: every retired operation was a settled stable contribution. */
bool archived(void*, bayou::OperationId id, bayou::Operation<Payload, limits::members>& operation) {
    operation = {};
    operation.id = id;
    operation.timestamp = base + 100;
    operation.stable = {.authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
    return true;
}

template <std::size_t Window> Filled fill() {
    using Replica = FillReplica<Window>;
    esp_partition_t flash(8 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    std::array<bayou::Lattice, limits::targets> targets{};
    targets.fill(bayou::Lattice::Maximum);
    Replica replica(epoch, 0, application, targets, never, Journal::persist, &journal);
    require(journal.recover(
                replica,
                [](std::span<std::uint32_t, bayou::SessionGame::setup_words> words) {
                    std::ranges::fill(words, max_word);
                    return true;
                },
                [](Replica& target, std::span<const std::uint32_t, bayou::SessionGame::setup_words>) {
                    const std::array<std::uint32_t, limits::targets> stable{};
                    return target.initialize(State{}, stable);
                }),
            "recover an empty journal");

    // A compacted prefix of 2^28 operations from each member puts sequences and timestamps at five bytes.
    typename Replica::Compaction plan{};
    plan.committed_state.fill(max_word);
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

    for (std::uint32_t k = 1; k <= Window; ++k) {
        typename Replica::OperationType operation{};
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
        require(replica.receive(operation, operation.timestamp) == Result::Applied, "admit a worst-case operation");
    }

    const auto now = base + 1000 + 10 * Window + 1;
    for (std::uint32_t k = 1; k <= limits::seals; ++k) {
        const bayou::Watermark seal{.origin = 1, .sequence = base + k, .timestamp = base + 1000 + 10 * k + 1};
        require(replica.receive(seal, now) == Result::Applied, "admit a worst-case seal");
    }

    // The covered seal is what the compaction retires; it leaves the image.
    const bayou::Watermark covered{.origin = 1, .sequence = base, .timestamp = base + 100};
    require(replica.receive(covered, now) == Result::Applied, "admit a seal covered by the prefix");
    const auto result = journal.compact(replica, replica.progress().committed, forget<typename Replica::OperationType>);
    return {.compaction = result, .image_bytes = journal.image_bytes()};
}

void window_is_the_largest_that_fits() {
    constexpr auto window = bayou::session_window;
    static_assert(worst_image(window) + window * Journal::commit_reserve_bytes <= limits::checkpoint_bytes);
    static_assert(worst_image(window + 1) + (window + 1) * Journal::commit_reserve_bytes > limits::checkpoint_bytes);

    const auto fits = fill<window>();
    require(fits.compaction == WriteResult::Accepted, "a full window of worst-case records compacts");
    require(fits.image_bytes == worst_image(window), "every record and field takes its worst-case size");

    const auto over = fill<window + 1>();
    require(over.compaction == WriteResult::Full, "one more worst-case operation does not fit");
    std::cout << "window " << window << ": worst compact image " << fits.image_bytes << " B + "
              << window * Journal::commit_reserve_bytes << " B commit reserve of " << limits::checkpoint_bytes << " B; "
              << window + 1 << " operations need "
              << worst_image(window + 1) + (window + 1) * Journal::commit_reserve_bytes << " B\n";
}

void print_session_ram() {
    using Wider = bayou::Replica<bayou::SessionGame::State, bayou::SessionGame::Payload, limits::members,
                                 bayou::session_window + 1, limits::targets, limits::seals, bayou::SessionGame::App>;
    std::cout << "host per-slot replica bytes " << sizeof(Wider) - sizeof(bayou::SessionReplica) << '\n'
              << "host SessionReplica " << sizeof(bayou::SessionReplica) << ", DeviceJournal " << sizeof(Journal)
              << ", SessionLink " << sizeof(bayou::SessionLink) << ", DeviceSession " << sizeof(bayou::DeviceSession)
              << ", SessionGame without its JS arena " << sizeof(bayou::SessionGame) << '\n';
}

} // namespace

int main() {
    window_is_the_largest_that_fits();
    print_session_ram();
    std::cout << "bayou window tests passed\n";
}
