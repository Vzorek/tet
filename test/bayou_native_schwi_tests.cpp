#include "bricks/tet/bayou/delta.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "game.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace {
namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
using namespace bricks::tet::test;

constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {1, 2}, .authority = 0};
constexpr std::uint32_t commit_timeout_ms = 20;
constexpr auto application = bayou::game_application<generated::game>();
using State = decltype(generated::game.initial);
using Replica = bayou::Replica<State, std::array<std::uint8_t, 1>, 2, 16, 2>;
using Journal = bayou::NativeJournal<2, 1, 2048>;
using Scheduler = bayou::DeltaScheduler<2, 1, 1>;
using Codec = bayou::PacketCodec<2, 1>;
constexpr bayou::DeltaTiming timing{.minimum_ms = 3, .heartbeat_ms = 25, .jitter_ms = 1};
constexpr bayou::Target factory = generated::target_factory - 1;
constexpr bayou::Target visits = generated::target_visits - 1;

static_assert(Scheduler::max_packet_bytes <= Router::max_payload_size);
static_assert(Scheduler::max_packet_bytes <= bayou::max_datagram_bytes);
// Fixed native objects and the caller's packet scratch. Flash and host
// simulation allocations are outside this bound.
static_assert(sizeof(Replica) + sizeof(Journal) + sizeof(Scheduler) + sizeof(bricks::chronicler::Chronicler) +
                  Scheduler::max_packet_bytes <
              60 * 1024);

struct Poll {};
struct Submit {
    std::uint32_t code;
};
struct Seal {
    std::uint32_t timestamp;
};
struct Checkpoint {};
struct Restart {};
struct Commit {
    std::optional<bayou::Result> expected;
    std::optional<bayou::OperationId> id;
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
    std::uint32_t now = 0;
    std::optional<std::uint32_t> last_send;
    std::optional<std::uint32_t> first_remote_spend;
    std::size_t sent = 0;
    std::size_t peak_datagram = 0;
    std::size_t compact_contributions = 0;
    std::size_t restarts = 0;

    explicit Resident(bayou::Origin index)
        : origin(index), scheduler(epoch.epoch, origin, timing, application.resolve_stable), transport(address(origin)),
          router(transport) {
        application_restart();
        router.register_callback([this](Packet packet) { receive(packet); });
        transport.register_callback([this](Packet packet) { router.handle_packet(packet); });
    }

    static SchwiAddress address(bayou::Origin index) {
        return {.value = static_cast<std::uint8_t>(epoch.members[index])};
    }

    void bind(schwi::Context& context) {
        transport.bind(context);
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    bayou::Origin peer() const {
        return static_cast<bayou::Origin>(1 - origin);
    }

    void application_restart() {
        replica.reset();
        journal.reset();
        storage.reset();
        storage.emplace(Chronicler::load_or_create(&flash, 1, false));
        journal.emplace(*storage, epoch.epoch);
        replica.emplace(epoch, origin, application, generated::targets,
                        bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = commit_timeout_ms},
                        &Journal::persist, &*journal);
        require(replica->valid() && journal->recover(*replica), "restart recovers the actual replica from flash");
        scheduler = Scheduler(epoch.epoch, origin, timing, application.resolve_stable);
        require(scheduler.observe(peer()), "compiled peer is valid");
        last_send.reset();
        ++restarts;
    }

    void poll() {
        std::array<std::uint8_t, Scheduler::max_packet_bytes> scratch{};
        const auto packet = scheduler.poll(*replica, now, scratch);
        if (!packet)
            return;

        require(packet->peer == peer(), "scheduler routes to the compiled peer");
        require(!last_send || now - *last_send >= timing.minimum_ms, "data and progress obey one send rate");
        last_send = now;
        ++sent;
        peak_datagram = std::max(peak_datagram, packet->bytes);
        const auto data = std::span(scratch).first(packet->bytes);
        const auto decoded = Codec(epoch.epoch, application.resolve_stable).decode(data);
        require(data.size() <= Router::max_payload_size && decoded.has_value(),
                "each transmitted payload is one complete native Bayou datagram");
        if (const auto* record = std::get_if<Codec::Record>(&*decoded);
            record && record->stable.authorization != bayou::Authorization::None) {
            std::array<std::uint8_t, Codec::max_packet_bytes> raw{};
            const auto expanded = Codec(epoch.epoch).encode(*record, raw);
            require(expanded && data.size() < *expanded, "generated stable descriptor uses less airtime");
            ++compact_contributions;
        }

        router.send(
            {.source = {}, .target = address(packet->peer), .source_seq = 0, .payload = {data.begin(), data.end()}}, 0);
    }

    void receive(const Packet& packet) {
        require(packet.source == address(peer()), "Flood delivers the configured remote origin");
        const bayou::OperationId remote_spend{.origin = peer(), .sequence = 1};
        const bool observed_before = replica->operation(remote_spend) != nullptr;
        const bool accepted = scheduler.receive(*replica, peer(), now, packet.payload);
        if (accepted && !observed_before && replica->operation(remote_spend) && !first_remote_spend)
            first_remote_spend = now;
    }

    void handle(const Poll&) {
        poll();
    }

    void handle(const Submit& event) {
        require(replica->submit({event.code}, now) == bayou::Result::Applied, "generated operation admitted");
    }

    void handle(const Seal& event) {
        require(replica->seal(event.timestamp, now) == bayou::Result::Applied, "local seal durably accepted");
    }

    void handle(const Checkpoint&) {
        require(journal->checkpoint(*replica) == bayou::WriteResult::Accepted,
                "native history fits its checkpoint reserve");
    }

    void handle(const Restart&) {
        application_restart();
    }

    void handle(const Commit& event) {
        bayou::Commit record;
        const auto result = replica->commit(now, &record);
        if (event.expected)
            require(result == *event.expected, "authority respects the timeout and recovery receipt");
        else
            require(result == bayou::Result::Applied || result == bayou::Result::Waiting,
                    "authority can drain committed work");

        if (event.id)
            require(result == bayou::Result::Applied && record.id == *event.id,
                    "authority publishes the expected prefix entry");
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

  public:
    Field(std::chrono::milliseconds delivery_delay, bool reverse_tick_order)
        : simulation({.radio = {
                          .rssi_from_distance = [](double distance) { return -30.0 - distance; },
                          .reachability_threshold = -36.0,
                          .delivery_delay = delivery_delay,
                      }}) {
        const auto device = simulation.add_device_class(
            [next = bayou::Origin{0}]() mutable { return std::make_unique<Resident>(next++); }, on_resident<Poll>(),
            on_resident<Submit>(), on_resident<Seal>(), on_resident<Checkpoint>(), on_resident<Restart>(),
            on_resident<Commit>(),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& context, std::unique_ptr<Resident>& resident, const schwi::PacketReceived& event) {
                    resident->bind(context);
                    resident->transport.handle_radio_receive(event.payload);
                }));
        for (auto index = 0; index < 2; ++index)
            nodes.push_back(simulation.add_device(device));

        simulation.set_position(nodes[0], {.x = 0.0, .y = 0.0});
        partition(true);

        for (std::uint32_t now = 0; now <= 240; ++now) {
            const std::size_t first = reverse_tick_order ? 1 : 0;
            at(now, first, Poll{});
            at(now, 1 - first, Poll{});
        }
    }

    template <class Event> void at(std::uint32_t time, std::size_t node, Event event) {
        simulation.at(std::chrono::milliseconds(time), nodes[node], std::move(event));
    }

    void run(std::uint32_t time) {
        simulation.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds(time)});
    }

    void partition(bool disconnected) {
        simulation.set_position(nodes[1], {.x = disconnected ? 50.0 : 5.0, .y = 0.0});
    }

    Resident& resident(std::size_t index) {
        return *simulation.state(nodes[index]);
    }

  private:
    schwi::Simulation simulation;
    std::vector<Handle> nodes;
};

std::uint32_t field_value(const State& state, std::uint32_t code) {
    return static_cast<std::uint32_t>(generated::field_value(state, code));
}

void run_game(std::chrono::milliseconds delay, bool reverse_tick_order) {
    Field field(delay, reverse_tick_order);
    field.at(1, 0, Seal{.timestamp = 8});
    field.at(2, 0, Submit{.code = generated::operation_spend});
    field.at(2, 1, Submit{.code = generated::operation_spend});
    field.at(3, 0, Submit{.code = generated::operation_unlockFactory});
    field.at(4, 1, Submit{.code = generated::operation_visitCamp});
    field.at(5, 0, Seal{.timestamp = 12});
    field.at(5, 1, Seal{.timestamp = 12});
    field.at(21, 0, Commit{.expected = bayou::Result::Waiting, .id = {}});
    field.at(22, 0, Commit{.expected = bayou::Result::Applied, .id = bayou::OperationId{.origin = 0, .sequence = 1}});
    field.at(23, 0, Commit{.expected = bayou::Result::Applied, .id = bayou::OperationId{.origin = 0, .sequence = 2}});
    field.at(26, 0, Checkpoint{});
    field.run(30);

    auto& authority = field.resident(0);
    auto& follower = field.resident(1);
    require(field_value(authority.replica->view(), generated::field_purchases) == 1 &&
                field_value(follower.replica->view(), generated::field_purchases) == 1,
            "partitioned spends both apply tentatively");
    require(authority.replica->stable_value(factory) == 0 && authority.replica->stable_value(visits) == 0 &&
                follower.replica->stable_value(visits) == 1,
            "the remote visit is needed to unlock the factory");
    require(authority.replica->progress().committed == 2 && follower.replica->progress().committed == 0,
            "the isolated authority commits its own prefix by timeout");

    field.partition(false);
    std::uint32_t now = 30;
    while (!authority.first_remote_spend && now < 100)
        field.run(++now);

    require(authority.first_remote_spend.has_value(), "anti-entropy retransmits the isolated follower's spend");
    const auto receipt = *authority.first_remote_spend;
    require(field_value(authority.replica->view(), generated::field_rejected) == 1,
            "the earlier-timestamp spend reconciles after the authority committed a later spend");
    require(authority.replica->progress().committed == 2, "receipt does not install an authority commitment");

    field.at(now + 1, 0, Restart{});
    field.at(receipt + commit_timeout_ms - 1, 0, Commit{.expected = bayou::Result::Waiting, .id = {}});
    field.at(receipt + commit_timeout_ms, 0,
             Commit{.expected = bayou::Result::Applied, .id = bayou::OperationId{.origin = 1, .sequence = 1}});
    for (auto time = receipt + commit_timeout_ms + 1; time < 190; ++time)
        field.at(time, 0, Commit{});

    field.run(190);

    const auto expected_progress = bayou::Progress<2>{.received = {2, 2}, .committed = 4, .sealed = {12, 12}};
    const auto expected_state = generated::game.state({1, 1, 0});
    for (auto* resident : {&authority, &follower}) {
        require(resident->replica->progress() == expected_progress,
                "operations, authority commits and origin seals converge");
        require(resident->replica->view() == expected_state && resident->replica->committed_view() == expected_state,
                "generated game converges on one purchase and one reconciled spend");
        require(resident->replica->stable_value(factory) == 1 && resident->replica->stable_value(visits) == 1,
                "permanent factory and visit effects converge without duplicate increments");
        require(resident->sent > 0 && resident->peak_datagram <= Codec::max_packet_bytes,
                "native packets stay within their compiled bound");
        require(resident->compact_contributions > 0, "both deployed peers send optimized generated effects");
    }

    field.at(191, 0, Checkpoint{});
    field.at(192, 0, Restart{});
    field.at(192, 1, Restart{});
    field.run(220);
    for (auto* resident : {&authority, &follower})
        require(resident->replica->progress() == expected_progress && resident->replica->view() == expected_state &&
                    resident->replica->stable_value(factory) == 1 && resident->replica->stable_value(visits) == 1,
                "restart restores committed application state, causal progress and stable ledger");

    require(authority.restarts == 3 && follower.restarts == 2,
            "both application replicas restarted from real NOR images");
}

} // namespace

int main() {
    run_game(2ms, false);
    run_game(7ms, true);
}
