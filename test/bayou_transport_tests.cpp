#include "bricks/tet/bayou/delta.hpp"
#include "bricks/tet/bayou/replica.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

namespace {
using namespace bricks::tet::bayou;

void require(bool accepted, const char* message, std::source_location where = std::source_location::current()) {
    if (accepted)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::abort();
}

constexpr std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();

template <class Codec, class Value> void round_trip(const Codec& codec, const Value& value) {
    std::array<std::uint8_t, Codec::max_packet_bytes + 1> bytes{};
    const auto size = codec.encode(value, bytes);
    require(size.has_value() && *size < bytes.size(), "record fits a bounded datagram");
    const auto packet = codec.decode(std::span(bytes).first(*size));
    require(packet.has_value() && std::get<Value>(*packet) == value, "round trip retains every field");
    require(!codec.encode(value, std::span(bytes).first(*size - 1)), "short output refuses complete record");
    require(!codec.decode(std::span(bytes).first(*size + 1)), "trailing bytes are invalid");
    // An operation's payload runs to the packet's end, so a cut there can read as a shorter payload: the transport's
    // length is what frames a datagram. No cut reads as the record itself.
    for (std::size_t length = 0; length < *size; ++length) {
        const auto cut = codec.decode(std::span(bytes).first(length));
        require(!cut || !std::get_if<Value>(&*cut) || std::get<Value>(*cut) != value, "truncated records differ");
    }
}

void codec_frames() {
    using Codec = PacketCodec<3, 2>;
    const Codec codec(max_u32);
    round_trip(codec,
               Progress<3>{.received = {max_u32, 127, 16384}, .committed = max_u32, .sealed = {0, 257, max_u32}});
    round_trip(codec, Commit{.position = max_u32 - 1, .id = {.origin = 2, .sequence = max_u32}});
    // The authority's verdicts ride in the origin byte: skipped, and tentative part dropped.
    round_trip(codec, Commit{.position = 3, .id = {.origin = 2, .sequence = 4}, .discarded = true});
    round_trip(codec, Commit{.position = 3, .id = {.origin = 1, .sequence = 4}, .dropped = true});
    round_trip(codec, Watermark{.origin = 2, .sequence = max_u32, .timestamp = max_u32});
    const Codec::Record record{
        .id = {.origin = 1, .sequence = max_u32},
        .timestamp = max_u32,
        .dependencies = {max_u32, max_u32 - 1, 0},
        .payload = {0, 0xff},
        .stable = {.authorization = Authorization::Stable,
                   .target = 7,
                   .value = max_u32,
                   .threshold = 3,
                   .threshold_value = max_u32 - 1,
                   .requires_id = {.origin = 2, .sequence = max_u32}},
    };
    round_trip(codec, record);
    auto absent = record;
    absent.stable = {};
    round_trip(codec, absent);
    auto unconditional = record;
    unconditional.stable = {.authorization = Authorization::Unconditional, .target = 0, .value = 4};
    round_trip(codec, unconditional);

    std::array<std::uint8_t, Codec::max_packet_bytes> bytes{};
    const auto length = codec.encode(record, bytes);
    require(length.has_value(), "record encoded for wrong-epoch test");
    require(!Codec(10).decode(std::span(bytes).first(*length)), "wrong epoch rejected");
    require(!codec.encode(Commit{.position = max_u32, .id = {.origin = 2, .sequence = 1}}, bytes),
            "unrepresentable committed prefix rejected");
    require(!codec.encode(Watermark{.origin = 3, .sequence = 1, .timestamp = 1}, bytes), "invalid index rejected");

    const std::uint8_t overlong[]{0xb2, 0x80, 0x00, 0, 0, 1};
    const std::uint8_t overflow[]{0xb2, 0xff, 0xff, 0xff, 0xff, 0x10, 0, 0, 1};
    const std::uint8_t unknown_tag[]{0xb4, 0};
    const std::uint8_t mask_outside_roster[]{0xb1, 0, 0, 1, 1, 8, 0, 0, 0};
    const std::uint8_t sparse_zero[]{0xb1, 0, 0, 1, 1, 1, 0, 0, 0, 0};
    require(!Codec(0).decode(overlong), "noncanonical varint rejected");
    require(!Codec(0).decode(overflow), "out-of-range varint rejected");
    require(!Codec(0).decode(unknown_tag), "unknown kind rejected");
    require(!Codec(0).decode(mask_outside_roster), "unknown dependency index rejected");
    require(!Codec(0).decode(sparse_zero), "explicit missing edge rejected");
}

void compiled_contribution_uses_the_operation_code() {
    using Codec = PacketCodec<2, 1>;
    constexpr StableContribution stable{
        .authorization = Authorization::Stable, .target = 7, .value = 32, .threshold = 3, .threshold_value = 5};
    const auto resolve = [](const std::array<std::uint8_t, 1>& payload) -> std::optional<StableContribution> {
        if (payload[0] == 17)
            return StableContribution{
                .authorization = Authorization::Stable, .target = 7, .value = 32, .threshold = 3, .threshold_value = 5};

        if (payload[0] == 18)
            return StableContribution{};

        return std::nullopt;
    };
    const Codec raw(42);
    const Codec compiled(42, resolve);
    const Codec::Record record{
        .id = {.origin = 0, .sequence = 1}, .timestamp = 1, .dependencies = {}, .payload = {17}, .stable = stable};
    std::array<std::uint8_t, Codec::max_packet_bytes> scratch{};
    const auto raw_size = raw.encode(record, scratch);
    require(raw_size.has_value(), "raw descriptor encodes without a generated definition");
    const auto raw_value = compiled.decode(std::span(scratch).first(*raw_size));
    require(raw_value && std::get<Codec::Record>(*raw_value) == record,
            "compiled receiver can decode a raw descriptor");

    const auto compiled_size = compiled.encode(record, scratch);
    require(compiled_size && *compiled_size < *raw_size,
            "generated operation code removes the stable descriptor bytes");
    require(!raw.decode(std::span(scratch).first(*compiled_size)),
            "receiver without compiled metadata cannot reconstruct a descriptor");
    const auto rebuilt = compiled.decode(std::span(scratch).first(*compiled_size));
    require(rebuilt && std::get<Codec::Record>(*rebuilt) == record, "generated table restores the full operation");

    // With no dependencies and one single-byte payload word, its code
    // immediately precedes the final descriptor mode byte.
    scratch[*compiled_size - 2] = 19;
    require(!compiled.decode(std::span(scratch).first(*compiled_size)), "unknown compiled operation code rejected");
    scratch[*compiled_size - 2] = 18;
    require(!compiled.decode(std::span(scratch).first(*compiled_size)),
            "code without a stable descriptor must use mode zero");
    auto mismatched = record;
    mismatched.stable.value++;
    require(!compiled.encode(mismatched, scratch), "compiled sender cannot replace the generated contribution");
}

constexpr Epoch<3> epoch{.epoch = 42, .members = {11, 22, 33}, .authority = 0};
using Payload = std::array<std::uint8_t, 1>;
using NativeReplica = Replica<unsigned, Payload, 3, 12>;
using Scheduler = DeltaScheduler<3, 1>;
using Codec = PacketCodec<3, 1>;
constexpr Application<unsigned, Payload> app{
    .initial = 0,
    .check = nullptr,
    .apply = [](unsigned& state, const Payload& payload, const ExecutionContext&) { state += payload[0]; },
    .reconcile = nullptr,
};
constexpr CommitPolicy immediate{.select = CommitPolicy::timeout_only, .timeout = 0};
constexpr DeltaTiming timing{.minimum_ms = 3, .heartbeat_ms = 20, .jitter_ms = 0};

template <class Value> std::vector<std::uint8_t> wire(const Value& value) {
    std::array<std::uint8_t, Codec::max_packet_bytes> bytes{};
    const auto length = Codec(epoch.epoch).encode(value, bytes);
    require(length.has_value(), "valid test message encoded");
    return {bytes.data(), bytes.data() + *length};
}

void validates_before_ack_and_reports_ordered_progress() {
    NativeReplica sender(epoch, 0, app);
    require(sender.submit({8}, 0) == Result::Applied && sender.submit({4}, 1) == Result::Applied,
            "sender has two records");
    const auto first = wire(*sender.operation({.origin = 0, .sequence = 1}));
    const auto second = wire(*sender.operation({.origin = 0, .sequence = 2}));
    using Record = NativeReplica::RecordType;
    bool full = true;
    NativeReplica receiver(
        epoch, 1, app, {}, {},
        [](void* context, const Record&, std::uint32_t) {
            return *static_cast<const bool*>(context) ? WriteResult::Full : WriteResult::Accepted;
        },
        &full);
    Scheduler scheduler(epoch.epoch, 1, timing);
    std::array<std::uint8_t, Scheduler::max_packet_bytes> scratch{};
    require(!scheduler.receive(receiver, 0, 0, first), "durable capacity refusal propagates");
    require(!scheduler.poll(receiver, 0, scratch), "refusal does not schedule an acknowledgment");
    full = false;
    require(!scheduler.receive(receiver, 0, 1, wire(Commit{.position = 1, .id = {.origin = 0, .sequence = 2}})),
            "reordered future prefix waits");
    require(!scheduler.poll(receiver, 1, scratch), "waiting prefix does not schedule an acknowledgment");
    require(scheduler.receive(receiver, 0, 2, second), "out-of-order operation is durably retained");
    require(scheduler.receive(receiver, 0, 2, second), "exact repeat is accepted as duplicate");
    require(receiver.view() == 0 && receiver.progress().received[0] == 0,
            "missing predecessor blocks replay and contiguous ACK");

    const auto ack = scheduler.poll(receiver, 2, scratch);
    require(ack && ack->peer == 0, "accepted receives coalesce into one progress message");
    const auto packet = Codec(epoch.epoch).decode(std::span(scratch).first(ack->bytes));
    require(packet && std::get<Progress<3>>(*packet).received[0] == 0, "ACK never claims missing sequence");
    require(scheduler.receive(receiver, 0, 3, first), "missing predecessor accepted");
    require(scheduler.receive(receiver, 0, 3, wire(sender.progress())), "sender reports its own durable prefix");
    require(!scheduler.poll(receiver, 3, scratch) && !scheduler.poll(receiver, 4, scratch),
            "global rate bound includes ACKs");
    const auto updated = scheduler.poll(receiver, 5, scratch);
    require(updated.has_value(), "new progress survives coalescing");
    const auto progress = Codec(epoch.epoch).decode(std::span(scratch).first(updated->bytes));
    require(progress && std::get<Progress<3>>(*progress).received[0] == 2 && receiver.view() == 12,
            "completed causal prefix is acknowledged and replayed once");
    require(!scheduler.receive(receiver, 0, 4, first), "backward time rejected");
}

void retries_with_one_rate_limit_across_peers() {
    NativeReplica a(epoch, 0, app, {}, immediate);
    NativeReplica b(epoch, 1, app);
    NativeReplica c(epoch, 2, app);
    std::array<NativeReplica*, 3> replicas{&a, &b, &c};
    std::array schedulers{Scheduler(epoch.epoch, 0, timing), Scheduler(epoch.epoch, 1, timing),
                          Scheduler(epoch.epoch, 2, timing)};
    for (Origin from = 0; from < 3; ++from)
        for (Origin to = 0; to < 3; ++to)
            if (from != to)
                require(schedulers[from].observe(to), "register deployed peer");

    for (Origin origin = 0; origin < 3; ++origin) {
        require(replicas[origin]->submit({static_cast<std::uint32_t>(origin) + 1u}, 0) == Result::Applied,
                "each origin submits while partitioned");
        require(replicas[origin]->seal(5, 0) == Result::Applied, "each origin seals its progress");
    }

    std::array<std::optional<std::uint32_t>, 3> last_sent{};
    std::array<std::size_t, 3> sent{};
    for (std::uint32_t now = 0; now < 300; ++now) {
        if (now >= 80)
            a.commit(now);

        for (Origin from = 0; from < 3; ++from) {
            std::array<std::uint8_t, Scheduler::max_packet_bytes> output{};
            const auto packet = schedulers[from].poll(*replicas[from], now, output);
            if (!packet)
                continue;

            require(!last_sent[from] || now - *last_sent[from] >= timing.minimum_ms, "global pacing spans all peers");
            last_sent[from] = now;
            ++sent[from];
            if (now < 8 || sent[from] % 5 == 0)
                continue;

            const auto to = packet->peer;
            const auto bytes = std::span(output).first(packet->bytes);
            schedulers[to].receive(*replicas[to], from, now, bytes);
            if (sent[from] % 3 == 0)
                schedulers[to].receive(*replicas[to], from, now, bytes);
        }
    }

    const Progress<3> expected{.received = {1, 1, 1}, .committed = 3, .sealed = {5, 5, 5}};
    for (const auto* replica : replicas)
        require(replica->progress() == expected && replica->view() == 6 && replica->committed_view() == 6,
                "retained operations, seals and authority prefix all converge after retries");
}

} // namespace

int main() {
    codec_frames();
    compiled_contribution_uses_the_operation_code();
    validates_before_ack_and_reports_ordered_progress();
    retries_with_one_rate_limit_across_peers();
}
